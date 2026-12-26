//
// ntid_sensor_elan7001.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#include "ntid_sensor_elan7001.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr uint8_t kSensorWidth = 80U;
constexpr uint8_t kSensorHeight = 80U;
constexpr uint32_t kSensorPixels = static_cast<uint32_t>(kSensorWidth) * static_cast<uint32_t>(kSensorHeight);
constexpr uint32_t kHvRowPadding = 48U;
constexpr uint32_t kHvReadLength =
    static_cast<uint32_t>(kSensorHeight) * (static_cast<uint32_t>(kSensorWidth) * 2U + kHvRowPadding);
constexpr uint32_t kEnrollSamples = 8U;
constexpr uint32_t kPressMaxAttempts = 3U;
constexpr uint32_t kSettleDelayMs = 120U;
constexpr uint32_t kFingerUpDebounceMs = 80U;
constexpr int kFingerDebounceFrames = 2;
constexpr uint32_t kHvCaptureTimeoutUs = 50U * 1000U;
constexpr uint32_t kResetDelayMs = 4U;
constexpr int kHvTargetMean = 3000;
constexpr int kHvMeanOkDiff = 100;
constexpr int kRealInvalidPercentMax = 3;
constexpr int kEmptyInvalidPercentMin = 6;
constexpr double kRealStddevSqMin = 592.0 * 592.0;
constexpr double kEmptyStddevSqMax = 100.0 * 100.0;

constexpr uint8_t kCmdCapture = 0x01U;
constexpr uint8_t kCmdStartCalibration = 0x04U;
constexpr uint8_t kCmdSelectPage = 0x07U;
constexpr uint8_t kCmdReadHeight = 0x08U;
constexpr uint8_t kCmdReadWidth = 0x09U;
constexpr uint8_t kCmdReadVersion = 0x0AU;
constexpr uint8_t kCmdReadStatus = 0x03U;
constexpr uint8_t kCmdReadImage = 0x10U;
constexpr uint8_t kCmdSoftwareReset = 0x31U;
constexpr uint8_t kStatusImageReady = 0x04U;

constexpr uint8_t kCalibrationPage0[][2] {
    {0x00, 0x5a}, {0x01, 0x00}, {0x02, 0x4f}, {0x03, 0x00}, {0x04, 0x4f}, {0x05, 0xa0}, {0x06, 0x00},
    {0x07, 0x00}, {0x08, 0x00}, {0x09, 0x04}, {0x0a, 0x74}, {0x0b, 0x05}, {0x0c, 0x08}, {0x0d, 0x00},
    {0x0e, 0x00}, {0x0f, 0x14}, {0x10, 0x3c}, {0x11, 0x41}, {0x12, 0x0c}, {0x13, 0x00}, {0x14, 0x00},
    {0x15, 0x04}, {0x16, 0x02}, {0x17, 0x00}, {0x18, 0x01}, {0x19, 0xf4}, {0x1a, 0x00}, {0x1b, 0x00},
    {0x1c, 0x00}, {0x1d, 0x00}, {0x1e, 0x00}, {0x1f, 0x00}, {0x20, 0x00}, {0x21, 0x80}, {0x22, 0x06},
    {0x23, 0x00}, {0x24, 0x00}, {0x25, 0x00}, {0x26, 0x00}, {0x27, 0x00}, {0x28, 0x00}, {0x29, 0x04},
    {0x2a, 0x5f}, {0x2b, 0xe2}, {0x2c, 0xa0}, {0x2d, 0x00}, {0x2e, 0xff}, {0x2f, 0x40}, {0x30, 0x01},
    {0x31, 0x38}, {0x32, 0x00}, {0x33, 0x00}, {0x34, 0x00}, {0x35, 0x1f}, {0x36, 0xff}, {0x37, 0x00},
    {0x38, 0x00}, {0x39, 0x00}, {0x3a, 0x00},
};

constexpr uint8_t kCalibrationPage1[][2] {
    {0x00, 0x7b}, {0x01, 0x7f}, {0x02, 0x77}, {0x03, 0xd4}, {0x04, 0x7d}, {0x05, 0x19}, {0x06, 0x80},
    {0x07, 0x40}, {0x08, 0x11}, {0x09, 0x00}, {0x0a, 0x00}, {0x0b, 0x14}, {0x0c, 0x00}, {0x0d, 0x00},
    {0x0e, 0x32}, {0x0f, 0x02}, {0x10, 0x08}, {0x11, 0x6c}, {0x12, 0x00}, {0x13, 0x00}, {0x14, 0x32},
    {0x15, 0x01}, {0x16, 0x16}, {0x17, 0x01}, {0x18, 0x14}, {0x19, 0x01}, {0x1a, 0x16}, {0x1b, 0x01},
    {0x1c, 0x17}, {0x1d, 0x01}, {0x1e, 0x0a}, {0x1f, 0x01}, {0x20, 0x0a}, {0x21, 0x02}, {0x22, 0x08},
    {0x23, 0x29}, {0x24, 0x00}, {0x25, 0x0c}, {0x26, 0x1a}, {0x27, 0x30}, {0x28, 0x1a}, {0x29, 0x30},
    {0x2a, 0x00}, {0x2b, 0x00}, {0x2c, 0x01}, {0x2d, 0x16}, {0x2e, 0x01}, {0x2f, 0x17}, {0x30, 0x03},
    {0x31, 0x2d}, {0x32, 0x03}, {0x33, 0x2d}, {0x34, 0x14}, {0x35, 0x00}, {0x36, 0x00}, {0x37, 0x00},
    {0x38, 0x00}, {0x39, 0x03}, {0x3a, 0xfe}, {0x3b, 0x00}, {0x3c, 0x00}, {0x3d, 0x02}, {0x3e, 0x00},
    {0x3f, 0x00},
};

