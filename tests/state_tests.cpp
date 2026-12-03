#include "engine/tracking.hpp"
#include <iostream>
#include <stdexcept>

using namespace presence;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void authenticate(Session& session, TrackId id, Time time) {
    for (int i = 0; i < 3; ++i) session.observe({Evidence::Match, id, Liveness::Live}, time + i * 100ms);
}
BodyDetection person(Box location, unsigned color, float confidence = .8f) {
    BodyDetection detection{location, {}, confidence};
    detection.appearance[color] = 1;
    return detection;
}
int main() {
    try {
        const auto time = Time{} + 10s;
        Session s;
        s.start(true, false);
        for (int i = 0; i < 4; ++i) s.observe({Evidence::Match, 1, Liveness::Inconclusive}, time + i * 100ms);
        require(s.state() == State::Authenticating, "Similarity and inconclusive PAD must not authenticate.");
        for (int i = 0; i < 6; ++i) s.observe({Evidence::Match, TrackId(i % 2 + 1), Liveness::Live}, time + 1s + i * 100ms);
        require(s.state() == State::Authenticating, "Never aggregate evidence across tracks.");
        BodyTracker tracker;
        auto owner = person({.16f,.19f,.36f,.66f}, 5);
        auto stranger = person({.62f,.1f,.37f,.85f}, 12);
        auto frame = tracker.update(std::array{owner}, 0, time + 2s);
        require(frame.count == 1, "Enrollment requires a body track.");
        const TrackId trusted = frame.people[0].id;
        authenticate(s, trusted, time + 2s);
        tracker.authenticate(trusted);
        require(s.trustedTrack() == trusted && !s.demand(true, false, 3, 2, 15).detectFace,
                "Trusted mode runs without facial inference even with preview.");
        for (int i = 0; i < 4; ++i) {
            // Turning, occluding the head, and standing with a cropped upper edge arrive
            // as independent body boxes. No face evidence is fed to the session.
            owner.box.y = .19f - i * .06f;
            owner.box.h = .66f + i * .045f;
            frame = tracker.update(std::array{stranger, owner}, trusted, time + 2400ms + i * 320ms);
            require(frame.count == 2 && frame.trusted.kind == Evidence::Continuity &&
                    frame.trusted.track == trusted, "Keep the same body track with a larger second person.");
            s.observe(frame.trusted, time + 2400ms + i * 320ms);
        }
        require(s.state() == State::Trusted, "Face occlusion and standing must not lock.");
        {
            BodyTracker posture;
            auto seated = person({.38f,.35f,.22f,.60f}, 6);
            const auto initialPosture = posture.update(std::array{seated}, 0, time);
            const auto id = initialPosture.people[0].id;
            posture.authenticate(id);
            require(posture.update({}, id, time + 320ms).trusted.kind == Evidence::Empty,
                    "Missing body evidence alone must never satisfy continuity.");
            auto standing = person({.35f,0,.30f,.75f}, 6);
            require(posture.update(std::array{standing}, id, time + 550ms).trusted.kind == Evidence::Continuity,
                    "A top-clipped torso can rejoin its authenticated track after an interrupted detection.");
            auto bystander = person(standing.box, 22);
            require(posture.update(std::array{bystander}, id, time + 800ms).trusted.kind != Evidence::Continuity,
                    "A clipped silhouette with different appearance cannot inherit trust.");
        }
        const Box outsideSeat{.68f, .20f, .14f, .21f};
        require(associateFace({.285f, .09f, .10f, .12f}, frame, outsideSeat) == trusted,
                "A smaller face associates with its own body outside the preferred region.");
        auto crossed = frame;
        crossed.people[1].bounds = crossed.people[0].bounds;
        const auto bounds = crossed.people[0].bounds;
        require(!associateFace({bounds.x + bounds.w * .35f, bounds.y + bounds.h * .12f,
                    bounds.w * .3f, bounds.h * .2f}, crossed, outsideSeat),
                "An overlapping face cannot pick a body through a tie.");
        auto loss = time + 3650ms;
        frame = tracker.update(std::array{stranger}, trusted, loss);
        s.observe(frame.trusted, loss);
        require(s.state() == State::Uncertain, "A different visible person does not keep trust.");
        frame = tracker.update(std::array{stranger, owner}, trusted, loss + 240ms);
        s.observe(frame.trusted, loss + 240ms);
        require(s.state() == State::Trusted, "Brief uncontested body occlusion should recover.");
        loss += 600ms;
        for (int i = 0; i < 5; ++i)
            s.observe(tracker.update(std::array{stranger}, trusted, loss + i * 250ms).trusted, loss + i * 250ms);
        s.tick(loss + 1499ms, 1500ms);
        require(s.state() == State::Uncertain, "Use the existing tolerance on trusted-body loss.");
        s.tick(loss + 1500ms, 1500ms);
        require(s.state() == State::SecuredEmpty && s.reason() == Reason::TrustedAbsent && !s.trustedTrack(),
                "Trusted departure must lock with an explicit reason.");
        for (int i = 0; i < 4; ++i) s.observe({Evidence::RejectedSpoof, trusted, Liveness::Spoof}, loss + 2s + i * 100ms);
        require(secured(s.state()), "A rejected presentation cannot restore.");
        for (int i = 0; i < 3; ++i) s.observe({Evidence::UnknownFace, 2}, loss + 3s + i * 100ms);
        require(secured(s.state()), "Unknown face cannot restore.");
        authenticate(s, 7, loss + 4s);
        require(s.state() == State::Restoring && s.trustedTrack() == 7, "Live enrolled person restores their associated track.");
        s.restored();
        s.observe({Evidence::Replacement}, loss + 5s);
        require(secured(s.state()) && s.reason() == Reason::IdentityReplacement, "Replacement must invalidate trust.");
        s.pause(); s.nativeLock(true); s.suspend(true);
        require(s.state() == State::Suspended, "Suspend takes precedence.");
        s.suspend(false); s.nativeLock(false);
        require(s.state() == State::Paused && !s.demand(true, false, 3, 2, 15).camera, "Pause survives native unlock.");
        s.resume(); s.cameraLost();
        require(s.reason() == Reason::CameraFailure && s.state() == State::CameraUnavailable, "Camera failure is diagnosed.");
        s.retry(); s.lock();
        require(s.reason() == Reason::Manual && secured(s.state()), "Manual soft lock is diagnosed.");
        RecoverySequence seq;
        require(!seq.press(VK_OEM_PERIOD, VK_OEM_PERIOD, 3, time) &&
                !seq.press(VK_OEM_PERIOD, VK_OEM_PERIOD, 3, time + 2s) &&
                !seq.press(VK_OEM_PERIOD, VK_OEM_PERIOD, 3, time + 2100ms) &&
                seq.press(VK_OEM_PERIOD, VK_OEM_PERIOD, 3, time + 2200ms), "Recovery sequence still times out correctly.");
        std::array<BodyDetection, 8> load;
        for (unsigned i = 0; i < load.size(); ++i)
            load[i] = person({.03f + .115f * i, .18f, .095f, .68f}, i);
        BodyTracker bench;
        const auto initial = bench.update(load, 0, time);
        const auto started = Clock::now();
        for (int i = 1; i <= 2000; ++i) {
            const auto current = bench.update(load, initial.people[0].id, time + i * 100ms);
            require(current.count == 8 && current.trusted.kind == Evidence::Continuity, "IDs must remain stable at eight people.");
        }
        std::cout << "Eight-person association: "
                  << std::chrono::duration<double, std::milli>(Clock::now() - started).count() / 2000
                  << " ms per synthetic frame.\n";
        std::cout << "Body continuity, multi-person IDs, liveness gating, recovery, and lock reasons passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
