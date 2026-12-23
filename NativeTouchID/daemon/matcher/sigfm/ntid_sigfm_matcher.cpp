//
// ntid_sigfm_matcher.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#include "ntid_sigfm_matcher.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {

constexpr uint32_t kTemplateMagic = 0x46475345U; // "ESGF"
constexpr uint32_t kTemplateVersion = 1U;
constexpr int kNccShiftLimit = 8;
constexpr int kNccShiftStep = 2;

bool failWith(std::string *errorOut, const std::string &message) {
    if (errorOut)
        *errorOut = message;
    return false;
}

void appendU32(std::vector<uint8_t> &out, uint32_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
}

bool readU32(const uint8_t *data, size_t length, size_t &offset, uint32_t &valueOut) {
    if (offset + 4U > length)
        return false;
    valueOut = static_cast<uint32_t>(data[offset]) |
               (static_cast<uint32_t>(data[offset + 1U]) << 8) |
               (static_cast<uint32_t>(data[offset + 2U]) << 16) |
               (static_cast<uint32_t>(data[offset + 3U]) << 24);
    offset += 4U;
    return true;
}

bool extractSigfmInfo(const std::vector<uint8_t> &gray, int width, int height, SigfmImgInfo **infoOut) {
    if (infoOut)
        *infoOut = nullptr;
    if (width <= 0 || height <= 0 || gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height))
        return false;
    SigfmImgInfo *info = sigfm_extract(gray.data(), width, height);
    if (!info)
        return false;
    if (infoOut)
        *infoOut = info;
    else
        sigfm_free_info(info);
    return true;
}

struct InfoDeleter {
    void operator()(SigfmImgInfo *info) const {
        if (info)
            sigfm_free_info(info);
    }
};

using InfoPtr = std::unique_ptr<SigfmImgInfo, InfoDeleter>;

void drawSpot(std::vector<uint8_t> &image, int width, int height, int cx, int cy, float radius, int delta) {
    const int minX = std::max(0, cx - static_cast<int>(radius * 2.5f));
    const int maxX = std::min(width - 1, cx + static_cast<int>(radius * 2.5f));
    const int minY = std::max(0, cy - static_cast<int>(radius * 2.5f));
    const int maxY = std::min(height - 1, cy + static_cast<int>(radius * 2.5f));
    for (int y = minY; y <= maxY; y++) {
        for (int x = minX; x <= maxX; x++) {
            const float dx = static_cast<float>(x - cx);
            const float dy = static_cast<float>(y - cy);
            const float d2 = dx * dx + dy * dy;
            const float g = std::exp(-d2 / (2.0f * radius * radius));
            int value = static_cast<int>(image[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)]) +
                        static_cast<int>(static_cast<float>(delta) * g);
            image[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] =
                static_cast<uint8_t>(std::max(0, std::min(255, value)));
        }
    }
}

std::vector<uint8_t> makeSyntheticPrint(int variant) {
    constexpr int width = 80;
    constexpr int height = 80;
    std::vector<uint8_t> image(static_cast<size_t>(width * height), 128);
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const float ridge =
                std::sin(0.52f * static_cast<float>(x) + 0.19f * static_cast<float>(y) +
                         0.7f * std::sin(0.11f * static_cast<float>(y)));
            const int base = 128 + static_cast<int>(34.0f * ridge);
            image[static_cast<size_t>(y) * width + x] = static_cast<uint8_t>(base);
        }
    }

    struct Spot {
        int x;
        int y;
        float r;
        int delta;
    };
    static const Spot kSpots[] {
        {14, 16, 3.0f, 70},  {25, 12, 4.0f, -80}, {39, 18, 3.2f, 75},  {52, 13, 3.8f, -85},
        {65, 22, 3.0f, 80},  {18, 32, 4.0f, -75}, {31, 29, 2.8f, 85},  {45, 36, 4.2f, -80},
        {59, 31, 3.0f, 75},  {70, 41, 3.4f, -80}, {12, 48, 3.0f, 80},  {26, 50, 4.0f, -70},
        {40, 54, 3.2f, 85},  {55, 49, 3.6f, -85}, {68, 60, 3.0f, 80},  {20, 66, 3.8f, -75},
        {34, 69, 3.0f, 75},  {50, 68, 4.0f, -80}, {64, 70, 3.2f, 75},
    };
    const int rotate = variant * 17;
    for (const Spot &spot : kSpots) {
        int x = spot.x;
        int y = spot.y;
        if (variant == 1) {
            x += 1;
            y += 1;
        } else if (variant >= 2) {
            x = 12 + ((x * 7 + rotate) % 58);
            y = 10 + ((y * 11 + rotate * 3) % 60);
        }
        drawSpot(image, width, height, x, y, spot.r, spot.delta);
    }
    if (variant == 1) {
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                const int noise = ((x * 31 + y * 17 + x * y * 3) % 7) - 3;
                const size_t idx = static_cast<size_t>(y) * width + x;
                image[idx] = static_cast<uint8_t>(std::max(0, std::min(255, static_cast<int>(image[idx]) + noise)));
            }
        }
    }
    return image;
}

} // namespace