constexpr uint32_t kGaussianKernel[7] {34U, 111U, 218U, 298U, 218U, 111U, 34U};

bool failWith(std::string *errorOut, const std::string &message) {
    if (errorOut)
        *errorOut = message;
    return false;
}

} // namespace

const NTIDSensorDescriptor &NTIDElan7001Sensor::staticDescriptor() {
    static const NTIDSensorDescriptor kDesc {"elan7001",
                                             "ELAN7001/eFSA80SC SPI Fingerprint Sensor",
                                             "NativeTouchIDSPI",
                                             kNTIDSensorCapMatchOnHost,
                                             kEnrollSamples,
                                             "ELAN7001-eFSA80SC"};
    return kDesc;
}

NTIDElan7001Sensor::~NTIDElan7001Sensor() { close(); }

void NTIDElan7001Sensor::logMsg(const char *fmt, ...) const {
    char buf[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (callbacks_.onLog)
        callbacks_.onLog(std::string("[elan7001] ") + buf);
    else if (options_.verbose)
        fprintf(stderr, "[elan7001] %s\n", buf);
}

bool NTIDElan7001Sensor::probe(std::string *detailOut) const {
    return NTIDSpiIokit::servicePresent(detailOut);
}

bool NTIDElan7001Sensor::probeHardwareSummary(std::string &summaryOut, std::string *errorOut) const {
    std::string detail;
    if (!probe(&detail))
        return failWith(errorOut, "NativeTouchIDSPI is not published");
    summaryOut = "elan7001 present: " + detail;

    NTIDSpiIokit spi;
    std::string openErr;
    if (!spi.open(&openErr, true)) {
        summaryOut += " service_open=unavailable(" + openErr + ")";
        return true;
    }
    NtidSpiInfo info {};
    std::string infoErr;
    if (!spi.getInfo(info, &infoErr)) {
        summaryOut += " info_error=" + infoErr;
        return true;
    }
    std::string formatted;
    NTIDSpiIokit::formatInfo(info, formatted);
    summaryOut += " " + formatted;
    return true;
}

std::string NTIDElan7001Sensor::serialNumber() const { return staticDescriptor().serialFallback; }

std::string NTIDElan7001Sensor::statusSummary() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return statusSummary_;
}

bool NTIDElan7001Sensor::runStandaloneTool(const std::string &tool,
                                           const std::string &arg,
                                           std::string &outputOut,
                                           std::string *errorOut) const {
    (void)arg;
    if (tool == "self-test")
        return NTIDSigfmMatcher::runSelfTest(outputOut, errorOut);
    return failWith(errorOut, "unsupported tool '" + tool + "' for sensor 'elan7001' (available: self-test)");
}

bool NTIDElan7001Sensor::spiWrite(const uint8_t *tx, uint32_t length, std::string *errorOut) {
    return spi_.transfer(tx, length, nullptr, 0, 0, errorOut);
}

bool NTIDElan7001Sensor::spiWriteRead(const uint8_t *tx,
                                      uint32_t txLength,
                                      uint8_t *rx,
                                      uint32_t rxLength,
                                      std::string *errorOut) {
    return spi_.transfer(tx, txLength, rx, rxLength, 0, errorOut);
}

bool NTIDElan7001Sensor::readRegister(uint8_t reg, uint8_t &valueOut, std::string *errorOut) {
    const uint8_t cmd[1] {static_cast<uint8_t>(reg | 0x40U)};
    return spiWriteRead(cmd, 1, &valueOut, 1, errorOut);
}

bool NTIDElan7001Sensor::writeRegister(uint8_t reg, uint8_t value, std::string *errorOut) {
    const uint8_t cmd[2] {static_cast<uint8_t>(reg | 0x80U), value};
    return spiWrite(cmd, 2, errorOut);
}

bool NTIDElan7001Sensor::singleReadByte(uint8_t cmd, uint8_t &valueOut, std::string *errorOut) {
    const uint8_t tx[2] {cmd, 0xFFU};
    return spiWriteRead(tx, 2, &valueOut, 1, errorOut);
}

bool NTIDElan7001Sensor::readStatus(uint8_t &statusOut, std::string *errorOut) {
    return singleReadByte(kCmdReadStatus, statusOut, errorOut);
}

bool NTIDElan7001Sensor::selectPage(uint8_t page, std::string *errorOut) {
    const uint8_t tx[2] {kCmdSelectPage, page};
    return spiWrite(tx, 2, errorOut);
}

bool NTIDElan7001Sensor::startCalibration(std::string *errorOut) {
    const uint8_t tx[1] {kCmdStartCalibration};
    return spiWrite(tx, 1, errorOut);
}

