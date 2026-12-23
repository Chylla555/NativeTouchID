//
// ntid_rsd_bridge.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// T2 RemoteServiceDiscovery / RemoteXPC bridge. Protocol values follow the
// live macOS measurements documented by VirtualT2-Synaptics-TouchID:
//   MultiverseSupport + remoted connect to [fe80::aede:48ff:fe33:4455%enX]:59602
//   NCM fallback connects to [fe80::aede:48ff:fe00:1122%enX]:58783
//   Handshake advertises ProductType iBridge2,16 with
//   Services["com.apple.eos.BiometricKit"].Port = "59610".
//

#include "ntid_rsd_bridge.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uuid/uuid.h>
#include <xpc/xpc.h>

#include <atomic>
#include <string>
#include <vector>

#include "bm_wire.h"

extern char **environ;

namespace {

constexpr uint16_t kMultiversePort = BM_EOS_T2_MULTIVERSE_PORT;
constexpr uint16_t kNcmPort = BM_EOS_T2_NCM_PORT;
constexpr const char *kHostIPv6LL = BM_EOS_T2_HOST_IPV6_LL;
constexpr const char *kPeerIPv6LL = BM_EOS_T2_PEER_IPV6_LL;
constexpr const char *kBiometricPortString = "59610";

using xpc_remote_connection_t = void *;
using FnGetFailsafeFlags = uint64_t (*)(void);
using FnCreateWithFd = xpc_remote_connection_t (*)(int fd,
                                                   dispatch_queue_t queue,
                                                   uint64_t versionFlags,
                                                   uint64_t flags);
using FnSetEventHandler = void (*)(xpc_remote_connection_t conn, void (^handler)(xpc_object_t event));
using FnActivate = void (*)(xpc_remote_connection_t conn);
using FnCancel = void (*)(xpc_remote_connection_t conn);
using FnSendMessage = void (*)(xpc_remote_connection_t conn, xpc_object_t message);

struct RxpcApi {
    void *dl {nullptr};
    FnGetFailsafeFlags getFailsafeFlags {nullptr};
    FnCreateWithFd createWithFd {nullptr};
    FnSetEventHandler setEventHandler {nullptr};
    FnActivate activate {nullptr};
    FnCancel cancel {nullptr};
    FnSendMessage sendMessage {nullptr};
};

bool loadRxpcApi(RxpcApi &api) {
    memset(&api, 0, sizeof(api));
    api.dl = dlopen("/System/Library/PrivateFrameworks/RemoteXPC.framework/RemoteXPC", RTLD_LAZY);
    if (!api.dl)
        return false;
    api.getFailsafeFlags = reinterpret_cast<FnGetFailsafeFlags>(
        dlsym(api.dl, "xpc_remote_connection_get_failsafe_version_flags"));
    api.createWithFd = reinterpret_cast<FnCreateWithFd>(
        dlsym(api.dl, "xpc_remote_connection_create_with_connected_fd"));
    api.setEventHandler = reinterpret_cast<FnSetEventHandler>(
        dlsym(api.dl, "xpc_remote_connection_set_event_handler"));
    api.activate = reinterpret_cast<FnActivate>(dlsym(api.dl, "xpc_remote_connection_activate"));
    api.cancel = reinterpret_cast<FnCancel>(dlsym(api.dl, "xpc_remote_connection_cancel"));
    api.sendMessage = reinterpret_cast<FnSendMessage>(dlsym(api.dl, "xpc_remote_connection_send_message"));
    return api.getFailsafeFlags && api.createWithFd && api.setEventHandler &&
           api.activate && api.cancel && api.sendMessage;
}

xpc_object_t buildT2Handshake(const uuid_t devUuid, uuid_t fallbackBootUuid, uint64_t ecid) {
    uuid_t bootUuid {};
    char liveUuid[40] {};
    size_t liveUuidSize = sizeof(liveUuid);
    if (sysctlbyname("kern.bridge.bootsessionuuid", liveUuid, &liveUuidSize, nullptr, 0) == 0 &&
        uuid_parse(liveUuid, bootUuid) == 0) {
        // Use the live bridge boot session UUID when present.
    } else {
        uuid_copy(bootUuid, fallbackBootUuid);
    }

    xpc_object_t msg = xpc_dictionary_create(nullptr, nullptr, 0);
    if (!msg)
        return nullptr;
    xpc_dictionary_set_string(msg, "MessageType", "Handshake");
    xpc_dictionary_set_uint64(msg, "MessagingProtocolVersion", 7u);
    xpc_dictionary_set_uuid(msg, "UUID", devUuid);

    xpc_object_t props = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_string(props, "ProductType", "iBridge2,16");
    xpc_dictionary_set_string(props, "HWModel", "J214kAP");
    xpc_dictionary_set_string(props, "BuildVersion", "24P6010");
    xpc_dictionary_set_string(props, "OSVersion", "24P6010");
    xpc_dictionary_set_string(props, "BridgeVersion", "22.16.15072.0.0,0");
    xpc_dictionary_set_uint64(props, "BoardRevision", 4u);
    xpc_dictionary_set_uint64(props, "UniqueChipID", ecid);
    xpc_dictionary_set_uuid(props, "BootSessionUUID", bootUuid);
    xpc_dictionary_set_bool(props, "EffectiveProductionStatusAp", true);
    xpc_dictionary_set_bool(props, "HasSEP", true);
    xpc_dictionary_set_value(msg, "Properties", props);
    xpc_release(props);

    xpc_object_t services = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_object_t bkSvc = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_string(bkSvc, "Port", kBiometricPortString);
    xpc_dictionary_set_string(bkSvc, "Entitlement", "com.apple.private.bmk.remote.allow");
    xpc_object_t bkProps = xpc_dictionary_create(nullptr, nullptr, 0);
    xpc_dictionary_set_value(bkSvc, "Properties", bkProps);
    xpc_release(bkProps);
    xpc_dictionary_set_value(services, "com.apple.eos.BiometricKit", bkSvc);
    xpc_release(bkSvc);
    xpc_dictionary_set_value(msg, "Services", services);
    xpc_release(services);
    return msg;
}

int openIPv6Listener(const char *ipv6, uint32_t ifIndex, uint16_t port) {
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));

    struct sockaddr_in6 addr {};
    addr.sin6_len = sizeof(addr);
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(port);
    addr.sin6_scope_id = ifIndex;
    if (inet_pton(AF_INET6, ipv6, &addr.sin6_addr) != 1) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
        listen(fd, 4) != 0) {
        int savedErrno = errno;
        close(fd);
        errno = savedErrno;
        return -1;
    }
    return fd;
}

} // namespace