NTIDSigfmSample::NTIDSigfmSample(const NTIDSigfmSample &other)
    : info(other.info ? sigfm_copy_info(other.info) : nullptr),
      gray(other.gray),
      keypoints(other.keypoints) {}

NTIDSigfmSample &NTIDSigfmSample::operator=(const NTIDSigfmSample &other) {
    if (this != &other) {
        reset();
        info = other.info ? sigfm_copy_info(other.info) : nullptr;
        gray = other.gray;
        keypoints = other.keypoints;
    }
    return *this;
}

NTIDSigfmSample::~NTIDSigfmSample() { reset(); }

NTIDSigfmSample::NTIDSigfmSample(NTIDSigfmSample &&other) noexcept
    : info(other.info),
      gray(std::move(other.gray)),
      keypoints(other.keypoints) {
    other.info = nullptr;
    other.keypoints = 0;
}

NTIDSigfmSample &NTIDSigfmSample::operator=(NTIDSigfmSample &&other) noexcept {
    if (this != &other) {
        reset();
        info = other.info;
        other.info = nullptr;
        gray = std::move(other.gray);
        keypoints = other.keypoints;
        other.keypoints = 0;
    }
    return *this;
}

void NTIDSigfmSample::reset() {
    if (info) {
        sigfm_free_info(info);
        info = nullptr;
    }
    gray.clear();
    keypoints = 0;
}

NTIDSigfmProbe::~NTIDSigfmProbe() { reset(); }

NTIDSigfmProbe::NTIDSigfmProbe(NTIDSigfmProbe &&other) noexcept
    : info(other.info),
      gray(std::move(other.gray)),
      keypoints(other.keypoints) {
    other.info = nullptr;
    other.keypoints = 0;
}

NTIDSigfmProbe &NTIDSigfmProbe::operator=(NTIDSigfmProbe &&other) noexcept {
    if (this != &other) {
        reset();
        info = other.info;
        other.info = nullptr;
        gray = std::move(other.gray);
        keypoints = other.keypoints;
        other.keypoints = 0;
    }
    return *this;
}

void NTIDSigfmProbe::reset() {
    if (info) {
        sigfm_free_info(info);
        info = nullptr;
    }
    gray.clear();
    keypoints = 0;
}

void NTIDSigfmTemplate::clear() {
    width = 0;
    height = 0;
    samples.clear();
}

NTIDSigfmMatcher::NTIDSigfmMatcher(bool nccFallback) : nccFallback_(nccFallback) {}

float NTIDSigfmMatcher::computeEdgeQuality(const std::vector<uint8_t> &gray, int width, int height) {
    if (width < 3 || height < 3 || gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height))
        return 0.0f;
    uint64_t textured = 0;
    uint64_t total = 0;
    for (int y = 1; y + 1 < height; y++) {
        for (int x = 1; x + 1 < width; x++) {
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
            const int center = gray[idx];
            const int dx = std::abs(static_cast<int>(gray[idx + 1U]) - center);
            const int dy = std::abs(static_cast<int>(gray[idx + static_cast<size_t>(width)]) - center);
            total++;
            if (dx > kEdgeThreshold || dy > kEdgeThreshold)
                textured++;
        }
    }
    if (total == 0)
        return 0.0f;
    return static_cast<float>((100.0 * static_cast<double>(textured)) / static_cast<double>(total));
}