bool NTIDElan7001Sensor::writeRegisterTable(const uint8_t (*entries)[2],
                                            size_t count,
                                            std::string *errorOut) {
    for (size_t i = 0; i < count; i++) {
        if (!writeRegister(entries[i][0], entries[i][1], errorOut))
            return false;
    }
    return true;
}

int NTIDElan7001Sensor::meanImage(const std::vector<uint16_t> &image) const {
    if (image.empty())
        return 0;
    uint64_t total = 0;
    for (uint16_t pixel : image)
        total += pixel;
    return static_cast<int>(total / image.size());
}

bool NTIDElan7001Sensor::captureHvImage(std::vector<uint16_t> &imageOut, std::string *errorOut) {
    if (hvBuffer_.size() != kHvReadLength)
        return failWith(errorOut, "HV capture buffer is not initialized");

    const uint8_t captureCmd[1] {kCmdCapture};
    if (!spiWrite(captureCmd, 1, errorOut))
        return false;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(kHvCaptureTimeoutUs);
    uint8_t lastStatus = 0xFFU;
    for (;;) {
        if (!readStatus(lastStatus, errorOut))
            return false;
        if ((lastStatus & kStatusImageReady) != 0U)
            break;
        if (std::chrono::steady_clock::now() >= deadline) {
            char buf[128];
            snprintf(buf, sizeof(buf), "timed out waiting for ELAN image (status=0x%02x)", lastStatus);
            return failWith(errorOut, buf);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }

    const uint8_t readCmd[2] {kCmdReadImage, 0x00U};
    if (!spiWriteRead(readCmd, 2, hvBuffer_.data(), static_cast<uint32_t>(hvBuffer_.size()), errorOut))
        return false;

    std::vector<uint16_t> parsed(kSensorPixels, 0);
    size_t outIndex = 0;
    uint16_t value = 0;
    for (size_t i = 0; i < hvBuffer_.size() && outIndex < static_cast<size_t>(kSensorPixels) * 2U; i++) {
        const uint8_t byte = hvBuffer_[i];
        if (byte == 0xFFU)
            continue;
        if ((outIndex & 1U) != 0U) {
            value = static_cast<uint16_t>((value << 8) | byte);
            parsed[outIndex / 2U] = value;
        } else {
            value = byte;
        }
        outIndex++;
    }
    if (outIndex != static_cast<size_t>(kSensorPixels) * 2U) {
        char buf[128];
        snprintf(buf, sizeof(buf), "short ELAN image: %zu/%u bytes", outIndex, kSensorPixels * 2U);
        return failWith(errorOut, buf);
    }
    imageOut.swap(parsed);
    return true;
}

bool NTIDElan7001Sensor::calibrateHv(std::string *errorOut) {
    if (!selectPage(0, errorOut) || !startCalibration(errorOut) || !writeRegister(0x00, 0x5A, errorOut) ||
        !writeRegisterTable(kCalibrationPage0, sizeof(kCalibrationPage0) / sizeof(kCalibrationPage0[0]), errorOut) ||
        !selectPage(1, errorOut) ||
        !writeRegisterTable(kCalibrationPage1, sizeof(kCalibrationPage1) / sizeof(kCalibrationPage1[0]), errorOut) ||
        !selectPage(0, errorOut))
        return false;

    uint16_t gdac = 0x100U;
    uint16_t step = 0x100U;
    uint16_t bestGdac = 0U;
    uint16_t bestDiff = 0xFFFFU;
    std::vector<uint16_t> image;

    for (int iteration = 0; iteration < 32; iteration++) {
        if (!writeRegister(0x06, static_cast<uint8_t>((gdac >> 2) & 0xFFU), errorOut) ||
            !writeRegister(0x07, static_cast<uint8_t>(gdac & 0x03U), errorOut) ||
            !captureHvImage(image, errorOut))
            return false;
        const int mean = meanImage(image);
        const int diff = std::abs(mean - kHvTargetMean);
        if (options_.verbose)
            logMsg("hv calibration gdac=0x%04x mean=%d diff=%d", gdac, mean, diff);
        if (diff < kHvMeanOkDiff)
            break;
        if (diff < bestDiff) {
            bestDiff = static_cast<uint16_t>(diff);
            bestGdac = gdac;
        }
        step = static_cast<uint16_t>(step / 2U);
        if (step == 0U) {
            gdac = bestGdac;
            if (!writeRegister(0x06, static_cast<uint8_t>((gdac >> 2) & 0xFFU), errorOut) ||
                !writeRegister(0x07, static_cast<uint8_t>(gdac & 0x03U), errorOut))
                return false;
            break;
        }
        if (mean < kHvTargetMean)
            gdac = static_cast<uint16_t>(gdac - step);
        else
            gdac = static_cast<uint16_t>(gdac + step);
    }

    return writeRegister(0x00, 0x00, errorOut);
}

bool NTIDElan7001Sensor::runHardwareInit(std::string *errorOut) {
    background_.clear();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusSummary_ = "elan7001:initializing";
    }
    std::string gpioErr;
    // ELAN reset is active-low: drive low to assert, then release high and settle.
    if (spi_.reset(false, 10, 20, &gpioErr)) {
        if (options_.verbose)
            logMsg("GPIO hardware reset complete");
    } else if (options_.verbose) {
        logMsg("GPIO hardware reset skipped: %s", gpioErr.c_str());
    }

    uint8_t initialStatus = 0;
    if (!readStatus(initialStatus, errorOut))
        return false;
    if (options_.verbose)
        logMsg("initial status=0x%02x", initialStatus);

    const uint8_t resetCmd[1] {kCmdSoftwareReset};
    if (!spiWrite(resetCmd, 1, errorOut))
        return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(kResetDelayMs));

    uint8_t rawHeight = 0;
    uint8_t rawWidth = 0;
    uint8_t reg17 = 0;
    uint8_t rawVersion = 0;
    if (!singleReadByte(kCmdReadHeight, rawHeight, errorOut) ||
        !singleReadByte(kCmdReadWidth, rawWidth, errorOut) || !readRegister(0x17, reg17, errorOut) ||
        !singleReadByte(kCmdReadVersion, rawVersion, errorOut))
        return false;

    const uint8_t height = static_cast<uint8_t>(rawHeight + 1U);
    const uint8_t width = static_cast<uint8_t>(rawWidth + 1U);
    (void)reg17;
    if (width != kSensorWidth || height != kSensorHeight) {
        char buf[128];
        snprintf(buf, sizeof(buf), "unsupported ELAN sensor geometry %ux%u", width, height);
        return failWith(errorOut, buf);
    }
    const uint8_t icVersion = static_cast<uint8_t>((rawVersion & 0x70U) >> 4);
    if (icVersion != 2U) {
        char buf[128];
        snprintf(buf, sizeof(buf), "unsupported ELAN sensor version %u (eFSA80SC requires 2)", icVersion);
        return failWith(errorOut, buf);
    }

    sensorWidth_ = width;
    sensorHeight_ = height;
    sensorIcVersion_ = icVersion;
    lastImage_.assign(kSensorPixels, 0);
    hvBuffer_.assign(kHvReadLength, 0);

    if (!spiWrite(resetCmd, 1, errorOut))
        return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(kResetDelayMs));

    if (!calibrateHv(errorOut))
        return false;
    if (!captureHvImage(lastImage_, errorOut))
        return false;
    background_ = lastImage_;
    if (options_.verbose)
        logMsg("sensor ready: eFSA80SC %ux%u version=%u bg_mean=%d",
               width,
               height,
               icVersion,
               meanImage(background_));
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusSummary_ = "elan7001:ready sensor=eFSA80SC 80x80";
    }
    return true;
}

