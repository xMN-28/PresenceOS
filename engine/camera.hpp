#pragma once

#include "engine/local.hpp"
#include <opencv2/core.hpp>
#include <memory>

namespace presence {
enum class CameraIssue { None, Busy, Missing, Access, Failure, Timeout };
std::wstring cameraIssueText(CameraIssue issue, HRESULT result);

class Camera {
public:
    Camera();
    ~Camera();
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;
    std::vector<CameraDevice> devices();
    CameraIssue open(const Settings& settings);
    CameraIssue read(cv::Mat& frame, HANDLE cancel);
    void close();
    HRESULT result() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
