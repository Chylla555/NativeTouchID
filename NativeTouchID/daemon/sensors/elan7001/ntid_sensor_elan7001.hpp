//
// ntid_sensor_elan7001.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef NTID_SENSOR_ELAN7001_HPP
#define NTID_SENSOR_ELAN7001_HPP

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../matcher/sigfm/ntid_sigfm_matcher.hpp"
#include "../../transport/ntid_spi_iokit.hpp"
#include "../ntid_sensor.hpp"

class NTIDElan7001Sensor final : public INTIDSensorDriver {
public:
    static const NTIDSensorDescriptor &staticDescriptor();

    NTIDElan7001Sensor() = default;
    ~NTIDElan7001Sensor() override;

    const NTIDSensorDescriptor &descriptor() const override { return staticDescriptor(); }

    bool probe(std::string *detailOut = nullptr) const override;
    bool open(const NTIDSensorInitOptions &options,
              const NTIDSensorCallbacks &callbacks,
              std::string *errorOut = nullptr) override;
    void close() override;
    bool isOpen() const override { return open_.load(); }

    std::string serialNumber() const override;
    std::string statusSummary() const override;

    bool startEnroll(uint64_t opId,
                     uint32_t uid,
                     const uint8_t identityUUID[16],
                     std::string *errorOut = nullptr) override;
    bool continueEnroll(uint64_t opId, std::string *errorOut = nullptr) override;
    bool startMatch(uint64_t opId,
                    const std::vector<NTIDIdentityBlob> &gallery,
                    bool extendEnroll,
                    bool allowAdaptiveUpdate,
                    std::string *errorOut = nullptr) override;
    bool startPresenceDetect(uint64_t opId, std::string *errorOut = nullptr) override;
    void cancelOperation(uint64_t opId) override;

    void prepareForSleep() override;
    void handleWake() override;

    bool probeHardwareSummary(std::string &summaryOut, std::string *errorOut = nullptr) const override;
    bool runStandaloneTool(const std::string &tool,
                           const std::string &arg,
                           std::string &outputOut,
                           std::string *errorOut = nullptr) const override;

private:
    enum class CaptureMode : uint32_t { Idle = 0, Enroll = 1, Match = 2, PresenceDetect = 3 };
    enum class GuessResult { Fingerprint, Empty, Unknown };

    struct GallerySlot {
        uint32_t uid {0};
        uint8_t uuid[16] {};
        NTIDSigfmTemplate tmpl;
    };

    void logMsg(const char *fmt, ...) const __attribute__((format(printf, 2, 3)));
    bool spiWrite(const uint8_t *tx, uint32_t length, std::string *errorOut = nullptr);
    bool spiWriteRead(const uint8_t *tx,
                      uint32_t txLength,
                      uint8_t *rx,
                      uint32_t rxLength,
                      std::string *errorOut = nullptr);
    bool readRegister(uint8_t reg, uint8_t &valueOut, std::string *errorOut = nullptr);
    bool writeRegister(uint8_t reg, uint8_t value, std::string *errorOut = nullptr);
    bool singleReadByte(uint8_t cmd, uint8_t &valueOut, std::string *errorOut = nullptr);
    bool readStatus(uint8_t &statusOut, std::string *errorOut = nullptr);
    bool selectPage(uint8_t page, std::string *errorOut = nullptr);
    bool startCalibration(std::string *errorOut = nullptr);
    bool writeRegisterTable(const uint8_t (*entries)[2], size_t count, std::string *errorOut = nullptr);
    bool captureHvImage(std::vector<uint16_t> &imageOut, std::string *errorOut = nullptr);
    int meanImage(const std::vector<uint16_t> &image) const;
    bool calibrateHv(std::string *errorOut);
    bool runHardwareInit(std::string *errorOut);

    void renderPressImage(const std::vector<uint16_t> &raw, std::vector<uint8_t> &grayOut) const;
    static void smoothImage(std::vector<uint8_t> &gray, int width, int height);
    GuessResult guessImage(const std::vector<uint16_t> &raw) const;

    bool armOperation(CaptureMode mode, uint64_t opId, std::string *errorOut);
    bool sleepInterruptible(uint32_t milliseconds);
    void workerLoop();
    bool runArmedCycle();
    void processCapturedFrame(CaptureMode mode, uint64_t opId, const std::vector<uint8_t> &gray);

    NTIDSensorInitOptions options_ {};
    NTIDSensorCallbacks callbacks_ {};
    NTIDSpiIokit spi_;
    NTIDSigfmMatcher matcher_ {true};

    uint32_t sensorWidth_ {0};
    uint32_t sensorHeight_ {0};
    uint8_t sensorIcVersion_ {0};
    std::vector<uint16_t> background_;
    std::vector<uint16_t> lastImage_;
    std::vector<uint8_t> hvBuffer_;
    std::string statusSummary_ {"elan7001:closed"};

    mutable std::mutex stateMutex_;
    std::condition_variable stateCv_;
    std::thread worker_;
    std::atomic<bool> open_ {false};
    std::atomic<bool> stopWorker_ {false};
    std::atomic<bool> sleeping_ {false};
    bool pendingWakeReinit_ {false};
    std::atomic<CaptureMode> requestedMode_ {CaptureMode::Idle};
    std::atomic<bool> cancelCurrentWait_ {false};
    std::atomic<uint64_t> activeOpId_ {0};
    std::vector<GallerySlot> activeGallery_;
    bool allowAdaptiveUpdate_ {true};

    uint64_t workerEnrollOpId_ {0};
    uint64_t workerMatchOpId_ {0};
    NTIDSigfmTemplate pendingEnrollTemplate_;
    std::vector<GallerySlot> workerGallery_;
    bool workerAllowAdaptiveUpdate_ {true};
};

#endif