void NTIDElan7001Sensor::smoothImage(std::vector<uint8_t> &gray, int width, int height) {
    if (width <= 0 || height <= 0 ||
        gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height))
        return;
    std::vector<uint8_t> tmp(gray.size(), 0);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            uint32_t acc = 0;
            uint32_t weightSum = 0;
            for (int k = -3; k <= 3; k++) {
                const int xx = x + k;
                if (xx < 0 || xx >= width)
                    continue;
                const uint32_t weight = kGaussianKernel[k + 3];
                acc += weight * gray[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(xx)];
                weightSum += weight;
            }
            tmp[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] =
                static_cast<uint8_t>(acc / weightSum);
        }
    }
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            uint32_t acc = 0;
            uint32_t weightSum = 0;
            for (int k = -3; k <= 3; k++) {
                const int yy = y + k;
                if (yy < 0 || yy >= height)
                    continue;
                const uint32_t weight = kGaussianKernel[k + 3];
                acc += weight * tmp[static_cast<size_t>(yy) * static_cast<size_t>(width) + static_cast<size_t>(x)];
                weightSum += weight;
            }
            gray[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] =
                static_cast<uint8_t>(acc / weightSum);
        }
    }
}

void NTIDElan7001Sensor::renderPressImage(const std::vector<uint16_t> &raw, std::vector<uint8_t> &grayOut) const {
    std::vector<uint16_t> corrected(raw);
    for (size_t i = 0; i < corrected.size() && i < background_.size(); i++) {
        if (corrected[i] < background_[i])
            corrected[i] = 0;
        else
            corrected[i] = static_cast<uint16_t>(corrected[i] - background_[i]);
    }

    const int inWidth = static_cast<int>(sensorWidth_);
    const int inHeight = static_cast<int>(sensorHeight_);
    const int outWidth = inHeight;
    const int outHeight = inWidth;
    const size_t frameSize = static_cast<size_t>(outWidth) * static_cast<size_t>(outHeight);

    auto lookup = [&](int y, int x) -> uint16_t {
        const int x1 = inHeight - y - 1;
        const int y1 = x;
        return corrected[static_cast<size_t>(y1) * static_cast<size_t>(inWidth) + static_cast<size_t>(x1)];
    };

    std::vector<uint16_t> sorted(frameSize);
    size_t offset = 0;
    for (int y = 0; y < outHeight; y++) {
        for (int x = 0; x < outWidth; x++)
            sorted[offset++] = lookup(y, x);
    }
    std::sort(sorted.begin(), sorted.end());

    uint32_t lvl0 = sorted[0];
    uint32_t lvl1 = sorted[frameSize * 3U / 10U];
    uint32_t lvl2 = sorted[frameSize * 65U / 100U];
    uint32_t lvl3 = sorted[frameSize - 1U];
    lvl1 = std::max(lvl1, lvl0 + 1U);
    lvl2 = std::max(lvl2, lvl1 + 1U);
    lvl3 = std::max(lvl3, lvl2 + 1U);

    grayOut.assign(frameSize, 0);
    offset = 0;
    for (int y = 0; y < outHeight; y++) {
        for (int x = 0; x < outWidth; x++) {
            uint32_t px = lookup(y, x);
            if (px < lvl0)
                px = 0;
            else if (px > lvl3)
                px = 255;
            else if (px < lvl1)
                px = ((px - lvl0) * 99U) / (lvl1 - lvl0);
            else if (px < lvl2)
                px = 99U + ((px - lvl1) * 56U) / (lvl2 - lvl1);
            else
                px = 155U + ((px - lvl2) * 100U) / (lvl3 - lvl2);
            if (px > 255U)
                px = 255U;
            grayOut[offset++] = static_cast<uint8_t>(px);
        }
    }
    smoothImage(grayOut, outWidth, outHeight);
}