bool NTIDSigfmMatcher::addSample(NTIDSigfmTemplate &tmpl,
                                 const std::vector<uint8_t> &gray,
                                 int width,
                                 int height,
                                 NTIDSigfmQuality *qualityOut) const {
    NTIDSigfmQuality quality {};
    quality.edgeQuality = computeEdgeQuality(gray, width, height);
    if (width <= 0 || height <= 0 || gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        quality.rejectReason = "invalid image geometry";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }
    if (tmpl.width != 0 && (tmpl.width != static_cast<uint32_t>(width) || tmpl.height != static_cast<uint32_t>(height))) {
        quality.rejectReason = "template geometry mismatch";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }
    if (tmpl.samples.size() >= kMaxSamples) {
        quality.rejectReason = "template sample limit reached";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }

    InfoPtr info;
    SigfmImgInfo *rawInfo = nullptr;
    if (!extractSigfmInfo(gray, width, height, &rawInfo) || !rawInfo) {
        quality.rejectReason = "feature extraction failed";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }
    info.reset(rawInfo);
    const int keypoints = sigfm_keypoints_count(info.get());
    quality.keypoints = keypoints > 0 ? static_cast<uint32_t>(keypoints) : 0U;
    if (keypoints < static_cast<int>(kMinKeypoints)) {
        quality.rejectReason = "too few keypoints";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }

    if (tmpl.width == 0) {
        tmpl.width = static_cast<uint32_t>(width);
        tmpl.height = static_cast<uint32_t>(height);
    }
    NTIDSigfmSample sample;
    sample.info = info.release();
    sample.gray = gray;
    sample.keypoints = quality.keypoints;
    tmpl.samples.push_back(std::move(sample));
    quality.acceptable = true;
    if (qualityOut)
        *qualityOut = quality;
    return true;
}

bool NTIDSigfmMatcher::computeAlignedNcc(const std::vector<uint8_t> &reference,
                                         const std::vector<uint8_t> &probe,
                                         int width,
                                         int height,
                                         float &scoreOut) {
    scoreOut = 0.0f;
    if (width <= 2 * kNccShiftLimit || height <= 2 * kNccShiftLimit ||
        reference.size() != static_cast<size_t>(width) * static_cast<size_t>(height) ||
        probe.size() != static_cast<size_t>(width) * static_cast<size_t>(height))
        return false;

    const int x0 = kNccShiftLimit;
    const int y0 = kNccShiftLimit;
    const int cropW = width - 2 * kNccShiftLimit;
    const int cropH = height - 2 * kNccShiftLimit;
    const double count = static_cast<double>(cropW) * static_cast<double>(cropH);
    double best = -1.0;

    for (int dy = -kNccShiftLimit; dy <= kNccShiftLimit; dy += kNccShiftStep) {
        for (int dx = -kNccShiftLimit; dx <= kNccShiftLimit; dx += kNccShiftStep) {
            double sumA = 0.0;
            double sumB = 0.0;
            double sumA2 = 0.0;
            double sumB2 = 0.0;
            double sumAB = 0.0;
            for (int y = 0; y < cropH; y++) {
                const uint8_t *rowA =
                    reference.data() + static_cast<size_t>(y + y0) * static_cast<size_t>(width) + static_cast<size_t>(x0);
                const uint8_t *rowB = probe.data() +
                                      static_cast<size_t>(y + y0 + dy) * static_cast<size_t>(width) +
                                      static_cast<size_t>(x0 + dx);
                for (int x = 0; x < cropW; x++) {
                    const double a = static_cast<double>(rowA[x]);
                    const double b = static_cast<double>(rowB[x]);
                    sumA += a;
                    sumB += b;
                    sumA2 += a * a;
                    sumB2 += b * b;
                    sumAB += a * b;
                }
            }
            const double varA = count * sumA2 - sumA * sumA;
            const double varB = count * sumB2 - sumB * sumB;
            const double denom = std::sqrt(varA * varB);
            if (denom <= 1e-6)
                continue;
            const double ncc = (count * sumAB - sumA * sumB) / denom;
            if (ncc > best)
                best = ncc;
        }
    }
    if (best <= -1.0)
        return false;
    scoreOut = static_cast<float>(std::max(-1.0, std::min(1.0, best)));
    return true;
}

