#include "engine/tracking.hpp"
#include <cmath>

namespace presence {
namespace {
float leftRight(Box a, Box b) { return (std::max)(0.f, (std::min)(a.x + a.w, b.x + b.w) - (std::max)(a.x, b.x)); }
float topBottom(Box a, Box b) { return (std::max)(0.f, (std::min)(a.y + a.h, b.y + b.h) - (std::max)(a.y, b.y)); }
float affinity(const Appearance& a, const Appearance& b) {
    float score = 0;
    for (size_t i = 0; i < a.size(); ++i) score += (std::min)(a[i], b[i]);
    return score;
}
}
float overlap(Box a, Box b) {
    const auto intersection = leftRight(a, b) * topBottom(a, b);
    return intersection / (std::max)(.00001f, a.w * a.h + b.w * b.h - intersection);
}
TrackId associateFace(Box face, const BodyFrame& body, Box seat) {
    const float x = face.x + face.w * .5f, y = face.y + face.h * .5f;
    float best = 0, runnerUp = 0;
    TrackId id = 0;
    for (unsigned i = 0; i < body.count; ++i) {
        const auto& person = body.people[i];
        const auto& b = person.bounds;
        if (x < b.x - b.w * .12f || x > b.x + b.w * 1.12f || y < b.y - face.h * .25f ||
            y > b.y + b.h * .63f || face.w > b.w * .96f) continue;
        const float proximity = std::abs(x - (b.x + b.w * .5f)) / b.w;
        const float height = std::abs(y - (b.y + b.h * .22f)) / b.h;
        const float area = seat.contains(x, y) ? .03f : 0;
        const float score = 1.f - proximity - height * .75f + area;
        if (score > best) { runnerUp = best; best = score; id = person.id; }
        else runnerUp = (std::max)(runnerUp, score);
    }
    return best > .38f && best - runnerUp > .11f ? id : 0;
}
void BodyTracker::authenticate(TrackId id) {
    for (auto& track : tracks_) if (track.id == id) {
        track.uncertain = false;
        track.replacementFrames = 0;
        track.reference = track.detection.appearance;
        break;
    }
}
Box BodyTracker::lastBounds(TrackId id, Time now) const {
    if (!id) return {};
    for (const auto& track : tracks_)
        if (track.id == id && !track.uncertain && now - track.lastSeen <= 750ms)
            return track.detection.box;
    return {};
}

BodyFrame BodyTracker::update(std::span<const BodyDetection> detections, TrackId trusted, Time now) {
    BodyFrame result;
    result.trusted.kind = Evidence::Empty;
    std::erase_if(tracks_, [&](const Track& track) { return now - track.lastSeen > 2200ms; });
    struct Pair { size_t track, detection; float score, appearance, iou; };
    std::vector<Pair> pairs;
    std::array<float, peopleLimit * 2> best{}, second{};
    const size_t count = (std::min)(detections.size(), size_t(peopleLimit));
    for (size_t i = 0; i < tracks_.size(); ++i) {
        auto& track = tracks_[i];
        track.seen = false;
        const auto current = track.detection.box;
        auto predicted = current;
        const float elapsed = (std::min)(.45f, std::chrono::duration<float>(now - track.lastSeen).count());
        predicted.x += track.velocityX * elapsed;
        predicted.y += track.velocityY * elapsed;
        for (size_t j = 0; j < count; ++j) {
            const auto& candidate = detections[j];
            const auto box = candidate.box;
            const float iou = (std::max)(overlap(predicted, box), overlap(current, box) * .93f);
            const float dx = (box.x + box.w * .5f) - (predicted.x + predicted.w * .5f);
            const float dy = (box.y + box.h * .64f) - (predicted.y + predicted.h * .64f);
            const float distance = std::hypot(dx, dy * .55f);
            const float size = (std::max)(.16f, (std::max)(predicted.w, box.w));
            const float proximity = (std::max)(0.f, 1.f - distance / (size * .78f));
            const float color = affinity(track.detection.appearance, candidate.appearance);
            const float original = affinity(track.reference, candidate.appearance);
            const float horizontal = leftRight(current, box) / (std::min)(current.w, box.w);
            const float vertical = topBottom(current, box) / (std::min)(current.h, box.h);
            // A standing torso can enter the frame from the top and change the box center
            // and height abruptly. Look for shared body area and appearance in that case.
            const bool clippedContinuation = track.id == trusted && box.y < .06f &&
                horizontal > .76f && vertical > .52f && color >= .55f && original >= .40f;
            if (!clippedContinuation && iou < .08f && proximity < .42f) continue;
            const float spatial = clippedContinuation ? (std::max)(iou, .65f * horizontal * vertical) : iou;
            const float score = .48f * spatial + .22f * proximity + .22f * color + .08f * original;
            if (score < .31f) continue;
            pairs.push_back({i, j, score, .72f * color + .28f * original, iou});
            if (score > best[i]) { second[i] = best[i]; best[i] = score; }
            else second[i] = (std::max)(second[i], score);
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](Pair a, Pair b) {
        if (a.score != b.score) return a.score > b.score;
        return a.track < b.track || (a.track == b.track && a.detection < b.detection);
    });
    std::array<bool, peopleLimit> used{};
    const auto trustedIndex = std::find_if(tracks_.begin(), tracks_.end(), [trusted](const Track& x) {
        return x.id == trusted;
    });
    bool trustedContested = false;
    for (const auto& pair : pairs) {
        auto& track = tracks_[pair.track];
        if (track.seen || used[pair.detection]) continue;
        const auto& body = detections[pair.detection];
        if (track.id == trusted) {
            const bool competitor = std::any_of(pairs.begin(), pairs.end(), [&](const Pair& other) {
                return other.track != pair.track && other.detection == pair.detection &&
                       other.score > pair.score - .095f && tracks_[other.track].detection.score > .32f;
            });
            const bool ambiguous = competitor || (second[pair.track] > 0 &&
                best[pair.track] - second[pair.track] < .105f);
            if (ambiguous || pair.appearance < .36f || body.score < .26f) {
                trustedContested = true;
                if (ambiguous) track.uncertain = true;
                if (!ambiguous && pair.iou > .54f && pair.appearance < .22f) {
                    if (++track.replacementFrames >= 2) {
                        track.uncertain = true;
                        result.trusted.kind = Evidence::Replacement;
                    }
                } else track.replacementFrames = 0;
                continue;
            }
            track.replacementFrames = 0;
            const bool recoverable = !track.uncertain &&
                (now - track.lastSeen <= 750ms || (pair.iou > .66f && pair.appearance > .76f &&
                 now - track.lastSeen <= 950ms));
            if (recoverable) result.trusted = {Evidence::Continuity, trusted};
            else track.uncertain = true;
        }
        const auto previous = track.detection.box;
        const auto seconds = (std::max)(.06f, std::chrono::duration<float>(now - track.lastSeen).count());
        track.velocityX = .45f * track.velocityX + .55f * std::clamp((body.box.x - previous.x) / seconds, -.75f, .75f);
        track.velocityY = .45f * track.velocityY + .55f * std::clamp((body.box.y - previous.y) / seconds, -.75f, .75f);
        track.lastSeen = now;
        track.seen = true;
        track.detection = body;
        track.continuity = pair.score;
        used[pair.detection] = true;
    }
    if (trustedIndex != tracks_.end() && !trustedIndex->seen && best[trustedIndex - tracks_.begin()] > 0)
        trustedContested = true;
    if (trusted && result.trusted.kind == Evidence::Empty && (trustedContested ||
        (trustedIndex != tracks_.end() && trustedIndex->seen))) result.trusted.kind = Evidence::Ambiguous;
    for (size_t i = 0; i < count && tracks_.size() < peopleLimit * 2; ++i) {
        if (used[i] || detections[i].score < .38f) continue;
        const auto& detection = detections[i];
        tracks_.push_back({next_++, detection, detection.appearance, now, 0, 0, 0, false, true});
        if (!next_) ++next_;
    }
    for (const auto& track : tracks_) {
        if (!track.seen || result.count == result.people.size()) continue;
        result.people[result.count++] = {track.detection.box, track.id, track.detection.score, track.continuity};
    }
    return result;
}
}