struct NTIDRsdBridge {
    RxpcApi api {};
    pthread_t thread {};
    std::atomic<bool> stop {false};
    dispatch_queue_t rxpcQueue {nullptr};
    uint64_t ecid {0};
    uuid_t devUuid {};
    uuid_t bootUuid {};
    char bsdName[IFNAMSIZ] {};
    unsigned int ifIndex {0};
    bool verbose {false};
    int mvFd {-1};
    int ncmFd {-1};
    bool mvBindLogged {false};
    bool ncmBindLogged {false};
};

namespace {

void serveAcceptedPeer(NTIDRsdBridge *b, int cfd, uint16_t port) {
    if (!b || cfd < 0)
        return;
    if (b->verbose)
        fprintf(stderr, "[ntid] RSD accepted remoted connection port=%u (fd=%d)\n", port, cfd);

    uint64_t verFlags = b->api.getFailsafeFlags();
    xpc_remote_connection_t rconn = b->api.createWithFd(cfd, b->rxpcQueue, verFlags, 1u);
    if (!rconn) {
        fprintf(stderr, "[ntid:error] RSD xpc_remote_connection_create_with_connected_fd failed\n");
        close(cfd);
        return;
    }

    __block bool sentHandshake = false;
    NTIDRsdBridge *bridge = b;
    b->api.setEventHandler(rconn, ^(xpc_object_t event) {
        if (!event)
            return;
        if (xpc_get_type(event) == XPC_TYPE_ERROR) {
            const char *desc = xpc_dictionary_get_string(event, XPC_ERROR_KEY_DESCRIPTION);
            if (bridge->verbose)
                fprintf(stderr, "[ntid] RSD connection closed/error port=%u: %s\n",
                        port,
                        desc ? desc : "(unknown)");
            bridge->api.cancel(rconn);
            return;
        }
        if (xpc_get_type(event) != XPC_TYPE_DICTIONARY)
            return;
        const char *msgType = xpc_dictionary_get_string(event, "MessageType");
        if (!msgType)
            return;
        if (bridge->verbose)
            fprintf(stderr, "[ntid] RSD port=%u MessageType=%s\n", port, msgType);

        if (strcmp(msgType, "StartTls") == 0) {
            xpc_object_t rsp = xpc_dictionary_create(nullptr, nullptr, 0);
            xpc_dictionary_set_string(rsp, "MessageType", "StartTls");
            xpc_dictionary_set_bool(rsp, "YesNo", false);
            xpc_dictionary_set_uint64(rsp, "TlsPolicy", 0u);
            bridge->api.sendMessage(rconn, rsp);
            xpc_release(rsp);
            if (!sentHandshake) {
                sentHandshake = true;
                if (xpc_object_t hs = buildT2Handshake(bridge->devUuid, bridge->bootUuid, bridge->ecid)) {
                    bridge->api.sendMessage(rconn, hs);
                    xpc_release(hs);
                    if (bridge->verbose)
                        fprintf(stderr, "[ntid] RSD sent StartTls(No) + Handshake (iBridge2,16) port=%u\n", port);
                }
            }
        } else if (strcmp(msgType, "Handshake") == 0) {
            if (!sentHandshake) {
                sentHandshake = true;
                if (xpc_object_t hs = buildT2Handshake(bridge->devUuid, bridge->bootUuid, bridge->ecid)) {
                    bridge->api.sendMessage(rconn, hs);
                    xpc_release(hs);
                }
            }
            if (bridge->verbose)
                fprintf(stderr, "[ntid] RSD remoted Handshake completed port=%u (iBridge2,16 / 24P6010)\n", port);
        } else if (strcmp(msgType, "Heartbeat") == 0) {
            xpc_object_t reply = xpc_dictionary_create_reply(event);
            if (reply) {
                uint64_t seq = xpc_dictionary_get_uint64(event, "SequenceNumber");
                xpc_dictionary_set_string(reply, "MessageType", "Heartbeat");
                xpc_dictionary_set_uint64(reply, "SequenceNumber", seq);
                bridge->api.sendMessage(rconn, reply);
                xpc_release(reply);
            }
        } else if (strcmp(msgType, "Timesync") == 0) {
            xpc_object_t reply = xpc_dictionary_create_reply(event);
            if (reply) {
                xpc_dictionary_set_string(reply, "Result", "Ok");
                bridge->api.sendMessage(rconn, reply);
                xpc_release(reply);
            }
        }
    });
    b->api.activate(rconn);
}

void *rsdBridgeThread(void *arg) {
    auto *b = static_cast<NTIDRsdBridge *>(arg);
    while (!b->stop.load()) {
        if (b->mvFd < 0) {
            b->mvFd = openIPv6Listener(kPeerIPv6LL, b->ifIndex, kMultiversePort);
            if (b->mvFd >= 0) {
                b->mvBindLogged = false;
                if (b->verbose)
                    fprintf(stderr, "[ntid] RSD listening on [%s%%%s]:%u\n",
                            kPeerIPv6LL, b->bsdName, kMultiversePort);
            } else if (!b->mvBindLogged) {
                b->mvBindLogged = true;
                if (b->verbose)
                    fprintf(stderr, "[ntid:error] RSD bind [%s%%%s]:%u failed: %s\n",
                            kPeerIPv6LL, b->bsdName, kMultiversePort, strerror(errno));
            }
        }
        if (b->ncmFd < 0) {
            b->ncmFd = openIPv6Listener(kHostIPv6LL, b->ifIndex, kNcmPort);
            if (b->ncmFd >= 0) {
                b->ncmBindLogged = false;
                if (b->verbose)
                    fprintf(stderr, "[ntid] RSD fallback listening on [%s%%%s]:%u\n",
                            kHostIPv6LL, b->bsdName, kNcmPort);
            } else if (!b->ncmBindLogged) {
                b->ncmBindLogged = true;
                if (b->verbose)
                    fprintf(stderr, "[ntid:error] RSD bind [%s%%%s]:%u failed: %s\n",
                            kHostIPv6LL, b->bsdName, kNcmPort, strerror(errno));
            }
        }
        if (b->mvFd < 0 && b->ncmFd < 0) {
            usleep(250000);
            continue;
        }

        struct pollfd pfds[2] {};
        int nfds = 0;
        int portIdx[2] = {-1, -1};
        if (b->mvFd >= 0) {
            pfds[nfds].fd = b->mvFd;
            pfds[nfds].events = POLLIN;
            portIdx[nfds++] = kMultiversePort;
        }
        if (b->ncmFd >= 0) {
            pfds[nfds].fd = b->ncmFd;
            pfds[nfds].events = POLLIN;
            portIdx[nfds++] = kNcmPort;
        }
        int pr = poll(pfds, static_cast<nfds_t>(nfds), 250);
        if (pr <= 0)
            continue;
        for (int i = 0; i < nfds; ++i) {
            if ((pfds[i].revents & POLLIN) == 0)
                continue;
            int cfd = accept(pfds[i].fd, nullptr, nullptr);
            if (cfd >= 0)
                serveAcceptedPeer(b, cfd, static_cast<uint16_t>(portIdx[i]));
        }
    }
    if (b->mvFd >= 0)
        close(b->mvFd);
    if (b->ncmFd >= 0)
        close(b->ncmFd);
    b->mvFd = -1;
    b->ncmFd = -1;
    return nullptr;
}

bool runIfconfig(std::vector<std::string> args) {
    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (auto &s : args)
        argv.push_back(const_cast<char *>(s.c_str()));
    argv.push_back(nullptr);
    pid_t pid = -1;
    int rc = posix_spawn(&pid, "/sbin/ifconfig", nullptr, nullptr, argv.data(), environ);
    if (rc != 0)
        return false;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0)
        return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace

bool ntid_find_bridge_interface(char *outName, size_t outCap, unsigned int *outIndex) {
    if (!outName || outCap == 0)
        return false;
    outName[0] = '\0';
    if (outIndex)
        *outIndex = 0;

    CFMutableDictionaryRef match = IOServiceMatching("IOEthernetInterface");
    if (!match)
        return false;
    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter) != KERN_SUCCESS)
        return false;

    bool found = false;
    io_service_t svc = IO_OBJECT_NULL;
    while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        /* Match the stock iBridge NCM signature: an IOEthernetInterface whose
         * AppleUSBNCMData parent advertises IOModel=iBridge (MacBookPro16,2
         * layout). This avoids leaving a synthetic marker property in IORegistry. */
        CFTypeRef model = IORegistryEntrySearchCFProperty(svc,
                                                          kIOServicePlane,
                                                          CFSTR("IOModel"),
                                                          kCFAllocatorDefault,
                                                          kIORegistryIterateRecursively |
                                                              kIORegistryIterateParents);
        bool isIBridge = false;
        if (model && CFGetTypeID(model) == CFStringGetTypeID()) {
            isIBridge = CFStringCompare(static_cast<CFStringRef>(model),
                                        CFSTR("iBridge"),
                                        0) == kCFCompareEqualTo;
        }
        if (model)
            CFRelease(model);

        bool pathMatches = false;
        if (isIBridge) {
            char path[512] {};
            if (IORegistryEntryGetPath(svc, kIOServicePlane, path) == KERN_SUCCESS) {
                pathMatches = strstr(path, "/AppleUSBNCMData/") != nullptr ||
                              strstr(path, "/NativeTouchIDNCM/") != nullptr;
            }
        }

        if (isIBridge && pathMatches) {
            CFTypeRef bsd = IORegistryEntryCreateCFProperty(svc, CFSTR("BSD Name"), kCFAllocatorDefault, 0);
            if (bsd && CFGetTypeID(bsd) == CFStringGetTypeID()) {
                if (CFStringGetCString(static_cast<CFStringRef>(bsd), outName, static_cast<CFIndex>(outCap),
                                       kCFStringEncodingUTF8)) {
                    found = true;
                    if (outIndex)
                        *outIndex = if_nametoindex(outName);
                }
            }
            if (bsd)
                CFRelease(bsd);
            IOObjectRelease(svc);
            break;
        }
        IOObjectRelease(svc);
    }
    IOObjectRelease(iter);
    return found && outIndex ? (*outIndex != 0) : found;
}

