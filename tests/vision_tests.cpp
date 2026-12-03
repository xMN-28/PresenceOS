#include "engine/camera.hpp"
#include "engine/vision.hpp"
#include <opencv2/dnn.hpp>
#include <opencv2/imgcodecs.hpp>
#include <iostream>
#include <stdexcept>

int wmain(int count, wchar_t** arguments) {
    using namespace presence;
    if (count < 2) return 2;
    try {
        Vision vision(arguments[1]);
        auto started = Clock::now();
        vision.smokeTest();
        constexpr int rounds = 20;
        for (int i = 0; i < rounds; ++i) vision.smokeTest();
        const double average = std::chrono::duration<double, std::milli>(Clock::now() - started).count() / (rounds + 1);
        std::cout << "All four CPU models ran on synthetic input. Average full stack: "
                  << average << " ms (includes first inference).\n";
        if (count > 3 && std::wstring_view(arguments[2]) == L"--torso-fixture") {
            const cv::Mat image = cv::imdecode(readFile(arguments[3], 8 * 1024 * 1024), cv::IMREAD_COLOR);
            if (image.empty()) throw std::runtime_error("Unable to open the supplied torso fixture.");
            const int cut = image.rows * 42 / 100;
            const auto torso = image.rowRange(cut, image.rows);
            const auto full = vision.inspect(image, Settings{}, State::Unenrolled, {true, false, false, 3}, {}, Clock::now());
            vision.invalidateTrack();
            const auto cropped = vision.inspect(torso, Settings{}, State::Unenrolled, {true, false, false, 3}, {}, Clock::now());
            std::cout << "Independent person boxes in full fixture: " << full.personCount
                      << "; head cropped: " << cropped.personCount << ".\n";
            if (!full.personCount || !cropped.personCount || cropped.modelFlags != 1)
                throw std::runtime_error("Independent detector did not find both body views in this fixture.");
            return 0;
        }
        if (count < 3 || std::wstring_view(arguments[2]) != L"--camera") {
            cv::Mat frame(480, 640, CV_8UC3, cv::Scalar(88, 69, 52));
            Settings settings;
            double body = 0, track = 0;
            for (int i = 0; i < rounds; ++i) {
                auto result = vision.inspect(frame, settings, State::Trusted, {true, false, false, 3}, {}, Clock::now(), 1);
                body += result.bodyMs;
                track += result.trackMs;
                if (result.modelFlags != 1 || result.faceCount || result.liveScore >= 0)
                    throw std::runtime_error("Stable trusted processing ran non-body inference.");
            }
            std::cout << "V2 body pipeline " << body / rounds << " ms; track association "
                      << track / rounds << " ms (synthetic empty scene).\n";
            if (count > 3 && std::wstring_view(arguments[2]) == L"--compare-baseline") {
                const auto bytes = readFile(arguments[3], 16 * 1024 * 1024);
                auto old = cv::dnn::readNetFromONNX(bytes);
                old.setPreferableBackend(cv::dnn::DNN_BACKEND_OPENCV);
                old.setPreferableTarget(cv::dnn::DNN_TARGET_CPU);
                auto input = cv::dnn::blobFromImage(cv::Mat(224, 224, CV_8UC3, cv::Scalar(128, 128, 128)),
                    1.0 / 127.5, {}, cv::Scalar::all(127.5), true);
                std::vector<cv::Mat> output;
                const auto names = old.getUnconnectedOutLayersNames();
                old.setInput(input);
                old.forward(output, names);
                const auto begin = Clock::now();
                for (int i = 0; i < rounds; ++i) {
                    old.setInput(input);
                    old.forward(output, names);
                }
                auto ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                std::cout << "V1 MediaPipe 224 network only " << ms / rounds
                          << " ms (same worker/runtime; excludes pre/postprocessing).\n";
            }
            return 0;
        }
        Camera camera;
        const auto devices = camera.devices();
        std::wcout << L"Camera devices: " << devices.size() << L'\n';
        for (const auto& device : devices) std::wcout << L"  " << device.name << L'\n';
        Settings settings;
        auto issue = camera.open(settings);
        if (issue != CameraIssue::None) {
            std::wcerr << cameraIssueText(issue, camera.result()) << L'\n';
            return 1;
        }
        cv::Mat frame;
        Handle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        for (int i = 0; i < 12; ++i) {
            issue = camera.read(frame, cancel.get());
            if (issue != CameraIssue::None || frame.empty()) {
                std::wcerr << cameraIssueText(issue, camera.result()) << L'\n';
                return 1;
            }
        }
        const auto observed = vision.inspect(frame, settings, State::Authenticating,
                                                {true, true, true, 15}, {}, Clock::now());
        std::wcout << L"Media Foundation frame: " << frame.cols << L"x" << frame.rows
                   << L"; local inference completed.\n";
        camera.close();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
