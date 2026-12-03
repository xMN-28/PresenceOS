#pragma once
#include "engine/local.hpp"

namespace presence {
using Appearance = std::array<float, 32>;
struct BodyDetection { Box box; Appearance appearance; float score = 0; };
struct BodyFrame {
    std::array<PersonDiagnostic, peopleLimit> people{};
    unsigned count = 0;
    FrameEvidence trusted;
};

float overlap(Box a, Box b);
TrackId associateFace(Box face, const BodyFrame& body, Box seat);
class BodyTracker {
public:
    BodyFrame update(std::span<const BodyDetection> detections, TrackId trusted, Time now);
    void authenticate(TrackId id);
    Box lastBounds(TrackId id, Time now) const;
private:
    struct Track {
        TrackId id{};
        BodyDetection detection;
        Appearance reference{};
        Time lastSeen{};
        float velocityX{}, velocityY{}, continuity{};
        bool uncertain = false, seen = false;
        unsigned replacementFrames = 0;
    };
    std::vector<Track> tracks_;
    TrackId next_ = 1;
};
}