NTIDElan7001Sensor::GuessResult NTIDElan7001Sensor::guessImage(const std::vector<uint16_t> &raw) const {
    if (raw.size() != kSensorPixels || background_.size() != kSensorPixels)
        return GuessResult::Unknown;

    std::vector<uint16_t> corrected(raw);
    int invalidCount = 0;
    for (size_t i = 0; i < corrected.size(); i++) {
        if (corrected[i] < background_[i]) {
            invalidCount++;
            corrected[i] = 0;
        } else {
            corrected[i] = static_cast<uint16_t>(corrected[i] - background_[i]);
        }
    }
    const int invalidPercent = (100 * invalidCount) / static_cast<int>(kSensorPixels);

    double mean = 0.0;
    for (uint16_t pixel : corrected)
        mean += static_cast<double>(pixel);
    mean /= static_cast<double>(kSensorPixels);

    double variance = 0.0;
    for (uint16_t pixel : corrected) {
        const double k = static_cast<double>(pixel) - mean;
        variance += k * k;
    }
    variance /= static_cast<double>(kSensorPixels);

    int isFingerprint = 0;
    int isEmpty = 0;
    if (invalidPercent < kRealInvalidPercentMax)
        isFingerprint++;
    if (invalidPercent > kEmptyInvalidPercentMin)
        isEmpty++;
    if (variance > kRealStddevSqMin)
        isFingerprint++;
    if (variance < kEmptyStddevSqMax)
        isEmpty++;

    if (isFingerprint > isEmpty)
        return GuessResult::Fingerprint;
    if (isEmpty > isFingerprint)
        return GuessResult::Empty;
    return GuessResult::Unknown;
}

bool NTIDElan7001Sensor::sleepInterruptible(uint32_t milliseconds) {
    std::unique_lock<std::mutex> lock(stateMutex_);
    const bool interrupted = stateCv_.wait_for(
        lock, std::chrono::milliseconds(milliseconds), [this]() {
            return stopWorker_.load() || sleeping_.load() || cancelCurrentWait_.load() ||
                   requestedMode_.load() == CaptureMode::Idle;
        });
    return !interrupted;
}

bool NTIDElan7001Sensor::armOperation(CaptureMode mode, uint64_t opId, std::string *errorOut) {
    if (!open_.load())
        return failWith(errorOut, "ELAN7001 sensor is not open");
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        activeOpId_.store(opId);
        if (mode != CaptureMode::Match)
            activeGallery_.clear();
        requestedMode_.store(mode);
        cancelCurrentWait_.store(false);
    }
    stateCv_.notify_all();
    return true;
}

bool NTIDElan7001Sensor::startEnroll(uint64_t opId,
                                     uint32_t uid,
                                     const uint8_t identityUUID[16],
                                     std::string *errorOut) {
    (void)uid;
    (void)identityUUID;
    return armOperation(CaptureMode::Enroll, opId, errorOut);
}

bool NTIDElan7001Sensor::continueEnroll(uint64_t opId, std::string *errorOut) {
    if (!open_.load())
        return failWith(errorOut, "ELAN7001 sensor is not open");
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (activeOpId_.load() != opId)
            return false;
        requestedMode_.store(CaptureMode::Enroll);
        cancelCurrentWait_.store(false);
    }
    stateCv_.notify_all();
    return true;
}

bool NTIDElan7001Sensor::startMatch(uint64_t opId,
                                    const std::vector<NTIDIdentityBlob> &gallery,
                                    bool extendEnroll,
                                    bool allowAdaptiveUpdate,
                                    std::string *errorOut) {
    if (!open_.load())
        return failWith(errorOut, "ELAN7001 sensor is not open");

    std::vector<GallerySlot> decoded;
    decoded.reserve(gallery.size());
    for (const NTIDIdentityBlob &item : gallery) {
        if (item.data.empty())
            continue;
        GallerySlot slot {};
        if (!matcher_.deserializeTemplate(item.data.data(), item.data.size(), slot.tmpl)) {
            if (options_.verbose)
                logMsg("skipping unreadable template for uid=%u", item.uid);
            continue;
        }
        slot.uid = item.uid;
        memcpy(slot.uuid, item.uuid, 16);
        decoded.push_back(std::move(slot));
    }

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        activeOpId_.store(opId);
        activeGallery_ = std::move(decoded);
        allowAdaptiveUpdate_ = allowAdaptiveUpdate || extendEnroll;
        requestedMode_.store(CaptureMode::Match);
        cancelCurrentWait_.store(false);
    }
    stateCv_.notify_all();
    return true;
}

