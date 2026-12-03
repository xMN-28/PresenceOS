#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string_view>

namespace presence {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using namespace std::chrono_literals;

enum class State : uint32_t {
    Initializing, Unenrolled, Enrolling, Authenticating, Trusted, Uncertain,
    SecuredEmpty, SecuredAuthenticating, Restoring, Paused, WindowsLocked,
    CameraUnavailable, Suspended, Error
};

inline bool secured(State state) {
    return state == State::SecuredEmpty || state == State::SecuredAuthenticating ||
           state == State::Restoring;
}

inline std::wstring_view label(State state) {
    switch (state) {
    case State::Initializing: return L"Starting";
    case State::Unenrolled: return L"Enrollment needed";
    case State::Enrolling: return L"Enrolling face";
    case State::Authenticating: return L"Waiting for your face";
    case State::Trusted: return L"Trusted session active";
    case State::Uncertain: return L"Checking presence";
    case State::SecuredEmpty: return L"Privacy screen active";
    case State::SecuredAuthenticating: return L"Verifying returning user";
    case State::Restoring: return L"Restoring desktop";
    case State::Paused: return L"Protection paused";
    case State::WindowsLocked: return L"Windows session locked";
    case State::CameraUnavailable: return L"Camera unavailable";
    case State::Suspended: return L"System suspended";
    case State::Error: return L"Protection error";
    }
    return L"Unknown";
}

using TrackId = uint32_t;
enum class Evidence { Empty, Ambiguous, Continuity, Match, UnknownFace, Replacement, RejectedSpoof };
enum class Liveness : uint32_t { Unavailable, Inconclusive, Live, Spoof, Challenge };
enum class Reason { None, TrustedAbsent, TrackLost, IdentityReplacement, Manual, CameraFailure, Verified, Recovered };
inline std::wstring_view reasonLabel(Reason reason) {
    switch (reason) {
    case Reason::TrustedAbsent: return L"Trusted person absent";
    case Reason::TrackLost: return L"Trusted track lost or occluded";
    case Reason::IdentityReplacement: return L"Identity replacement suspected";
    case Reason::Manual: return L"Manual soft lock";
    case Reason::CameraFailure: return L"Camera or inference failure";
    case Reason::Verified: return L"Identity and liveness verified";
    case Reason::Recovered: return L"Trusted body track recovered";
    default: return L"—";
    }
}
struct FrameEvidence {
    Evidence kind = Evidence::Empty;
    TrackId track = 0;
    Liveness liveness = Liveness::Unavailable;
};

struct Demand {
    bool camera = false;
    bool detectFace = false;
    bool identify = false;
    unsigned fps = 0;
};

class Session {
public:
    State state() const { return state_; }
    bool paused() const { return paused_; }
    TrackId trustedTrack() const { return trustedTrack_; }
    Reason reason() const { return reason_; }

    void start(bool enrolled, bool paused) {
        enrolled_ = enrolled;
        paused_ = paused;
        reset();
    }
    void pause() { paused_ = true; reset(); }
    void resume() { paused_ = false; reset(); }
    void nativeLock(bool locked) { nativeLocked_ = locked; reset(); }
    void suspend(bool suspended) { suspended_ = suspended; reset(); }
    void retry() { reset(); }
    void cameraLost() { if (isInteractive()) invalidate(State::CameraUnavailable, Reason::CameraFailure); }
    void failure() { if (isInteractive()) invalidate(State::Error, Reason::CameraFailure); }
    void enroll() {
        if (isInteractive() && !paused_ && !secured(state_)) enter(State::Enrolling);
    }
    void enrollmentSaved() { enrolled_ = true; reset(); }
    void enrollmentDeleted() { enrolled_ = false; reset(); }
    void lock() {
        if (isInteractive() && enrolled_ && !paused_ && !secured(state_) &&
            state_ != State::Enrolling && state_ != State::CameraUnavailable && state_ != State::Error)
            invalidate(State::SecuredEmpty, Reason::Manual);
    }
    void restored() {
        if (state_ == State::Restoring) enter(State::Trusted);
    }

