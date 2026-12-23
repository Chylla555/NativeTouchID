//
// ntid_sigfm_matcher.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef NTID_SIGFM_MATCHER_HPP
#define NTID_SIGFM_MATCHER_HPP

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

#include "sigfm.hpp"

struct NTIDSigfmQuality {
    bool acceptable {false};
    uint32_t keypoints {0};
    float edgeQuality {0.0f};
    std::string rejectReason;
};

struct NTIDSigfmSample {
    SigfmImgInfo *info {nullptr};
    std::vector<uint8_t> gray;
    uint32_t keypoints {0};

    NTIDSigfmSample() = default;
    ~NTIDSigfmSample();
    NTIDSigfmSample(const NTIDSigfmSample &other);
    NTIDSigfmSample &operator=(const NTIDSigfmSample &other);
    NTIDSigfmSample(NTIDSigfmSample &&other) noexcept;
    NTIDSigfmSample &operator=(NTIDSigfmSample &&other) noexcept;

    void reset();
};

struct NTIDSigfmTemplate {
    uint32_t width {0};
    uint32_t height {0};
    std::vector<NTIDSigfmSample> samples;

    void clear();
};

struct NTIDSigfmProbe {
    SigfmImgInfo *info {nullptr};
    std::vector<uint8_t> gray;
    uint32_t keypoints {0};

    NTIDSigfmProbe() = default;
    ~NTIDSigfmProbe();
    NTIDSigfmProbe(const NTIDSigfmProbe &) = delete;
    NTIDSigfmProbe &operator=(const NTIDSigfmProbe &) = delete;
    NTIDSigfmProbe(NTIDSigfmProbe &&other) noexcept;
    NTIDSigfmProbe &operator=(NTIDSigfmProbe &&other) noexcept;

    void reset();
};

struct NTIDSigfmMatchResult {
    bool frameUsable {false};
    bool matched {false};
    int matchedSampleIndex {-1};
    int sigfmScore {0};
    float nccScore {0.0f};
    bool fallbackUsed {false};
    uint32_t frameKeypoints {0};
};

class NTIDSigfmMatcher {
public:
    static constexpr uint32_t kMinKeypoints = 25U;
    static constexpr int kMatchThreshold = 40;
    static constexpr uint32_t kMaxSamples = 16U;
    static constexpr float kNccThreshold = 0.55f;
    static constexpr float kMinEdgeQuality = 8.0f;
    static constexpr uint8_t kEdgeThreshold = 18U;

    explicit NTIDSigfmMatcher(bool nccFallback = true);

    static float computeEdgeQuality(const std::vector<uint8_t> &gray, int width, int height);

    bool addSample(NTIDSigfmTemplate &tmpl,
                   const std::vector<uint8_t> &gray,
                   int width,
                   int height,
                   NTIDSigfmQuality *qualityOut = nullptr) const;

    bool prepareProbe(const std::vector<uint8_t> &gray,
                      int width,
                      int height,
                      NTIDSigfmProbe &probeOut,
                      NTIDSigfmQuality *qualityOut = nullptr) const;

    NTIDSigfmMatchResult matchProbe(const NTIDSigfmProbe &probe,
                                    int width,
                                    int height,
                                    const NTIDSigfmTemplate &tmpl) const;

    bool match(const std::vector<uint8_t> &gray,
               int width,
               int height,
               const NTIDSigfmTemplate &tmpl,
               NTIDSigfmMatchResult *resultOut = nullptr) const;

    bool serializeTemplate(const NTIDSigfmTemplate &tmpl, std::vector<uint8_t> &bytesOut) const;
    bool deserializeTemplate(const uint8_t *bytes, size_t length, NTIDSigfmTemplate &tmplOut) const;

    static bool runSelfTest(std::string &outputOut, std::string *errorOut = nullptr);
    static bool findNccBestShift(const std::vector<uint8_t> &reference,
                                 const std::vector<uint8_t> &probe,
                                 int width,
                                 int height,
                                 float &scoreOut);

private:
    static bool computeAlignedNcc(const std::vector<uint8_t> &reference,
                                  const std::vector<uint8_t> &probe,
                                  int width,
                                  int height,
                                  float &scoreOut);

    bool nccFallback_ {true};
};

#endif
