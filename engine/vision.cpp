#include "engine/vision.hpp"
#include "engine/tracking.hpp"
#include <bcrypt.h>
#include <opencv2/core/ocl.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect/face.hpp>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace presence {
namespace {
constexpr int detectorSide = 416;
constexpr int backend = cv::dnn::DNN_BACKEND_OPENCV, target = cv::dnn::DNN_TARGET_CPU;
constexpr uint32_t personModel = 1, faceModel = 2, identityModel = 4, livenessModel = 8;

std::vector<uint8_t> model(const fs::path& path) {
    auto bytes = readFile(path, 64 * 1024 * 1024);
    if (bytes.size() < 10000) throw std::runtime_error("Missing or invalid model. Reinstall PresenceOS.");
    return bytes;
}
cv::dnn::Net loadNet(const fs::path& path) {
    auto net = cv::dnn::readNetFromONNX(model(path));
    net.setPreferableBackend(backend);
    net.setPreferableTarget(target);
    return net;
}
cv::Rect2f visible(cv::Rect2f box, const cv::Mat& frame) {
    return box & cv::Rect2f(0, 0, static_cast<float>(frame.cols), static_cast<float>(frame.rows));
}
Box normalize(cv::Rect2f box, const cv::Mat& frame) {
    const auto bounds = visible(box, frame);
    return {bounds.x / frame.cols, bounds.y / frame.rows, bounds.width / frame.cols, bounds.height / frame.rows};
}
Appearance appearance(const cv::Mat& frame, Box box) {
    // Ignore the top of the box to reduce sensitivity to hands, head turns and hair.
    const bool cropped = box.y < .035f;
    const bool fullHeight = box.h * frame.rows > 2.05f * box.w * frame.cols;
    const float upper = cropped ? .13f : fullHeight ? .26f : .38f;
    const cv::Rect region = visible({(box.x + box.w * .18f) * frame.cols, (box.y + box.h * upper) * frame.rows,
        box.w * .64f * frame.cols, box.h * .42f * frame.rows}, frame);
    Appearance signature{};
    if (region.width < 10 || region.height < 10) return signature;
    cv::Mat tiny, hsv;
    cv::resize(frame(region), tiny, {24, 24}, 0, 0, cv::INTER_AREA);
    cv::cvtColor(tiny, hsv, cv::COLOR_BGR2HSV);
    for (auto it = hsv.begin<cv::Vec3b>(); it != hsv.end<cv::Vec3b>(); ++it) {
        const auto c = *it;
        const size_t index = c[1] < 48 ? c[2] / 32 :
            8 + (c[0] / 15) + (c[2] > 116 ? 12 : 0);
        signature[index] += 1.f / 576.f;
    }
    return signature;
}
float similarity(const Embedding& query, std::span<const float> templates) {
    float best = -2;
    for (size_t i = 0; i + query.size() <= templates.size(); i += query.size())
        best = std::max(best, std::inner_product(query.begin(), query.end(), templates.begin() + i, 0.f));
    return best;
}
float expectedDistance(const float* logits) {
    const float high = *std::max_element(logits, logits + 8);
    float total = 0, expectation = 0;
    for (unsigned j = 0; j < 8; ++j) {
        const float weight = std::exp(logits[j] - high);
        total += weight;
        expectation += weight * j;
    }
    return expectation / total;
}
struct Challenge {
    TrackId track = 0;
    Time started{}, turned{};
    float neutral = 0;
    int direction = 0;
    unsigned samples = 0;
    std::array<cv::Point2f, 4> anchor{};
    cv::Point2f noseAnchor;