    void observe(FrameEvidence evidence, Time now) {
        switch (state_) {
        case State::Authenticating:
            if (confirm(evidence, now)) authenticate(evidence.track, State::Trusted);
            break;
        case State::Trusted:
            if (evidence.kind == Evidence::Replacement) {
                invalidate(State::SecuredAuthenticating, Reason::IdentityReplacement);
            } else if (evidence.kind == Evidence::Empty || evidence.kind == Evidence::Ambiguous ||
                       (evidence.kind == Evidence::Continuity && evidence.track != trustedTrack_)) {
                uncertaintyStarted_ = now;
                reason_ = evidence.kind == Evidence::Empty ? Reason::TrustedAbsent : Reason::TrackLost;
                enter(State::Uncertain);
            }
            break;
        case State::Uncertain:
            if (evidence.kind == Evidence::Replacement)
                invalidate(State::SecuredAuthenticating, Reason::IdentityReplacement);
            else if (evidence.kind == Evidence::Continuity && evidence.track == trustedTrack_) {
                reason_ = Reason::Recovered;
                enter(State::Trusted);
            } else if (confirm(evidence, now)) authenticate(evidence.track, State::Trusted);
            else if (evidence.kind == Evidence::Empty) reason_ = Reason::TrustedAbsent;
            break;
        case State::SecuredEmpty:
        case State::SecuredAuthenticating:
            if (evidence.kind == Evidence::Empty) enter(State::SecuredEmpty);
            else {
                if (state_ == State::SecuredEmpty) enter(State::SecuredAuthenticating);
                if (confirm(evidence, now)) authenticate(evidence.track, State::Restoring);
            }
            break;
        default: break;
        }
    }
    void tick(Time now, std::chrono::milliseconds tolerance) {
        if (state_ == State::Uncertain && now - uncertaintyStarted_ >= tolerance)
            invalidate(State::SecuredEmpty, reason_);
    }
    Demand demand(bool preview, bool gaming, unsigned normal, unsigned reduced, unsigned auth) const {
        switch (state_) {
        case State::Unenrolled: return preview ? Demand{true, true, false, 5} : Demand{};
        case State::Enrolling: return {true, true, true, std::min(auth, 10u)};
        case State::Trusted: return {true, false, false, gaming ? reduced : normal};
        case State::Uncertain: return {true, true, true, std::min(auth, 10u)};
        case State::Authenticating:
        case State::SecuredAuthenticating: return {true, true, true, auth};
        case State::SecuredEmpty: return {true, true, true, 4};
        case State::Paused: return {};
        default: return {};
        }
    }

private:
    bool isInteractive() const { return !nativeLocked_ && !suspended_; }
    void reset() {
        trustedTrack_ = 0;
        reason_ = Reason::None;
        if (suspended_) enter(State::Suspended);
        else if (nativeLocked_) enter(State::WindowsLocked);
        else if (paused_) enter(State::Paused);
        else if (!enrolled_) enter(State::Unenrolled);
        else enter(State::Authenticating);
    }
    void enter(State next) {
        state_ = next;
        matchCount_ = 0;
    }
    void invalidate(State next, Reason reason) {
        trustedTrack_ = 0;
        reason_ = reason;
        enter(next);
    }
    void authenticate(TrackId track, State next) {
        trustedTrack_ = track;
        reason_ = Reason::Verified;
        enter(next);
    }
    bool confirm(FrameEvidence evidence, Time now) {
        if (evidence.kind != Evidence::Match || !evidence.track ||
            (evidence.liveness != Liveness::Live && evidence.liveness != Liveness::Challenge)) {
            matchCount_ = 0;
            return false;
        }
        if (matchCount_ && (now - lastMatch_ > 800ms || evidence.track != candidate_)) matchCount_ = 0;
        candidate_ = evidence.track;
        if (!matchCount_) firstMatch_ = now;
        lastMatch_ = now;
        return ++matchCount_ >= 3 && now - firstMatch_ >= 160ms;
    }

    State state_ = State::Initializing;
    bool enrolled_ = false;
    bool paused_ = false;
    bool nativeLocked_ = false;
    bool suspended_ = false;
    unsigned matchCount_ = 0;
    TrackId trustedTrack_ = 0, candidate_ = 0;
    Reason reason_ = Reason::None;
    Time firstMatch_{}, lastMatch_{}, uncertaintyStarted_{};
};

class RecoverySequence {
public:
    bool press(unsigned vk, unsigned expected, unsigned count, Time now) {
        if (vk != expected) {
            reset();
            return false;
        }
        if (now - last_ > 1200ms) reset();
        last_ = now;
        if (++matched_ < count) return false;
        reset();
        return true;
    }
    void reset() { matched_ = 0; }
private:
    unsigned matched_ = 0;
    Time last_{};
};
} // namespace presence
