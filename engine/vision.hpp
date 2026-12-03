#pragma once

#include "engine/local.hpp"
#include <opencv2/core.hpp>
#include <memory>
#include <optional>

namespace presence {
using Embedding = std::array<float, templateDimensions>;
struct Observation {
    FrameEvidence evidence;
    std::optional<Embedding> embedding;
    Box face, person;
    float confidence = 0, similarity = -2;
    float liveScore = -1;
    Liveness liveness = Liveness::Unavailable;
    uint32_t modelFlags = 0, personCount = 0, faceCount = 0;
    std::array<PersonDiagnostic, peopleLimit> people{};
    std::array<Box, peopleLimit> faces{};
    double bodyMs = 0, trackMs = 0;
    std::wstring feedback;
};

class Vision {
public:
    explicit Vision(const fs::path& directory);
    ~Vision();
    Observation inspect(const cv::Mat& frame, const Settings& settings, State state,
                        Demand demand, std::span<const float> templates, Time now, TrackId trusted = 0);
    void authenticate(TrackId id);
    void preview(const cv::Mat& frame, bool mirror, Preview& result);
    void invalidateTrack();
    void smokeTest();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