bool NTIDSigfmMatcher::findNccBestShift(const std::vector<uint8_t> &reference,
                                        const std::vector<uint8_t> &probe,
                                        int width,
                                        int height,
                                        float &scoreOut) {
    return computeAlignedNcc(reference, probe, width, height, scoreOut);
}

bool NTIDSigfmMatcher::prepareProbe(const std::vector<uint8_t> &gray,
                                    int width,
                                    int height,
                                    NTIDSigfmProbe &probeOut,
                                    NTIDSigfmQuality *qualityOut) const {
    probeOut.reset();
    NTIDSigfmQuality quality {};
    quality.edgeQuality = computeEdgeQuality(gray, width, height);
    if (width <= 0 || height <= 0 || gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) {
        quality.rejectReason = "invalid image geometry";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }
    SigfmImgInfo *rawInfo = nullptr;
    if (!extractSigfmInfo(gray, width, height, &rawInfo) || !rawInfo) {
        quality.rejectReason = "feature extraction failed";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }
    probeOut.info = rawInfo;
    probeOut.gray = gray;
    const int keypoints = sigfm_keypoints_count(rawInfo);
    probeOut.keypoints = keypoints > 0 ? static_cast<uint32_t>(keypoints) : 0U;
    quality.keypoints = probeOut.keypoints;
    if (keypoints < static_cast<int>(kMinKeypoints)) {
        quality.rejectReason = "too few keypoints";
        if (qualityOut)
            *qualityOut = quality;
        return false;
    }
    quality.acceptable = true;
    if (qualityOut)
        *qualityOut = quality;
    return true;
}

NTIDSigfmMatchResult NTIDSigfmMatcher::matchProbe(const NTIDSigfmProbe &probe,
                                                  int width,
                                                  int height,
                                                  const NTIDSigfmTemplate &tmpl) const {
    NTIDSigfmMatchResult result {};
    result.frameKeypoints = probe.keypoints;
    result.frameUsable = probe.info && probe.keypoints >= kMinKeypoints;
    if (!result.frameUsable || width <= 0 || height <= 0 || tmpl.samples.empty() ||
        tmpl.width != static_cast<uint32_t>(width) || tmpl.height != static_cast<uint32_t>(height) ||
        probe.gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height))
        return result;

    int bestScore = 0;
    int bestIndex = -1;
    for (size_t i = 0; i < tmpl.samples.size(); i++) {
        const NTIDSigfmSample &sample = tmpl.samples[i];
        if (!sample.info)
            continue;
        const int score = sigfm_match_score(sample.info, probe.info);
        if (score > bestScore) {
            bestScore = score;
            bestIndex = static_cast<int>(i);
        }
        if (score >= kMatchThreshold) {
            result.matched = true;
            result.matchedSampleIndex = static_cast<int>(i);
            result.sigfmScore = score;
            return result;
        }
    }
    result.sigfmScore = bestScore;
    result.matchedSampleIndex = bestIndex;
    if (!nccFallback_)
        return result;

    float bestNcc = -1.0f;
    int bestNccIndex = -1;
    for (size_t i = 0; i < tmpl.samples.size(); i++) {
        const NTIDSigfmSample &sample = tmpl.samples[i];
        if (sample.gray.size() != probe.gray.size())
            continue;
        float ncc = 0.0f;
        if (!computeAlignedNcc(sample.gray, probe.gray, width, height, ncc))
            continue;
        if (ncc > bestNcc) {
            bestNcc = ncc;
            bestNccIndex = static_cast<int>(i);
        }
    }
    result.nccScore = bestNcc > 0.0f ? bestNcc : 0.0f;
    if (bestNcc >= kNccThreshold) {
        result.matched = true;
        result.fallbackUsed = true;
        result.matchedSampleIndex = bestNccIndex;
    }
    return result;
}

