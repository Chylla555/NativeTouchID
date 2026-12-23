//
// ntid_daemon_main.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <notify.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "bm_wire.h"
#include "ntid_bridge_responder.hpp"
#include "ntid_cf_util.hpp"
#include "ntid_kernel_client.hpp"
#include "ntid_power_monitor.hpp"
#include "ntid_rsd_bridge.hpp"
#include "ntid_tpm_vault.hpp"
#include "../sensors/ntid_sensor_registry.hpp"

extern char **environ;

static constexpr const char *kEOSDeviceConnectedNotify = "com.apple.EmbeddedOS.DeviceConnected";
/* Legacy iBridge T2 NCM link-local MAC (ac:de:48:00:11:22). */
static constexpr uint8_t kIBridgeMacAddress[6] {0xac, 0xde, 0x48, 0x00, 0x11, 0x22};
static constexpr int kStartupMaxAttempts = 10;
static constexpr useconds_t kStartupRetryDelayUs = 200000U;
static constexpr int kSensorOpenMaxAttempts = 3;
static constexpr useconds_t kSensorOpenRetryDelayUs = 300000U;
static constexpr int kBridgeInterfaceMaxAttempts = 100;
static constexpr useconds_t kBridgeInterfaceRetryDelayUs = 100000U;

static void postEOSDeviceConnected(bool connected) {
    int token = 0;
    if (notify_register_check(kEOSDeviceConnectedNotify, &token) == NOTIFY_STATUS_OK) {
        notify_set_state(token, connected ? 1ULL : 0ULL);
        notify_cancel(token);
    }
    notify_post(kEOSDeviceConnectedNotify);
}

static CFRef<CFMutableDictionaryRef> createServiceMatching(const char *serviceClass) {
    if (!serviceClass || serviceClass[0] == '\0')
        return {};
    return CFRef<CFMutableDictionaryRef>(IOServiceMatching(serviceClass));
}

struct NTIDDaemonController;

struct NTIDServiceWatch {
    NTIDDaemonController *controller {nullptr};
    std::string driverID;
    std::string serviceClass;
    io_iterator_t matchIter {IO_OBJECT_NULL};
    io_iterator_t termIter {IO_OBJECT_NULL};
};

struct NTIDDaemonController {
    NTIDKernelClient *kernelClient {nullptr};
    NTIDResponderConfig cfg {};
    NTIDSensorInitOptions sensorOpts {};
    dispatch_queue_t lifecycleQueue {nullptr};
    dispatch_semaphore_t stopSem {nullptr};
    IONotificationPortRef notifyPort {nullptr};
    std::vector<std::unique_ptr<NTIDServiceWatch>> watches;

    std::atomic<bool> shutdownRequested {false};
    std::atomic<bool> bridgePublishedFlag {false};
    bool shutdownDone {false};

    dispatch_source_t retryTimer {nullptr};
    std::string retryDriverID;
    uint64_t retryEntryID {0};
    unsigned retryAttempt {0};
    std::string lastOpenError;
    unsigned openFailureCount {0};

    void clearRetryState() {
        retryDriverID.clear();
        retryEntryID = 0;
        retryAttempt = 0;
        if (retryTimer)
            dispatch_source_set_timer(retryTimer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0);
    }

    void destroyRetryTimer() {
        clearRetryState();
        if (retryTimer) {
            dispatch_source_cancel(retryTimer);
            dispatch_release(retryTimer);
            retryTimer = nullptr;
        }
    }

    void onRetryTimer() {
        if (shutdownRequested.load() || sessionActive || retryEntryID == 0) {
            clearRetryState();
            return;
        }
        const std::string driverID = retryDriverID;
        const uint64_t entryID = retryEntryID;
        if (activateSession(driverID, entryID))
            return;
        if (!shutdownRequested.load())
            scheduleRetry(driverID, entryID);
    }