    Liveness observe(TrackId id, const float* face, Time now, std::wstring& message) {
        const std::array<cv::Point2f, 4> current{{{face[4], face[5]}, {face[6], face[7]},
                                                  {face[10], face[11]}, {face[12], face[13]}}};
        const cv::Point2f nose(face[8], face[9]);
        const float eyeDistance = std::max(8.f, std::abs(face[4] - face[6]));
        const float yaw = (nose.x - (face[4] + face[6]) * .5f) / eyeDistance;
        if (track != id || now - started > 3600ms) {
            *this = {};
            track = id; started = now; neutral = yaw;
            anchor = current;
            noseAnchor = nose;
            uint8_t random = 0;
            if (BCryptGenRandom(nullptr, &random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
                return Liveness::Inconclusive;
            direction = (random & 1) ? 1 : -1;
        }
        const float moved = (yaw - neutral) * direction;
        if (!direction) return Liveness::Inconclusive;
        if (turned == Time{}) {
            if (now - started >= 240ms && moved >= .22f &&
                nonPlanar(current, nose, eyeDistance)) turned = now;
            else if (now - started >= 400ms)
                message = direction > 0 ? L"Turn slightly to your left, then face the camera." :
                                         L"Turn slightly to your right, then face the camera.";
        } else {
            message = L"Face the camera again.";
            if (now - turned >= 150ms && std::abs(yaw - neutral) < .13f) ++samples;
            if (samples) return Liveness::Challenge;
        }
        return Liveness::Inconclusive;
    }
    bool nonPlanar(const std::array<cv::Point2f, 4>& current, cv::Point2f nose, float eyeDistance) const {
        const cv::Mat transform = cv::getPerspectiveTransform(anchor.data(), current.data(), cv::DECOMP_SVD);
        const auto* h = transform.ptr<double>();
        const double x = noseAnchor.x, y = noseAnchor.y, w = h[6] * x + h[7] * y + h[8];
        if (std::abs(w) < .001) return false;
        const double px = (h[0] * x + h[1] * y + h[2]) / w, py = (h[3] * x + h[4] * y + h[5]) / w;
        const double residual = std::hypot(nose.x - px, nose.y - py);
        return std::isfinite(residual) && residual > eyeDistance * .055 && residual < eyeDistance * .7;
    }
};
}

struct Vision::Impl {
    cv::Ptr<cv::FaceDetectorYN> detector;
    cv::Ptr<cv::FaceRecognizerSF> recognizer;
    cv::dnn::Net personNet, passiveNet;
    std::vector<cv::String> personOutputs;
    cv::Mat resized, square, blob, faceInput, faces, aligned, features, small, bgra, gray, edges, passiveBlob;
    std::vector<cv::Mat> outputs;
    BodyTracker tracker;
    Challenge challenge;
    fs::path livenessPath;
    Time lastPassive{};