bool NTIDSigfmMatcher::match(const std::vector<uint8_t> &gray,
                             int width,
                             int height,
                             const NTIDSigfmTemplate &tmpl,
                             NTIDSigfmMatchResult *resultOut) const {
    NTIDSigfmProbe probe;
    if (resultOut)
        *resultOut = NTIDSigfmMatchResult {};
    (void)prepareProbe(gray, width, height, probe);
    if (!probe.info && width > 0 && height > 0 &&
        gray.size() != static_cast<size_t>(width) * static_cast<size_t>(height))
        return false;
    NTIDSigfmMatchResult result = matchProbe(probe, width, height, tmpl);
    if (resultOut)
        *resultOut = result;
    return true;
}

bool NTIDSigfmMatcher::serializeTemplate(const NTIDSigfmTemplate &tmpl, std::vector<uint8_t> &bytesOut) const {
    bytesOut.clear();
    if (tmpl.width == 0 || tmpl.height == 0 || tmpl.samples.empty() || tmpl.samples.size() > kMaxSamples)
        return false;
    std::vector<uint8_t> out;
    out.reserve(64U + tmpl.samples.size() * 16384U);
    appendU32(out, kTemplateMagic);
    appendU32(out, kTemplateVersion);
    appendU32(out, tmpl.width);
    appendU32(out, tmpl.height);
    appendU32(out, static_cast<uint32_t>(tmpl.samples.size()));
    for (const NTIDSigfmSample &sample : tmpl.samples) {
        if (!sample.info || sample.gray.size() != static_cast<size_t>(tmpl.width) * static_cast<size_t>(tmpl.height))
            return false;
        int encodedLength = 0;
        unsigned char *encoded = sigfm_serialize_binary(sample.info, &encodedLength);
        if (!encoded || encodedLength <= 0) {
            std::free(encoded);
            return false;
        }
        appendU32(out, static_cast<uint32_t>(encodedLength));
        appendU32(out, static_cast<uint32_t>(sample.gray.size()));
        appendU32(out, sample.keypoints);
        out.insert(out.end(), encoded, encoded + encodedLength);
        out.insert(out.end(), sample.gray.begin(), sample.gray.end());
        std::free(encoded);
    }
    bytesOut = std::move(out);
    return true;
}

bool NTIDSigfmMatcher::deserializeTemplate(const uint8_t *bytes, size_t length, NTIDSigfmTemplate &tmplOut) const {
    tmplOut.clear();
    if (!bytes || length < 20U)
        return false;
    size_t offset = 0;
    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t count = 0;
    if (!readU32(bytes, length, offset, magic) || !readU32(bytes, length, offset, version) ||
        !readU32(bytes, length, offset, width) || !readU32(bytes, length, offset, height) ||
        !readU32(bytes, length, offset, count))
        return false;
    if (magic != kTemplateMagic || version != kTemplateVersion || width == 0 || height == 0 ||
        width > 1024U || height > 1024U || count == 0 || count > kMaxSamples)
        return false;
    const size_t graySize = static_cast<size_t>(width) * static_cast<size_t>(height);

    NTIDSigfmTemplate parsed;
    parsed.width = width;
    parsed.height = height;
    parsed.samples.reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t encodedLength = 0;
        uint32_t grayLength = 0;
        uint32_t keypoints = 0;
        if (!readU32(bytes, length, offset, encodedLength) || !readU32(bytes, length, offset, grayLength) ||
            !readU32(bytes, length, offset, keypoints))
            return false;
        if (encodedLength == 0 || grayLength != graySize || offset + encodedLength > length ||
            offset + encodedLength + grayLength > length)
            return false;
        SigfmImgInfo *info = sigfm_deserialize_binary(bytes + offset, static_cast<int>(encodedLength));
        if (!info)
            return false;
        offset += encodedLength;
        NTIDSigfmSample sample;
        sample.info = info;
        sample.keypoints = keypoints ? keypoints : static_cast<uint32_t>(std::max(0, sigfm_keypoints_count(info)));
        sample.gray.assign(bytes + offset, bytes + offset + grayLength);
        offset += grayLength;
        parsed.samples.push_back(std::move(sample));
    }
    if (offset != length)
        return false;
    tmplOut = std::move(parsed);
    return true;
}