bool NTIDElan7001Sensor::startPresenceDetect(uint64_t opId, std::string *errorOut) {
    return armOperation(CaptureMode::PresenceDetect, opId, errorOut);
}

void NTIDElan7001Sensor::cancelOperation(uint64_t opId) {
    if (!open_.load())
        return;
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (opId == 0 || activeOpId_.load() == opId) {
            activeOpId_.store(0);
            activeGallery_.clear();
            requestedMode_.store(CaptureMode::Idle);
            cancelCurrentWait_.store(true);
            cancelled = true;
        }
    }
    if (cancelled)
        stateCv_.notify_all();
}

void NTIDElan7001Sensor::prepareForSleep() {
    if (!open_.load())
        return;
    logMsg("system will sleep: disarming sensor");
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sleeping_.store(true);
        cancelCurrentWait_.store(true);
    }
    stateCv_.notify_all();
}

void NTIDElan7001Sensor::handleWake() {
    if (!open_.load())
        return;
    logMsg("system powered on: scheduling sensor reinitialization");
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sleeping_.store(false);
        pendingWakeReinit_ = true;
        cancelCurrentWait_.store(false);
    }
    stateCv_.notify_all();
}

bool NTIDElan7001Sensor::open(const NTIDSensorInitOptions &options,
                              const NTIDSensorCallbacks &callbacks,
                              std::string *errorOut) {
    close();
    options_ = options;
    callbacks_ = callbacks;

    bool nccFallback = true;
    const std::string nccOption = options_.driverOption("ncc-fallback");
    if (nccOption == "0" || nccOption == "false" || nccOption == "no")
        nccFallback = false;
    matcher_ = NTIDSigfmMatcher(nccFallback);

    std::string err;
    if (!spi_.open(&err))
        return failWith(errorOut, err);
    NtidSpiInfo info {};
    if (!spi_.getInfo(info, &err)) {
        spi_.close();
        return failWith(errorOut, err + " (verify the installed kext and daemon are from the same build)");
    }
    if (info.abiVersion != NTID_SPI_ABI_VERSION) {
        char buf[128];
        snprintf(buf,
                 sizeof(buf),
                 "NativeTouchIDSPI ABI mismatch (kext=%u daemon=%u)",
                 info.abiVersion,
                 NTID_SPI_ABI_VERSION);
        spi_.close();
        return failWith(errorOut, buf);
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusSummary_ = "elan7001:initializing";
    }
    if (!runHardwareInit(&err)) {
        spi_.close();
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            statusSummary_ = "elan7001:open-failed";
        }
        return failWith(errorOut, err);
    }

    stopWorker_.store(false);
    sleeping_.store(false);
    requestedMode_.store(CaptureMode::Idle);
    cancelCurrentWait_.store(false);
    activeOpId_.store(0);
    pendingWakeReinit_ = false;
    workerEnrollOpId_ = 0;
    workerMatchOpId_ = 0;
    pendingEnrollTemplate_.clear();
    activeGallery_.clear();
    workerGallery_.clear();
    open_.store(true);
    worker_ = std::thread(&NTIDElan7001Sensor::workerLoop, this);
    return true;
}

void NTIDElan7001Sensor::close() {
    if (!open_.exchange(false))
        return;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        stopWorker_.store(true);
        activeOpId_.store(0);
        requestedMode_.store(CaptureMode::Idle);
        cancelCurrentWait_.store(true);
        pendingWakeReinit_ = false;
    }
    stateCv_.notify_all();
    if (worker_.joinable())
        worker_.join();
    spi_.close();
    pendingEnrollTemplate_.clear();
    workerGallery_.clear();
    activeGallery_.clear();
    workerEnrollOpId_ = 0;
    workerMatchOpId_ = 0;
    background_.clear();
    lastImage_.clear();
    hvBuffer_.clear();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        statusSummary_ = "elan7001:closed";
    }
}