    std::vector<BodyDetection> people(const cv::Mat& frame) {
        const double ratio = double(detectorSide) / std::max(frame.cols, frame.rows);
        const cv::Size size{std::max(1, cvRound(frame.cols * ratio)), std::max(1, cvRound(frame.rows * ratio))};
        const int left = (detectorSide - size.width) / 2, top = (detectorSide - size.height) / 2;
        cv::resize(frame, resized, size, 0, 0, cv::INTER_AREA);
        cv::copyMakeBorder(resized, square, top, detectorSide - size.height - top, left,
            detectorSide - size.width - left, cv::BORDER_CONSTANT, cv::Scalar(104, 116, 124));
        cv::dnn::Image2BlobParams p;
        p.mean = {103.53, 116.28, 123.675};
        p.scalefactor = {1. / 57.375, 1. / 57.12, 1. / 58.395};
        cv::dnn::blobFromImageWithParams(square, blob, p);
        personNet.setInput(blob);
        personNet.forward(outputs, personOutputs);
        std::vector<cv::Rect2d> boxes;
        std::vector<float> scores;
        for (const int stride : {8, 16, 32}) {
            const unsigned grid = static_cast<unsigned>(detectorSide / stride), cells = grid * grid;
            const float* classes = nullptr;
            const float* distances = nullptr;
            for (const auto& output : outputs) {
                if (output.total() == cells * 80) classes = output.ptr<float>();
                if (output.total() == cells * 32) distances = output.ptr<float>();
            }
            if (!classes || !distances) {
                std::string shapes;
                for (const auto& output : outputs) shapes += " " + std::to_string(output.total());
                throw std::runtime_error("Unexpected NanoDet output for stride " + std::to_string(stride) + ":" + shapes);
            }
            for (unsigned i = 0; i < cells; ++i) {
                const float score = classes[i * 80];
                if (!(score >= .24f)) continue;
                const float* bounds = distances + i * 32;
                const float x = static_cast<float>(i % grid * stride) + (stride - 1) * .5f;
                const float y = static_cast<float>(i / grid * stride) + (stride - 1) * .5f;
                const auto l = (x - expectedDistance(bounds) * stride - left) / ratio;
                const auto t = (y - expectedDistance(bounds + 8) * stride - top) / ratio;
                const auto r = (x + expectedDistance(bounds + 16) * stride - left) / ratio;
                const auto b = (y + expectedDistance(bounds + 24) * stride - top) / ratio;
                if (!std::isfinite(l + t + r + b)) continue;
                const cv::Rect2d rect = cv::Rect2d(l, t, r - l, b - t) & cv::Rect2d(0, 0, frame.cols, frame.rows);
                if (rect.width < frame.cols * .06 || rect.height < frame.rows * .12) continue;
                boxes.push_back(rect);
                scores.push_back(score);
            }
        }
        std::vector<int> selected;
        cv::dnn::NMSBoxes(boxes, scores, .239f, .50f, selected, 1.f, 140);
        std::vector<BodyDetection> result;
        for (const auto i : selected) {
            const Box box = normalize(boxes[i], frame);
            result.push_back({box, appearance(frame, box), scores[i]});
            if (result.size() == peopleLimit) break;
        }
        return result;
    }
    void scanTrustedRegion(const cv::Mat& frame, Box prior, std::vector<BodyDetection>& detections) {
        if (prior.w <= 0 || detections.size() >= peopleLimit ||
            std::any_of(detections.begin(), detections.end(), [&](const BodyDetection& body) {
                return body.score >= .26f && overlap(body.box, prior) >= .20f;
            })) return;
        const cv::Rect region = visible({(prior.x - prior.w * .42f) * frame.cols, 0,
            prior.w * 1.84f * frame.cols, frame.rows * std::min(1.f, prior.y + prior.h + .18f)}, frame);
        if (region.width < 80 || region.height < 100 ||
            region.area() > frame.cols * frame.rows * .82) return;
        for (auto body : people(frame(region))) {
            body.box = {(region.x + body.box.x * region.width) / frame.cols,
                        (region.y + body.box.y * region.height) / frame.rows,
                        body.box.w * region.width / frame.cols, body.box.h * region.height / frame.rows};
            if (body.score < .26f || overlap(body.box, prior) < .10f ||
                std::any_of(detections.begin(), detections.end(), [&](const BodyDetection& item) {
                    return overlap(item.box, body.box) > .46f;
                })) continue;
            detections.push_back(body);
            if (detections.size() == peopleLimit) break;
        }
    }
    void detect(const cv::Mat& frame) {
        const double factor = std::min(1., 416. / std::max(frame.cols, frame.rows));
        cv::resize(frame, faceInput, {}, factor, factor, cv::INTER_AREA);
        detector->setInputSize(faceInput.size());
        detector->detect(faceInput, faces);
        for (int row = 0; row < faces.rows; ++row)
            for (int col = 0; col < 14; ++col) faces.at<float>(row, col) /= static_cast<float>(factor);
    }
    std::optional<Embedding> encode(const cv::Mat& frame, const cv::Mat& face, std::wstring& feedback) {
        const float* f = face.ptr<float>();
        const cv::Rect2f bounds(f[0], f[1], f[2], f[3]);
        const cv::Rect region = visible(bounds, frame);
        if (region.width < 48 || region.height < 48 || region.area() < bounds.area() * .88f) {
            feedback = L"Move closer and keep your whole face in view.";
            return {};
        }
        if (cv::norm(cv::Point2f(f[4] - f[6], f[5] - f[7])) < bounds.width * .19f || f[14] < .76f) {
            feedback = L"Turn slightly toward the camera.";
            return {};
        }
        cv::cvtColor(frame(region), gray, cv::COLOR_BGR2GRAY);
        const double light = cv::mean(gray)[0];
        if (light < 43 || light > 224) { feedback = L"Adjust the lighting on your face."; return {}; }
        cv::Laplacian(gray, edges, CV_32F);
        cv::Scalar mean, deviation;
        cv::meanStdDev(edges, mean, deviation);
        if (deviation[0] < 5.5) { feedback = L"Hold still until the camera focuses."; return {}; }
        recognizer->alignCrop(frame, face, aligned);
        recognizer->feature(aligned, features);
        const double norm = cv::norm(features);
        if (features.total() != templateDimensions || !std::isfinite(norm) || norm < .0001)
            throw std::runtime_error("Invalid SFace embedding.");
        Embedding embedding;
        std::transform(features.ptr<float>(), features.ptr<float>() + embedding.size(), embedding.begin(),
                       [norm](float element) { return static_cast<float>(element / norm); });
        return embedding;
    }
    float passive(const cv::Mat& patch) {
        if (passiveNet.empty()) passiveNet = loadNet(livenessPath);
        lastPassive = Clock::now();
        cv::dnn::Image2BlobParams p;
        p.size = {128, 128};
        p.swapRB = true;
        p.mean = {151.2405, 119.5950, 107.8395};
        p.scalefactor = {1. / 63.0105, 1. / 56.4570, 1. / 55.0035};
        cv::dnn::blobFromImageWithParams(patch, passiveBlob, p);
        passiveNet.setInput(passiveBlob);
        const cv::Mat output = passiveNet.forward();
        if (output.total() != 2 || !cv::checkRange(output)) throw std::runtime_error("Invalid liveness output.");
        const float* probabilities = output.ptr<float>();
        if (probabilities[0] < 0.f || probabilities[0] > 1.f || std::abs(probabilities[0] + probabilities[1] - 1) > .01f)
            throw std::runtime_error("Unexpected liveness probability range.");
        return probabilities[0];
    }
};

Vision::Vision(const fs::path& directory) : impl_(std::make_unique<Impl>()) {
    cv::setNumThreads(1);
    cv::ocl::setUseOpenCL(false);
    auto& v = *impl_;
    v.detector = cv::FaceDetectorYN::create("onnx", model(directory / L"face_detection_yunet_2023mar.onnx"),
                                          {}, {320, 240}, .70f, .3f, 256, backend, target);
    v.recognizer = cv::FaceRecognizerSF::create("onnx",
        model(directory / L"face_recognition_sface_2021dec_int8.onnx"), {}, backend, target);
    v.personNet = loadNet(directory / L"object_detection_nanodet_2022nov_int8bq.onnx");
    v.personOutputs = v.personNet.getUnconnectedOutLayersNames();
    v.livenessPath = directory / L"anti-spoof-mn3.onnx";
    if (!fs::is_regular_file(v.livenessPath)) throw std::runtime_error("Missing liveness model. Reinstall PresenceOS.");
}
Vision::~Vision() = default;
void Vision::invalidateTrack() { impl_->tracker = {}; impl_->challenge = {}; }
void Vision::authenticate(TrackId id) { impl_->tracker.authenticate(id); }

Observation Vision::inspect(const cv::Mat& frame, const Settings& settings, State state, Demand demand,
                            std::span<const float> templates, Time now, TrackId trusted) {
    auto& v = *impl_;
    Observation out;
    const auto before = Clock::now();
    auto bodies = v.people(frame);
    if (trusted && (state == State::Trusted || state == State::Uncertain))
        v.scanTrustedRegion(frame, v.tracker.lastBounds(trusted, now), bodies);
    const auto inferenceDone = Clock::now();
    auto body = v.tracker.update(bodies, trusted, now);
    out.bodyMs = std::chrono::duration<double, std::milli>(inferenceDone - before).count();
    out.trackMs = std::chrono::duration<double, std::milli>(Clock::now() - inferenceDone).count();
    out.modelFlags = personModel;
    out.people = body.people;
    out.personCount = body.count;
    for (unsigned i = 0; i < body.count; ++i) if (body.people[i].id == trusted) {
        out.person = body.people[i].bounds;
        out.confidence = body.people[i].continuity;
    }
    if (state == State::Trusted || state == State::Uncertain) {
        out.evidence = body.trusted;
        if (state == State::Trusted || out.evidence.kind == Evidence::Continuity ||
            out.evidence.kind == Evidence::Replacement) {
            if (!v.passiveNet.empty() && now - v.lastPassive > 30s) v.passiveNet = {};
            v.challenge = {};
            return out;
        }
    } else out.evidence.kind = body.count ? Evidence::Ambiguous : Evidence::Empty;

    if (!demand.detectFace || (body.count == 0 && demand.identify && state != State::Enrolling)) {
        v.challenge = {};
        return out;
    }
    out.modelFlags |= faceModel;
    v.detect(frame);
    const bool enrollment = state == State::Enrolling;
    struct Candidate { int row; TrackId track; float match, rank; };
    std::vector<Candidate> eligible;
    bool unmatched = false;
    for (int i = 0; i < v.faces.rows && out.faceCount < peopleLimit; ++i) {
        const cv::Mat face = v.faces.row(i);
        const float* f = face.ptr<float>();
        const auto box = normalize({f[0], f[1], f[2], f[3]}, frame);
        out.faces[out.faceCount++] = box;
        if (!demand.identify) continue;
        const TrackId id = associateFace(box, body, settings.seat);
        if (!id) continue;
        const bool inSeat = settings.seat.contains(box.x + box.w * .5f, box.y + box.h * .5f);
        if (enrollment && !inSeat) continue;
        out.modelFlags |= identityModel;
        auto encoded = v.encode(frame, face, out.feedback);
        if (!encoded) continue;
        if (enrollment) {
            if (out.embedding) {
                out.embedding.reset();
                out.feedback = L"Keep only your face inside the seating region.";
                return out;
            }
            out.embedding = encoded;
            out.face = box;
            out.feedback = L"Sample ready.";
            continue;
        }
        if (templates.empty()) continue;
        const float score = similarity(*encoded, templates);
        out.similarity = std::max(out.similarity, score);
        if (score >= static_cast<float>(settings.similarity) / 100.f)
            eligible.push_back({i, id, score, score + (inSeat ? .025f : 0.f)});
        else unmatched = true;
    }
    if (enrollment || !demand.identify) return out;
    std::sort(eligible.begin(), eligible.end(), [](Candidate a, Candidate b) { return a.rank > b.rank; });
    out.feedback = out.feedback.empty() ? L"Look toward the camera." : out.feedback;
    bool sawSpoof = false;
    for (const auto& candidate : eligible) {
        const float* f = v.faces.ptr<float>(candidate.row);
        const cv::Rect patch = visible({f[0], f[1], f[2], f[3]}, frame);
        out.modelFlags |= livenessModel;
        const float score = v.passive(frame(patch));
        if (score > out.liveScore) out.liveScore = score;
        if (score < .22f) {
            sawSpoof = true;
            if (v.challenge.track == candidate.track) v.challenge = {};
            continue;
        }
        out.liveness = Liveness::Inconclusive;
        Liveness accepted = score >= .78f ? Liveness::Live : Liveness::Inconclusive;
        if (accepted == Liveness::Inconclusive && settings.activeChallenge && score >= .42f &&
            (&candidate == &eligible.front() || v.challenge.track == candidate.track)) {
            accepted = v.challenge.observe(candidate.track, f, now, out.feedback);
        }
        if (accepted == Liveness::Live || accepted == Liveness::Challenge) {
            out.evidence = {Evidence::Match, candidate.track, accepted};
            out.liveness = accepted;
            out.liveScore = score;
            out.similarity = candidate.match;
            out.face = normalize({f[0], f[1], f[2], f[3]}, frame);
            out.feedback = L"Identity and liveness matched.";
            return out;
        }
    }
    if (eligible.empty() || (sawSpoof && out.liveness == Liveness::Unavailable)) v.challenge = {};
    if (sawSpoof && out.liveness == Liveness::Unavailable) {
        out.evidence = {Evidence::RejectedSpoof};
        out.liveness = Liveness::Spoof;
        out.feedback = L"Liveness check rejected the presentation.";
    } else if (unmatched && eligible.empty() && state != State::Uncertain) {
        out.evidence = {Evidence::UnknownFace};
        out.feedback = L"Face does not match the enrolled samples.";
    } else if (!eligible.empty() && out.feedback == L"Look toward the camera.") {
        out.feedback = L"Liveness inconclusive. Face the camera in even light.";
    }
    return out;
}

void Vision::preview(const cv::Mat& frame, bool mirror, Preview& result) {
    const double scale = std::min(double(previewWidth) / frame.cols, double(previewHeight) / frame.rows);
    auto& v = *impl_;
    cv::resize(frame, v.small, {}, scale, scale, cv::INTER_AREA);
    if (mirror) cv::flip(v.small, v.small, 1);
    result.width = static_cast<uint32_t>(v.small.cols);
    result.height = static_cast<uint32_t>(v.small.rows);
    cv::Mat out(v.small.rows, v.small.cols, CV_8UC4, result.pixels.data());
    cv::cvtColor(v.small, out, cv::COLOR_BGR2BGRA);
}
void Vision::smokeTest() {
    cv::Mat synthetic(240, 320, CV_8UC3, cv::Scalar::all(128));
    impl_->people(synthetic);
    impl_->detect(synthetic);
    cv::Mat crop(112, 112, CV_8UC3, cv::Scalar::all(128));
    impl_->recognizer->feature(crop, impl_->features);
    impl_->passive(crop);
    Challenge geometry;
    geometry.anchor = {{{30, 30}, {60, 30}, {35, 60}, {55, 60}}};
    geometry.noseAnchor = {45, 46};
    const std::array<cv::Point2f, 4> shifted{{{38, 30}, {68, 30}, {43, 60}, {63, 60}}};
    if (geometry.nonPlanar(shifted, {53, 46}, 30) || !geometry.nonPlanar(shifted, {57, 46}, 30))
        throw std::runtime_error("Challenge geometry did not distinguish planar motion from landmark residual.");
    if (impl_->features.total() != templateDimensions || !cv::checkRange(impl_->features))
        throw std::runtime_error("Face model smoke test failed.");
}
} // namespace presence