bool NTIDSigfmMatcher::runSelfTest(std::string &outputOut, std::string *errorOut) {
    constexpr int width = 80;
    constexpr int height = 80;
    const std::vector<uint8_t> genuineA = makeSyntheticPrint(0);
    const std::vector<uint8_t> genuineB = makeSyntheticPrint(1);
    const std::vector<uint8_t> impostor = makeSyntheticPrint(2);
    if (genuineA == genuineB)
        return failWith(errorOut, "self-test synthetic prints are identical");

    NTIDSigfmMatcher matcher(true);
    NTIDSigfmTemplate enrollTemplate;
    NTIDSigfmQuality quality {};
    if (!matcher.addSample(enrollTemplate, genuineA, width, height, &quality) || !quality.acceptable)
        return failWith(errorOut, "self-test enroll extraction failed: " + quality.rejectReason);
    if (quality.keypoints < NTIDSigfmMatcher::kMinKeypoints)
        return failWith(errorOut, "self-test keypoint floor failed");

    std::vector<uint8_t> serialized;
    if (!matcher.serializeTemplate(enrollTemplate, serialized))
        return failWith(errorOut, "self-test template serialization failed");
    NTIDSigfmTemplate restored;
    NTIDSigfmMatcher restoredMatcher(true);
    if (!restoredMatcher.deserializeTemplate(serialized.data(), serialized.size(), restored) ||
        restored.samples.size() != 1U || restored.samples[0].keypoints != enrollTemplate.samples[0].keypoints ||
        restored.samples[0].gray != genuineA)
        return failWith(errorOut, "self-test template deserialization mismatch");

    NTIDSigfmMatchResult genuineResult {};
    if (!restoredMatcher.match(genuineB, width, height, restored, &genuineResult) || !genuineResult.frameUsable ||
        !genuineResult.matched)
        return failWith(errorOut, "self-test genuine match failed");

    NTIDSigfmMatchResult identicalResult {};
    if (!restoredMatcher.match(genuineA, width, height, restored, &identicalResult) || !identicalResult.matched)
        return failWith(errorOut, "self-test identical match failed");

    NTIDSigfmMatchResult impostorResult {};
    if (!restoredMatcher.match(impostor, width, height, restored, &impostorResult))
        return failWith(errorOut, "self-test impostor match errored");
    if (impostorResult.matched)
        return failWith(errorOut, "self-test impostor was accepted");

    float nccAligned = 0.0f;
    if (!NTIDSigfmMatcher::findNccBestShift(genuineA, genuineB, width, height, nccAligned) ||
        nccAligned < NTIDSigfmMatcher::kNccThreshold)
        return failWith(errorOut, "self-test aligned NCC genuine check failed");
    float nccImpostor = 0.0f;
    if (!NTIDSigfmMatcher::findNccBestShift(genuineA, impostor, width, height, nccImpostor) ||
        nccImpostor >= NTIDSigfmMatcher::kNccThreshold)
        return failWith(errorOut, "self-test aligned NCC impostor check failed");

    char buf[320];
    snprintf(buf,
             sizeof(buf),
             "self-test ok: keypoints=%u sigfm_genuine=%d sigfm_identical=%d sigfm_impostor=%d "
             "ncc_genuine=%.3f ncc_impostor=%.3f template_bytes=%zu",
             quality.keypoints,
             genuineResult.sigfmScore,
             identicalResult.sigfmScore,
             impostorResult.sigfmScore,
             static_cast<double>(nccAligned),
             static_cast<double>(nccImpostor),
             serialized.size());
    outputOut = buf;
    return true;
}