namespace {

bool interfaceHasIPv6(const char *bsdName, const char *addrStr) {
    struct in6_addr want {};
    if (inet_pton(AF_INET6, addrStr, &want) != 1)
        return false;
    struct ifaddrs *ifap = nullptr;
    if (getifaddrs(&ifap) != 0)
        return false;
    bool found = false;
    for (struct ifaddrs *ifa = ifap; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || !ifa->ifa_addr)
            continue;
        if (strcmp(ifa->ifa_name, bsdName) != 0 || ifa->ifa_addr->sa_family != AF_INET6)
            continue;
        const auto *sin6 = reinterpret_cast<const struct sockaddr_in6 *>(ifa->ifa_addr);
        struct in6_addr have = sin6->sin6_addr;
        have.s6_addr[2] = 0;
        have.s6_addr[3] = 0;
        if (memcmp(&have, &want, sizeof(want)) == 0) {
            found = true;
            break;
        }
    }
    freeifaddrs(ifap);
    return found;
}

} // namespace

bool ntid_configure_bridge_addresses(const char *bsdName, bool add) {
    if (!bsdName || bsdName[0] == '\0')
        return false;
    for (const char *p = bsdName; *p; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')))
            return false;
    }

    bool ok = true;
    if (add)
        ok = runIfconfig({"ifconfig", bsdName, "up"});

    const char *addrs[2] = {BM_EOS_T2_HOST_IPV6_LL, BM_EOS_T2_PEER_IPV6_LL};
    for (const char *addr : addrs) {
        const bool present = interfaceHasIPv6(bsdName, addr);
        if (add && present)
            continue;
        if (!add && !present)
            continue;
        std::string scoped = std::string(addr) + "%" + bsdName;
        std::string mode = add ? "alias" : "-alias";
        bool rc = runIfconfig({"ifconfig", bsdName, "inet6", scoped, "prefixlen", "64", mode});
        if (add)
            ok = ok && rc;
    }
    if (add) {
        for (const char *addr : addrs)
            ok = ok && interfaceHasIPv6(bsdName, addr);
    }
    return ok;
}