    void scheduleRetry(const std::string &driverID, uint64_t entryID) {
        if (shutdownRequested.load() || sessionActive || entryID == 0)
            return;
        if (!retryTimer) {
            retryTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, lifecycleQueue);
            if (!retryTimer)
                return;
            dispatch_source_set_event_handler(retryTimer, ^{
                onRetryTimer();
            });
            dispatch_resume(retryTimer);
        }
        retryDriverID = driverID;
        retryEntryID = entryID;
        const unsigned shift = retryAttempt < 3U ? retryAttempt : 3U;
        const uint64_t delayMs = 500ULL << shift;
        if (retryAttempt < 100U)
            retryAttempt++;
        dispatch_source_set_timer(retryTimer,
                                  dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(delayMs) * NSEC_PER_MSEC),
                                  DISPATCH_TIME_FOREVER,
                                  50ULL * NSEC_PER_MSEC);
    }

    bool sessionActive {false};
    std::string activeDriverID;
    uint64_t activeEntryID {0};
    std::unique_ptr<INTIDSensorDriver> sensor;
    std::unique_ptr<NTIDBridgeResponder> responder;
    NTIDPowerMonitor powerMonitor;
    bool availabilitySet {false};
    bool bridgePublished {false};

    void deactivateSession() {
        if (bridgePublished)
            postEOSDeviceConnected(false);

        powerMonitor.stop();

        if (bridgePublished && kernelClient && kernelClient->isOpen())
            (void)kernelClient->unpublishEOSBridge();
        bridgePublished = false;
        bridgePublishedFlag.store(false, std::memory_order_release);

        if (availabilitySet && kernelClient && kernelClient->isOpen())
            (void)kernelClient->setAvailability(false, 1U);
        availabilitySet = false;

        // Stop sensor worker first so it cannot fire callbacks into a stopped responder.
        if (sensor)
            sensor->close();
        if (responder)
            responder->stop();

        responder.reset();
        sensor.reset();

        sessionActive = false;
        activeDriverID.clear();
        activeEntryID = 0;
    }

    bool activateSession(const std::string &driverID, uint64_t entryID) {
        if (sessionActive || shutdownRequested.load())
            return false;

        auto drv = NTIDSensorRegistry::shared().createByID(driverID);
        if (!drv) {
            fprintf(stderr, "[ntid:error] failed to create sensor driver '%s'\n", driverID.c_str());
            return false;
        }

        sensor = std::move(drv);
        responder = std::make_unique<NTIDBridgeResponder>(kernelClient, sensor.get(), cfg);

        NTIDBridgeResponder *rawResponder = responder.get();
        NTIDSensorCallbacks cbs {};
        cbs.onFingerDown = [rawResponder]() { rawResponder->handleSensorFingerDown(); };
        cbs.onFingerUp = [rawResponder]() { rawResponder->handleSensorFingerUp(); };
        cbs.onCaptureFeedback = [rawResponder](uint64_t opId, NTIDCaptureFeedback feedback) {
            rawResponder->handleSensorCaptureFeedback(feedback, opId);
        };
        cbs.onEnrollProgress = [rawResponder](uint64_t opId, uint32_t completed, uint32_t target) {
            rawResponder->handleSensorEnrollProgress(completed, target, opId);
        };
        cbs.onEnrollCompleted = [rawResponder](uint64_t opId, const std::vector<uint8_t> &templateBlob) {
            rawResponder->handleSensorEnrollCompleted(templateBlob, opId);
        };
        cbs.onEnrollFailed = [rawResponder](uint64_t opId, const std::string &reason) {
            rawResponder->handleSensorEnrollFailed(reason, opId);
        };
        cbs.onMatchResult = [rawResponder](uint64_t opId,
                                           uint32_t uid,
                                           const uint8_t uuid[16],
                                           const std::vector<uint8_t> *updatedBlob) {
            if (!uuid)
                return;
            std::vector<uint8_t> blobCopy = updatedBlob ? *updatedBlob : std::vector<uint8_t> {};
            rawResponder->handleSensorMatch(uid, uuid, std::move(blobCopy), opId);
        };
        cbs.onNoMatch = [rawResponder](uint64_t opId) { rawResponder->handleSensorNoMatch(opId); };
        cbs.onLog = [verbose = cfg.verbose](const std::string &msg) {
            if (verbose)
                fprintf(stderr, "%s\n", msg.c_str());
        };

        NTIDSensorInitOptions openOpts = sensorOpts;

        std::string sensorErr;
        bool opened = false;
        for (int attempt = 0; attempt < kSensorOpenMaxAttempts && !shutdownRequested.load(); attempt++) {
            if (sensor->open(openOpts, cbs, &sensorErr)) {
                opened = true;
                break;
            }
            if (attempt + 1 < kSensorOpenMaxAttempts && !shutdownRequested.load())
                usleep(kSensorOpenRetryDelayUs);
        }
        if (!opened) {
            if (!shutdownRequested.load()) {
                const bool errorChanged = sensorErr != lastOpenError;
                openFailureCount++;
                lastOpenError = sensorErr;
                if (openFailureCount == 1 || errorChanged || (openFailureCount % 60U) == 0U) {
                    fprintf(stderr,
                            "[ntid:error] failed to open sensor '%s' (failures=%u): %s\n",
                            sensor->descriptor().id,
                            openFailureCount,
                            sensorErr.c_str());
                }
            }
            deactivateSession();
            return false;
        }
        openFailureCount = 0;
        lastOpenError.clear();

        if (!responder->start()) {
            deactivateSession();
            return false;
        }

        (void)powerMonitor.start([rawSensor = sensor.get()]() { rawSensor->prepareForSleep(); },
                                 [rawSensor = sensor.get()]() { rawSensor->handleWake(); });

        IOReturn availRet = kernelClient->setAvailability(true, 1U);
        if (availRet != kIOReturnSuccess) {
            fprintf(stderr, "[ntid:error] setAvailability(true) failed: 0x%x\n", availRet);
            deactivateSession();
            return false;
        }
        availabilitySet = true;

        const char *bridgeIf = cfg.bridgeInterface[0] ? cfg.bridgeInterface : BM_EOS_INTERFACE_NAME;
        IOReturn pubRet = kernelClient->publishEOSBridge(bridgeIf, kIBridgeMacAddress);
        if (pubRet != kIOReturnSuccess) {
            fprintf(stderr, "[ntid:error] publishEOSBridge(%s) failed: 0x%x\n", bridgeIf, pubRet);
            deactivateSession();
            return false;
        }
        bridgePublished = true;
        bridgePublishedFlag.store(true, std::memory_order_release);

        sessionActive = true;
        activeDriverID = driverID;
        activeEntryID = entryID;
        clearRetryState();
        postEOSDeviceConnected(true);
        if (cfg.verbose)
            fprintf(stderr,
                    "[ntid] ready (sensor=%s control=%s)\n",
                    sensor->statusSummary().c_str(),
                    NTID_CONTROL_SOCKET_PATH);
        return true;
    }

    void handleMatched(NTIDServiceWatch *watch, io_iterator_t iter) {
        const std::string driverID = watch->driverID;
        std::vector<uint64_t> entryIDs;
        io_service_t svc = IO_OBJECT_NULL;
        while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
            uint64_t entryID = 0;
            (void)IORegistryEntryGetRegistryEntryID(svc, &entryID);
            IOObjectRelease(svc);
            if (entryID != 0)
                entryIDs.push_back(entryID);
        }
        for (uint64_t entryID : entryIDs) {
            if (sessionActive || shutdownRequested.load())
                break;
            if (!activateSession(driverID, entryID) && !shutdownRequested.load())
                scheduleRetry(driverID, entryID);
        }
    }

    void handleTerminated(io_iterator_t iter) {
        bool detachedActive = false;
        io_service_t svc = IO_OBJECT_NULL;
        while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
            uint64_t entryID = 0;
            (void)IORegistryEntryGetRegistryEntryID(svc, &entryID);
            IOObjectRelease(svc);
            if (sessionActive && entryID != 0 && entryID == activeEntryID)
                detachedActive = true;
            if (entryID != 0 && entryID == retryEntryID)
                clearRetryState();
        }
        if (detachedActive) {
            if (cfg.verbose)
                fprintf(stderr, "[ntid] sensor service '%s' terminated; entering standby\n", activeDriverID.c_str());
            deactivateSession();
        }
    }

    static void onServiceMatched(void *refCon, io_iterator_t iter) {
        auto *watch = static_cast<NTIDServiceWatch *>(refCon);
        if (watch && watch->controller)
            watch->controller->handleMatched(watch, iter);
    }

    static void onServiceTerminated(void *refCon, io_iterator_t iter) {
        auto *watch = static_cast<NTIDServiceWatch *>(refCon);
        if (watch && watch->controller)
            watch->controller->handleTerminated(iter);
    }

    bool startWatching(const std::vector<NTIDSensorDescriptor> &targets) {
        notifyPort = IONotificationPortCreate(kIOMainPortDefault);
        if (!notifyPort) {
            fprintf(stderr, "[ntid:error] IONotificationPortCreate failed\n");
            return false;
        }
        IONotificationPortSetDispatchQueue(notifyPort, lifecycleQueue);

        for (const NTIDSensorDescriptor &desc : targets) {
            if (!desc.serviceClass || desc.serviceClass[0] == '\0')
                continue;
            auto watch = std::make_unique<NTIDServiceWatch>();
            watch->controller = this;
            watch->driverID = desc.id;
            watch->serviceClass = desc.serviceClass;

            CFRef<CFMutableDictionaryRef> matchDict = createServiceMatching(desc.serviceClass);
            CFRef<CFMutableDictionaryRef> termDict = createServiceMatching(desc.serviceClass);
            if (!matchDict || !termDict)
                continue;

            kern_return_t krMatch = IOServiceAddMatchingNotification(notifyPort,
                                                                     kIOFirstMatchNotification,
                                                                     matchDict.release(),
                                                                     &onServiceMatched,
                                                                     watch.get(),
                                                                     &watch->matchIter);
            kern_return_t krTerm = IOServiceAddMatchingNotification(notifyPort,
                                                                    kIOTerminatedNotification,
                                                                    termDict.release(),
                                                                    &onServiceTerminated,
                                                                    watch.get(),
                                                                    &watch->termIter);
            if (krMatch != KERN_SUCCESS || krTerm != KERN_SUCCESS) {
                if (watch->matchIter != IO_OBJECT_NULL)
                    IOObjectRelease(watch->matchIter);
                if (watch->termIter != IO_OBJECT_NULL)
                    IOObjectRelease(watch->termIter);
                continue;
            }

            NTIDServiceWatch *rawWatch = watch.get();
            watches.push_back(std::move(watch));

            io_service_t svc = IO_OBJECT_NULL;
            while ((svc = IOIteratorNext(rawWatch->termIter)) != IO_OBJECT_NULL)
                IOObjectRelease(svc);
        }

        if (watches.empty()) {
            fprintf(stderr, "[ntid:error] failed to register service matching notifications\n");
            return false;
        }

        for (size_t i = 0; i < watches.size() && !shutdownRequested.load(); i++)
            handleMatched(watches[i].get(), watches[i]->matchIter);

        if (!sessionActive && !shutdownRequested.load() && cfg.verbose)
            fprintf(stderr, "[ntid] waiting for supported SPI biometric sensor\n");
        return true;
    }

    void shutdown() {
        if (shutdownDone)
            return;
        shutdownDone = true;

        for (auto &watch : watches) {
            if (watch->matchIter != IO_OBJECT_NULL) {
                IOObjectRelease(watch->matchIter);
                watch->matchIter = IO_OBJECT_NULL;
            }
            if (watch->termIter != IO_OBJECT_NULL) {
                IOObjectRelease(watch->termIter);
                watch->termIter = IO_OBJECT_NULL;
            }
        }
        watches.clear();

        if (notifyPort) {
            IONotificationPortDestroy(notifyPort);
            notifyPort = nullptr;
        }

        destroyRetryTimer();
        deactivateSession();
    }
};