void NTIDElan7001Sensor::processCapturedFrame(CaptureMode mode, uint64_t opId, const std::vector<uint8_t> &gray) {
    if (opId == 0 || activeOpId_.load() != opId)
        return;
    if (gray.size() != kSensorPixels)
        return;

    if (mode == CaptureMode::Enroll) {
        if (workerEnrollOpId_ != opId) {
            pendingEnrollTemplate_.clear();
            workerEnrollOpId_ = opId;
        }
        NTIDSigfmQuality quality {};
        if (!matcher_.addSample(
                pendingEnrollTemplate_, gray, kSensorWidth, kSensorHeight, &quality)) {
            if (options_.verbose)
                logMsg("enroll sample rejected: %s keypoints=%u edge=%.1f",
                       quality.rejectReason.empty() ? "retry" : quality.rejectReason.c_str(),
                       quality.keypoints,
                       quality.edgeQuality);
            if (activeOpId_.load() == opId && callbacks_.onCaptureFeedback) {
                const NTIDCaptureFeedback fb = quality.edgeQuality < 4.0f ? NTIDCaptureFeedback::InsufficientArea
                                                                        : NTIDCaptureFeedback::PoorQuality;
                callbacks_.onCaptureFeedback(opId, fb);
            }
            return;
        }
        if (activeOpId_.load() != opId)
            return;

        const uint32_t target = staticDescriptor().enrollSamples ? staticDescriptor().enrollSamples : kEnrollSamples;
        const uint32_t count = static_cast<uint32_t>(pendingEnrollTemplate_.samples.size());
        if (callbacks_.onEnrollProgress)
            callbacks_.onEnrollProgress(opId, count, target);

        if (count >= target) {
            std::vector<uint8_t> serialized;
            const bool ok = matcher_.serializeTemplate(pendingEnrollTemplate_, serialized) && !serialized.empty();
            pendingEnrollTemplate_.clear();
            workerEnrollOpId_ = 0;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (activeOpId_.load() == opId)
                    requestedMode_.store(CaptureMode::Idle);
            }
            stateCv_.notify_all();
            if (ok) {
                if (callbacks_.onEnrollCompleted)
                    callbacks_.onEnrollCompleted(opId, serialized);
            } else if (callbacks_.onEnrollFailed) {
                callbacks_.onEnrollFailed(opId, "failed to serialize ELAN template");
            }
        }
        return;
    }

    if (mode == CaptureMode::Match) {
        if (workerMatchOpId_ != opId) {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (activeOpId_.load() != opId)
                return;
            workerGallery_ = activeGallery_;
            workerAllowAdaptiveUpdate_ = allowAdaptiveUpdate_;
            workerMatchOpId_ = opId;
        }

        NTIDSigfmProbe probe;
        NTIDSigfmQuality quality {};
        if (!matcher_.prepareProbe(gray, kSensorWidth, kSensorHeight, probe, &quality)) {
            if (options_.verbose)
                logMsg("match frame rejected: %s keypoints=%u edge=%.1f",
                       quality.rejectReason.empty() ? "retry" : quality.rejectReason.c_str(),
                       quality.keypoints,
                       quality.edgeQuality);
            if (activeOpId_.load() == opId && callbacks_.onCaptureFeedback) {
                const NTIDCaptureFeedback fb = quality.edgeQuality < 4.0f ? NTIDCaptureFeedback::InsufficientArea
                                                                        : NTIDCaptureFeedback::PoorQuality;
                callbacks_.onCaptureFeedback(opId, fb);
            }
            return;
        }
        if (activeOpId_.load() != opId)
            return;

        bool matched = false;
        int matchedIndex = -1;
        NTIDSigfmMatchResult best {};
        float bestRank = -1.0f;
        for (size_t i = 0; i < workerGallery_.size(); i++) {
            NTIDSigfmMatchResult result =
                matcher_.matchProbe(probe, kSensorWidth, kSensorHeight, workerGallery_[i].tmpl);
            if (!result.matched)
                continue;
            const float rank = result.fallbackUsed ? (1000.0f + result.nccScore) : (2000.0f + result.sigfmScore);
            if (!matched || rank > bestRank) {
                matched = true;
                matchedIndex = static_cast<int>(i);
                best = result;
                bestRank = rank;
            }
        }

        if (options_.verbose) {
            logMsg("match verify matched=%d fallback=%d sigfm=%d ncc=%.3f keypoints=%u gallery=%zu",
                   matched ? 1 : 0,
                   best.fallbackUsed ? 1 : 0,
                   best.sigfmScore,
                   static_cast<double>(best.nccScore),
                   probe.keypoints,
                   workerGallery_.size());
        }

        if (matched && matchedIndex >= 0 && static_cast<size_t>(matchedIndex) < workerGallery_.size()) {
            GallerySlot &hit = workerGallery_[static_cast<size_t>(matchedIndex)];
            std::vector<uint8_t> updatedBlob;
            if (workerAllowAdaptiveUpdate_ && hit.tmpl.samples.size() < NTIDSigfmMatcher::kMaxSamples) {
                NTIDSigfmQuality addQuality {};
                if (matcher_.addSample(hit.tmpl, gray, kSensorWidth, kSensorHeight, &addQuality)) {
                    if (!matcher_.serializeTemplate(hit.tmpl, updatedBlob))
                        updatedBlob.clear();
                }
            }
            if (callbacks_.onMatchResult)
                callbacks_.onMatchResult(opId,
                                         hit.uid,
                                         hit.uuid,
                                         updatedBlob.empty() ? nullptr : &updatedBlob);
        } else if (callbacks_.onNoMatch) {
            callbacks_.onNoMatch(opId);
        }
    }
}