NTIDRsdBridge *ntid_rsd_bridge_start(const char *bsdName,
                                     unsigned int ifIndex,
                                     uint64_t uniqueChipId,
                                     bool verbose) {
    if (!bsdName || bsdName[0] == '\0' || ifIndex == 0)
        return nullptr;
    auto *b = new NTIDRsdBridge;
    if (!b)
        return nullptr;
    if (!loadRxpcApi(b->api)) {
        fprintf(stderr, "[ntid:error] RemoteXPC.framework symbols unavailable; T2 RSD bridge disabled\n");
        delete b;
        return nullptr;
    }
    b->ecid = uniqueChipId ? uniqueChipId : 0x001B15D100070055ULL;
    static const uuid_t kDevUuid = {
        0x4E, 0x54, 0x49, 0x44, 0x2D, 0x54, 0x32, 0x42,
        0x80, 0x02, 0x15, 0xD1, 0x00, 0x1B, 0x96, 0x70
    };
    uuid_copy(b->devUuid, kDevUuid);
    char liveUuid[40] {};
    size_t liveUuidSize = sizeof(liveUuid);
    if (sysctlbyname("kern.bridge.bootsessionuuid", liveUuid, &liveUuidSize, nullptr, 0) == 0 &&
        uuid_parse(liveUuid, b->bootUuid) == 0) {
        // Synced live bridge boot UUID.
    } else {
        uuid_generate(b->bootUuid);
    }
    strlcpy(b->bsdName, bsdName, sizeof(b->bsdName));
    b->ifIndex = ifIndex;
    b->verbose = verbose;
    b->rxpcQueue = dispatch_queue_create("com.lzhoang2801.ntid.rsd", DISPATCH_QUEUE_SERIAL);
    if (!b->rxpcQueue) {
        if (b->api.dl)
            dlclose(b->api.dl);
        delete b;
        return nullptr;
    }
    if (pthread_create(&b->thread, nullptr, rsdBridgeThread, b) != 0) {
        dispatch_release(b->rxpcQueue);
        if (b->api.dl)
            dlclose(b->api.dl);
        delete b;
        return nullptr;
    }
    return b;
}

void ntid_rsd_bridge_stop(NTIDRsdBridge *bridge) {
    if (!bridge)
        return;
    bridge->stop.store(true);
    pthread_join(bridge->thread, nullptr);
    if (bridge->rxpcQueue) {
        dispatch_release(bridge->rxpcQueue);
        bridge->rxpcQueue = nullptr;
    }
    if (bridge->api.dl) {
        dlclose(bridge->api.dl);
        bridge->api.dl = nullptr;
    }
    delete bridge;
}