struct NTIDBridgeNudge {
    std::atomic<bool> stop {false};
    const std::atomic<bool> *published {nullptr};
    pthread_t thread {};
    bool started {false};
};

static bool sleepInterruptible(const std::atomic<bool> &stop, uint32_t ms) {
    for (uint32_t elapsed = 0; elapsed < ms; elapsed += 100) {
        if (stop.load(std::memory_order_relaxed))
            return false;
        usleep(100000);
    }
    return !stop.load(std::memory_order_relaxed);
}

static int runLaunchctlKickstart(const std::atomic<bool> &stop,
                                 const char *service,
                                 bool killExisting,
                                 int timeoutSec) {
    if (!service)
        return -1;
    char *argvKill[] {
        const_cast<char *>("launchctl"),
        const_cast<char *>("kickstart"),
        const_cast<char *>("-k"),
        const_cast<char *>(service),
        nullptr,
    };
    char *argvStart[] {
        const_cast<char *>("launchctl"),
        const_cast<char *>("kickstart"),
        const_cast<char *>(service),
        nullptr,
    };
    char **spawnArgv = killExisting ? argvKill : argvStart;
    pid_t pid = -1;
    int rc = posix_spawn(&pid, "/bin/launchctl", nullptr, nullptr, spawnArgv, environ);
    if (rc != 0)
        return -1;
    const int maxIters = timeoutSec * 10;
    for (int i = 0; i < maxIters; ++i) {
        if (stop.load(std::memory_order_relaxed)) {
            kill(pid, SIGKILL);
            (void)waitpid(pid, nullptr, 0);
            return -1;
        }
        int status = 0;
        pid_t wr = waitpid(pid, &status, WNOHANG);
        if (wr == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        if (wr < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        usleep(100000);
    }
    kill(pid, SIGKILL);
    (void)waitpid(pid, nullptr, 0);
    return -1;
}

/*
 * remoted only scans for the iBridge reliably on USB/interface change events,
 * and biometrickitd caches the bridge connection state from daemon launch.
 * Mirror the verified T2 bring-up: once the NCM link is published, bounce
 * remoted until it discovers the bridge, kickstart biometrickitd, then refresh
 * coreauthd so it re-queries BiometryType.
 */
static void *bridgeNudgeThread(void *arg) {
    auto *n = static_cast<NTIDBridgeNudge *>(arg);
    if (!n || !n->published)
        return nullptr;
    for (int i = 0; i < 200 && !n->stop.load(std::memory_order_relaxed); ++i) {
        if (n->published->load(std::memory_order_acquire))
            break;
        usleep(100000);
    }
    if (n->stop.load(std::memory_order_relaxed) || !n->published->load(std::memory_order_acquire))
        return nullptr;

    (void)sleepInterruptible(n->stop, 1500);
    if (n->stop.load(std::memory_order_relaxed))
        return nullptr;
    if (gNTIDBridgeCommandCount.load(std::memory_order_relaxed) == 0) {
        fprintf(stderr, "[ntid] T2 bring-up: nudging system/com.apple.remoted for iBridge discovery\n");
        (void)runLaunchctlKickstart(n->stop, "system/com.apple.remoted", true, 5);
    }

    (void)sleepInterruptible(n->stop, 3000);
    for (int tries = 0; tries < 5 && !n->stop.load(std::memory_order_relaxed); ++tries) {
        if (gNTIDBridgeCommandCount.load(std::memory_order_relaxed) > 0)
            break;
        if ((tries % 2) == 1) {
            fprintf(stderr, "[ntid] T2 bring-up: retrying remoted nudge\n");
            (void)runLaunchctlKickstart(n->stop, "system/com.apple.remoted", true, 5);
            (void)sleepInterruptible(n->stop, 3000);
        }
        fprintf(stderr, "[ntid] T2 bring-up: kickstarting system/com.apple.biometrickitd\n");
        (void)runLaunchctlKickstart(n->stop, "system/com.apple.biometrickitd", true, 5);
        for (int s = 0; s < 100 && !n->stop.load(std::memory_order_relaxed); ++s) {
            if (gNTIDBridgeCommandCount.load(std::memory_order_relaxed) > 0)
                break;
            usleep(100000);
        }
    }

    if (!n->stop.load(std::memory_order_relaxed) &&
        gNTIDBridgeCommandCount.load(std::memory_order_relaxed) > 0) {
        const uint32_t cmds = gNTIDBridgeCommandCount.load(std::memory_order_relaxed);
        fprintf(stderr, "[ntid] T2 bridge active (biometrickitd commands=%u); refreshing CoreAuthentication\n", cmds);
        (void)sleepInterruptible(n->stop, 1000);
        if (!n->stop.load(std::memory_order_relaxed))
            (void)runLaunchctlKickstart(n->stop, "system/com.apple.CoreAuthentication.daemon", true, 10);
    } else if (!n->stop.load(std::memory_order_relaxed)) {
        fprintf(stderr,
                "[ntid:error] T2 bring-up: biometrickitd did not connect after remoted/biometrickitd nudges (clients=%u cmds=%u)\n",
                gNTIDBridgeClientCount.load(std::memory_order_relaxed),
                gNTIDBridgeCommandCount.load(std::memory_order_relaxed));
    }
    return nullptr;
}

static void printUsage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --sensor auto|<id>              Select sensor driver (default: auto)\n"
            "  --opt <key>=<value>             Pass driver-specific option (repeatable)\n"
            "  --list-sensors                  List registered drivers and live hardware presence\n"
            "  --probe-only                    Read-only probe of attached biometric sensor\n"
            "  --tool <name> [arg]             Run driver-specific standalone utility\n"
            "  --verbose, -v                   Enable diagnostic logging\n",
            prog);
}