bool NTIDElan7001Sensor::runArmedCycle() {
    if (stopWorker_.load() || sleeping_.load() || cancelCurrentWait_.load() ||
        requestedMode_.load() == CaptureMode::Idle)
        return true;

    auto stillArmed = [this]() {
        return !stopWorker_.load() && !sleeping_.load() && !cancelCurrentWait_.load() &&
               requestedMode_.load() != CaptureMode::Idle;
    };

    std::string err;
    int downDebounce = 0;
    while (stillArmed()) {
        if (!captureHvImage(lastImage_, &err)) {
            if (!stopWorker_.load() && !sleeping_.load() && !cancelCurrentWait_.load())
                logMsg("capture failed while waiting for finger: %s", err.c_str());
            return false;
        }
        const GuessResult guess = guessImage(lastImage_);
        if (guess == GuessResult::Fingerprint) {
            downDebounce++;
            if (downDebounce >= kFingerDebounceFrames)
                break;
        } else if (guess == GuessResult::Empty) {
            downDebounce = 0;
        }
    }
    if (!stillArmed())
        return true;

    const CaptureMode mode = requestedMode_.load();
    const uint64_t opId = activeOpId_.load();
    if (mode == CaptureMode::Idle || opId == 0)
        return true;

    bool completed = true;
    if (callbacks_.onFingerDown)
        callbacks_.onFingerDown();

    if (mode != CaptureMode::PresenceDetect) {
        if (!sleepInterruptible(kSettleDelayMs)) {
            completed = false;
        }
        std::vector<uint8_t> bestGray;
        float bestQuality = -1.0f;
        bool haveBest = false;
        for (uint32_t attempt = 1; completed && stillArmed() && attempt <= kPressMaxAttempts; attempt++) {
            if (!captureHvImage(lastImage_, &err)) {
                logMsg("press capture failed: %s", err.c_str());
                completed = false;
                break;
            }
            std::vector<uint8_t> gray;
            renderPressImage(lastImage_, gray);
            const float quality = NTIDSigfmMatcher::computeEdgeQuality(gray, kSensorWidth, kSensorHeight);
            if (options_.verbose)
                logMsg("press attempt %u/%u quality %.1f", attempt, kPressMaxAttempts, static_cast<double>(quality));
            if (!haveBest || quality > bestQuality) {
                bestGray = std::move(gray);
                bestQuality = quality;
                haveBest = true;
            }
            if (quality >= NTIDSigfmMatcher::kMinEdgeQuality || attempt == kPressMaxAttempts)
                break;
            if (!sleepInterruptible(kSettleDelayMs)) {
                completed = false;
                break;
            }
        }
        if (completed && haveBest && activeOpId_.load() == opId && requestedMode_.load() == mode) {
            if (options_.verbose)
                logMsg("press submit quality %.1f", static_cast<double>(bestQuality));
            processCapturedFrame(mode, opId, bestGray);
        }
    }

    if (!stopWorker_.load() && !sleeping_.load() && !cancelCurrentWait_.load() && stillArmed()) {
        int upDebounce = 0;
        while (stillArmed()) {
            if (!captureHvImage(lastImage_, &err)) {
                if (!stopWorker_.load() && !sleeping_.load() && !cancelCurrentWait_.load())
                    logMsg("capture failed while waiting for finger lift: %s", err.c_str());
                break;
            }
            const GuessResult guess = guessImage(lastImage_);
            if (guess == GuessResult::Empty) {
                upDebounce++;
                if (upDebounce >= kFingerDebounceFrames)
                    break;
            } else if (guess == GuessResult::Fingerprint) {
                upDebounce = 0;
            }
        }
    }
    if (callbacks_.onFingerUp)
        callbacks_.onFingerUp();
    if (completed && stillArmed())
        (void)sleepInterruptible(kFingerUpDebounceMs);
    return completed;
}

void NTIDElan7001Sensor::workerLoop() {
    while (!stopWorker_.load()) {
        CaptureMode mode = CaptureMode::Idle;
        bool doWake = false;
        {
            std::unique_lock<std::mutex> lock(stateMutex_);
            stateCv_.wait(lock, [this]() {
                return stopWorker_.load() || sleeping_.load() || pendingWakeReinit_ ||
                       requestedMode_.load() != CaptureMode::Idle;
            });
            if (stopWorker_.load())
                break;
            if (sleeping_.load()) {
                stateCv_.wait(lock, [this]() { return stopWorker_.load() || !sleeping_.load(); });
                continue;
            }
            if (pendingWakeReinit_) {
                pendingWakeReinit_ = false;
                doWake = true;
            }
            mode = requestedMode_.load();
        }

        if (doWake) {
            std::string err;
            if (!runHardwareInit(&err)) {
                if (!stopWorker_.load() && !sleeping_.load())
                    logMsg("wake reinitialization failed: %s", err.c_str());
                std::unique_lock<std::mutex> lock(stateMutex_);
                if (!stopWorker_.load() && !sleeping_.load())
                    pendingWakeReinit_ = true;
                stateCv_.wait_for(lock, std::chrono::milliseconds(200), [this]() {
                    return stopWorker_.load() || sleeping_.load();
                });
            }
            continue;
        }
        if (mode == CaptureMode::Idle)
            continue;
        if (!runArmedCycle()) {
            if (!stopWorker_.load() && !sleeping_.load() && !cancelCurrentWait_.load() &&
                requestedMode_.load() != CaptureMode::Idle)
                (void)sleepInterruptible(100);
        }
    }
}