static std::unique_ptr<INTIDSensorDriver> selectStandaloneSensor(const std::string &sensorChoice,
                                                                 std::string *errorOut) {
    if (sensorChoice == "auto") {
        auto drv = NTIDSensorRegistry::shared().autoSelect();
        if (!drv && errorOut)
            *errorOut = "no supported biometric sensor detected";
        return drv;
    }
    auto drv = NTIDSensorRegistry::shared().createByID(sensorChoice);
    if (!drv && errorOut)
        *errorOut = "unknown sensor driver '" + sensorChoice + "'";
    return drv;
}

int main(int argc, char *argv[]) {
    NTIDResponderConfig cfg {};
    cfg.verbose = false;

    NTIDSensorInitOptions sensorOpts {};
    std::string sensorChoice = "auto";
    std::string toolName;
    std::string toolArg;
    bool listSensorsOnly = false;
    bool probeOnly = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sensor") == 0 && i + 1 < argc) {
            sensorChoice = argv[++i];
        } else if (strcmp(argv[i], "--opt") == 0 && i + 1 < argc) {
            std::string kv = argv[++i];
            size_t eq = kv.find('=');
            if (eq == std::string::npos || eq == 0) {
                fprintf(stderr, "[ntid:error] --opt requires key=value format\n");
                return 1;
            }
            sensorOpts.driverOptions[kv.substr(0, eq)] = kv.substr(eq + 1);
        } else if (strcmp(argv[i], "--list-sensors") == 0) {
            listSensorsOnly = true;
        } else if (strcmp(argv[i], "--probe-only") == 0) {
            probeOnly = true;
        } else if (strcmp(argv[i], "--tool") == 0 && i + 1 < argc) {
            toolName = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-')
                toolArg = argv[++i];
        } else if (strcmp(argv[i], "--verbose") == 0 || strcmp(argv[i], "-v") == 0) {
            cfg.verbose = true;
            sensorOpts.verbose = true;
        } else {
            printUsage(argv[0]);
            return 1;
        }
    }

    if (listSensorsOnly) {
        std::string list = NTIDSensorRegistry::shared().formatSensorList();
        fputs(list.c_str(), stdout);
        return 0;
    }

    if (probeOnly) {
        std::string summary, err;
        auto drv = selectStandaloneSensor(sensorChoice, &err);
        if (!drv || !drv->probeHardwareSummary(summary, &err)) {
            fprintf(stderr, "[ntid:error] hardware probe failed: %s\n", err.c_str());
            return 1;
        }
        printf("%s\n", summary.c_str());
        return 0;
    }

    if (!toolName.empty()) {
        std::string output, err;
        auto drv = selectStandaloneSensor(sensorChoice, &err);
        if (!drv || !drv->runStandaloneTool(toolName, toolArg, output, &err)) {
            fprintf(stderr, "[ntid:error] tool '%s' failed: %s\n", toolName.c_str(), err.c_str());
            return 1;
        }
        printf("%s\n", output.c_str());
        return 0;
    }

    if (geteuid() != 0) {
        fprintf(
            stderr,
            "[ntid:error] daemon mode requires root (use --list-sensors / --probe-only for read-only inspection)\n");
        return 1;
    }

    std::vector<NTIDSensorDescriptor> watchedSensors;
    for (const auto &entry : NTIDSensorRegistry::shared().entries()) {
        if (!entry.desc.serviceClass || entry.desc.serviceClass[0] == '\0')
            continue;
        if (sensorChoice == "auto" || sensorChoice == entry.desc.id)
            watchedSensors.push_back(entry.desc);
    }
    if (watchedSensors.empty()) {
        fprintf(stderr, "[ntid:error] unknown or unsupported sensor '%s'\n", sensorChoice.c_str());
        return 1;
    }

    NTIDKernelClient kernelClient;
    bool kextOpened = false;
    IOReturn openErr = kIOReturnNotFound;
    for (int attempt = 0; attempt < kStartupMaxAttempts; attempt++) {
        if (kernelClient.open(&openErr)) {
            kextOpened = true;
            break;
        }
        if (attempt + 1 < kStartupMaxAttempts)
            usleep(kStartupRetryDelayUs);
    }
    if (!kextOpened) {
        if (openErr == kIOReturnNotFound) {
            fprintf(stderr, "[ntid] NativeTouchID.kext is not active; exiting\n");
            return 0;
        }
        fprintf(stderr, "[ntid:error] failed to open NativeTouchID UserClient (0x%x)\n", openErr);
        return 1;
    }

    NativeTouchIDStatusOut kextStatus {};
    IOReturn statusRet = kernelClient.getStatus(kextStatus);
    if (statusRet != kIOReturnSuccess) {
        fprintf(stderr, "[ntid:error] NativeTouchID.kext getStatus failed: 0x%x\n", statusRet);
        return 1;
    }
    if (kextStatus.abiVersion != NTID_ABI_VERSION) {
        fprintf(stderr,
                "[ntid:error] NativeTouchID.kext ABI mismatch (kext=%u daemon=%u)\n",
                kextStatus.abiVersion,
                NTID_ABI_VERSION);
        return 1;
    }
    if ((kextStatus.flags & kNTIDStatusACMPatched) == 0U) {
        fprintf(stderr, "[ntid:error] NativeTouchID.kext ACM patch inactive (flags=0x%x)\n", kextStatus.flags);
        return 1;
    }

    NativeTouchIDTPMInfoOut tpmInfo {};
    if (kernelClient.getTPMInfo(tpmInfo) == kIOReturnSuccess && tpmInfo.present) {
        cfg.tpmPresent = true;
        cfg.tpmDidVid = tpmInfo.didVid;
        uint8_t tpmKey[32] {};
        NTIDTPMVaultStatus tpmStatus {};
        if (ntid_tpm_ensure_storage_key(kernelClient, tpmKey, &tpmStatus)) {
            cfg.tpmStorageReady = true;
            memcpy(cfg.tpmStorageKey, tpmKey, sizeof(cfg.tpmStorageKey));
            uint64_t counter = 0;
            uint32_t tpmRc = 0;
            bool counterOk = ntid_tpm_nv_ensure_and_read(kernelClient, &counter, &tpmRc);
            const char *tpmTransport = tpmInfo.transport == 2u ? "CRB"
                                       : tpmInfo.transport == 1u ? "TIS"
                                       : "unknown";
            fprintf(stderr,
                    "[ntid] TPM 2.0 present transport=%s did_vid=0x%08x; template key %s; NV counter=%s\n",
                    tpmTransport,
                    tpmInfo.didVid,
                    tpmStatus.storageKeyCreated ? "created and PCR7-sealed" : "unsealed from PCR7 vault",
                    counterOk ? "ready" : "unavailable");
            if (counterOk && cfg.verbose)
                fprintf(stderr, "[ntid] TPM NV 0x%08x counter=%llu\n",
                        NTID_TPM_NV_COUNTER,
                        static_cast<unsigned long long>(counter));
        } else {
            fprintf(stderr,
                    "[ntid:error] TPM present did_vid=0x%08x but template vault unavailable (rc=0x%x err=%d); "
                    "using plaintext template storage\n",
                    tpmInfo.didVid,
                    tpmStatus.lastTpmRc,
                    tpmStatus.lastError);
        }
        memset(tpmKey, 0, sizeof(tpmKey));
    } else {
        fprintf(stderr, "[ntid] TPM 2.0 service not present; using plaintext template storage\n");
    }

    char bridgeIfName[16] {};
    unsigned int bridgeIfIndex = 0;
    bool haveBridgeNcm = false;
    for (int attempt = 0; attempt < kBridgeInterfaceMaxAttempts; attempt++) {
        if (ntid_find_bridge_interface(bridgeIfName, sizeof(bridgeIfName), &bridgeIfIndex)) {
            haveBridgeNcm = true;
            break;
        }
        usleep(kBridgeInterfaceRetryDelayUs);
    }

    NTIDRsdBridge *rsdBridge = nullptr;
    if (haveBridgeNcm) {
        strlcpy(cfg.bridgeInterface, bridgeIfName, sizeof(cfg.bridgeInterface));
        cfg.biometricPort = BM_EOS_T2_BIOMETRIC_PORT;
        cfg.enableEOSDeviceQuery = true;
        if (!ntid_configure_bridge_addresses(bridgeIfName, true)) {
            fprintf(stderr, "[ntid:error] failed to configure T2 link-local addresses on %s\n", bridgeIfName);
        }
        uint64_t chipId = (static_cast<uint64_t>(tpmInfo.didVid) << 32) | tpmInfo.intfCap;
        rsdBridge = ntid_rsd_bridge_start(bridgeIfName, bridgeIfIndex, chipId, cfg.verbose);
        fprintf(stderr, "[ntid] T2 bridge interface=%s ifindex=%u rsd=%s\n",
                bridgeIfName,
                bridgeIfIndex,
                rsdBridge ? "active" : "unavailable");
        if (rsdBridge) {
            fprintf(stderr,
                    "[ntid] T2 RSD listeners: [%s%%%s]:%u [%s%%%s]:%u; BiometricKit port=%u\n",
                    BM_EOS_T2_PEER_IPV6_LL,
                    bridgeIfName,
                    BM_EOS_T2_MULTIVERSE_PORT,
                    BM_EOS_T2_HOST_IPV6_LL,
                    bridgeIfName,
                    BM_EOS_T2_NCM_PORT,
                    BM_EOS_T2_BIOMETRIC_PORT);
        }
    } else {
        fprintf(stderr,
                "[ntid:error] iBridge AppleUSBNCMData interface not found; falling back to legacy loopback endpoint\n");
        strlcpy(cfg.bridgeInterface, BM_EOS_INTERFACE_NAME, sizeof(cfg.bridgeInterface));
        cfg.biometricPort = BM_EOS_BIOMETRIC_PORT;
        cfg.enableEOSDeviceQuery = false;
        if (!ntid_configure_bridge_addresses(BM_EOS_INTERFACE_NAME, true)) {
            fprintf(stderr, "[ntid:error] failed to configure legacy link-local addresses on %s\n",
                    BM_EOS_INTERFACE_NAME);
        }
    }

    NTIDDaemonController controller {};
    controller.kernelClient = &kernelClient;
    controller.cfg = cfg;
    controller.sensorOpts = sensorOpts;
    controller.lifecycleQueue = dispatch_queue_create("com.lzhoang2801.ntid.lifecycle", DISPATCH_QUEUE_SERIAL);
    controller.stopSem = dispatch_semaphore_create(0);
    if (!controller.lifecycleQueue || !controller.stopSem) {
        if (controller.stopSem)
            dispatch_release(controller.stopSem);
        if (controller.lifecycleQueue)
            dispatch_release(controller.lifecycleQueue);
        return 1;
    }

    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    dispatch_source_t sigIntSrc =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGINT, 0, controller.lifecycleQueue);
    dispatch_source_t sigTermSrc =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, controller.lifecycleQueue);
    NTIDDaemonController *ctrlPtr = &controller;
    dispatch_block_t onSignal = ^{
        ctrlPtr->shutdownRequested.store(true);
        ctrlPtr->shutdown();
        dispatch_semaphore_signal(ctrlPtr->stopSem);
    };
    if (sigIntSrc) {
        dispatch_source_set_event_handler(sigIntSrc, onSignal);
        dispatch_resume(sigIntSrc);
    }
    if (sigTermSrc) {
        dispatch_source_set_event_handler(sigTermSrc, onSignal);
        dispatch_resume(sigTermSrc);
    }

    __block bool watchStarted = false;
    dispatch_sync(controller.lifecycleQueue, ^{
        watchStarted = ctrlPtr->startWatching(watchedSensors);
    });

    NTIDBridgeNudge nudge;
    nudge.published = &controller.bridgePublishedFlag;
    if (watchStarted && rsdBridge) {
        if (pthread_create(&nudge.thread, nullptr, bridgeNudgeThread, &nudge) == 0)
            nudge.started = true;
    }

    if (watchStarted)
        dispatch_semaphore_wait(controller.stopSem, DISPATCH_TIME_FOREVER);

    if (sigIntSrc) {
        dispatch_source_cancel(sigIntSrc);
        dispatch_release(sigIntSrc);
    }
    if (sigTermSrc) {
        dispatch_source_cancel(sigTermSrc);
        dispatch_release(sigTermSrc);
    }
    dispatch_sync(controller.lifecycleQueue, ^{
        ctrlPtr->shutdown();
    });
    if (nudge.started) {
        nudge.stop.store(true, std::memory_order_release);
        pthread_join(nudge.thread, nullptr);
        nudge.started = false;
    }
    if (rsdBridge)
        ntid_rsd_bridge_stop(rsdBridge);
    if (haveBridgeNcm)
        (void)ntid_configure_bridge_addresses(bridgeIfName, false);
    else
        (void)ntid_configure_bridge_addresses(BM_EOS_INTERFACE_NAME, false);
    dispatch_release(controller.stopSem);
    dispatch_release(controller.lifecycleQueue);
    return watchStarted ? 0 : 1;
}
