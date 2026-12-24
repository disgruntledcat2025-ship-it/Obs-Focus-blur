from __future__ import annotations

import argparse
from pathlib import Path


def one(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected one match, found {count}")
    return text.replace(old, new, 1)


def patch(project: Path) -> None:
    cpp_path = project / "src" / "focus_blur_filter.cpp"
    hpp_path = project / "src" / "focus_blur_filter.hpp"
    cpp = cpp_path.read_text(encoding="utf-8-sig")
    hpp = hpp_path.read_text(encoding="utf-8-sig")

    hpp = one(
        hpp,
        "#include <chrono>\n#include <memory>\n#include <mutex>\n",
        "#include <chrono>\n#include <condition_variable>\n#include <cstdint>\n"
        "#include <memory>\n#include <mutex>\n#include <thread>\n#include <utility>\n",
        "worker headers",
    )
    hpp = one(
        hpp,
        "    bool detectOpenPalmLocked(const cv::Mat &bgr, cv::Point2f *handCenter);\n",
        "    bool detectOpenPalmLocked(const cv::Mat &bgr, cv::Point2f *handCenter);\n"
        "    void gestureWorkerLoop();\n",
        "worker declaration",
    )
    hpp = one(
        hpp,
        "    Ort::Env env_;\n    std::unique_ptr<Ort::Session> session_;\n",
        "    Ort::Env env_;\n    std::unique_ptr<Ort::Session> session_;\n"
        "    std::mutex gesture_model_mutex_;\n"
        "    std::mutex gesture_worker_mutex_;\n"
        "    std::condition_variable gesture_worker_cv_;\n"
        "    std::thread gesture_worker_;\n"
        "    bool gesture_worker_stop_ = false;\n"
        "    bool gesture_job_pending_ = false;\n"
        "    cv::Mat gesture_job_frame_;\n"
        "    bool gesture_result_ready_ = false;\n"
        "    bool gesture_result_open_palm_ = false;\n"
        "    cv::Point2f gesture_result_center_{0.5f, 0.5f};\n"
        "    std::uint64_t gesture_result_sequence_ = 0;\n"
        "    std::uint64_t gesture_consumed_sequence_ = 0;\n",
        "worker queue fields",
    )
    hpp = one(
        hpp,
        "    cv::Point2f gesture_zoom_anchor_{0.5f, 0.5f};\n",
        "    cv::Point2f gesture_zoom_anchor_{0.5f, 0.5f};\n"
        "    cv::Point2f gesture_zoom_anchor_target_{0.5f, 0.5f};\n",
        "smoothed anchor target",
    )

    cpp = one(
        cpp,
        "{\n    update(settings);\n}\n\nFocusBlurFilter::~FocusBlurFilter()\n{\n"
        "    std::lock_guard<std::mutex> lock(mutex_);\n"
        "    session_.reset();\n"
        "    palm_detector_session_.reset();\n"
        "    hand_landmark_session_.reset();\n}",
        "{\n"
        "    update(settings);\n"
        "    try {\n"
        "        gesture_worker_ = std::thread(&FocusBlurFilter::gestureWorkerLoop, this);\n"
        "    } catch (const std::exception &e) {\n"
        "        blog(LOG_ERROR, \"[FocusBlur] Could not start background hand worker: %s\", e.what());\n"
        "    }\n"
        "}\n\n"
        "FocusBlurFilter::~FocusBlurFilter()\n"
        "{\n"
        "    {\n"
        "        std::lock_guard<std::mutex> workerLock(gesture_worker_mutex_);\n"
        "        gesture_worker_stop_ = true;\n"
        "        gesture_job_pending_ = false;\n"
        "        gesture_job_frame_.release();\n"
        "    }\n"
        "    gesture_worker_cv_.notify_all();\n"
        "    if (gesture_worker_.joinable())\n"
        "        gesture_worker_.join();\n"
        "    std::lock_guard<std::mutex> lock(mutex_);\n"
        "    session_.reset();\n"
        "    {\n"
        "        std::lock_guard<std::mutex> modelLock(gesture_model_mutex_);\n"
        "        palm_detector_session_.reset();\n"
        "        hand_landmark_session_.reset();\n"
        "    }\n"
        "}",
        "start and stop worker safely",
    )
    cpp = one(
        cpp,
        "    gesture_zoom_enabled_ = obs_data_get_bool(settings, \"gesture_zoom_enabled\");\n",
        "    gesture_zoom_enabled_ = obs_data_get_bool(settings, \"gesture_zoom_enabled\");\n"
        "    {\n"
        "        std::lock_guard<std::mutex> workerLock(gesture_worker_mutex_);\n"
        "        gesture_job_pending_ = false;\n"
        "        gesture_job_frame_.release();\n"
        "        gesture_result_ready_ = false;\n"
        "        gesture_consumed_sequence_ = gesture_result_sequence_;\n"
        "    }\n",
        "clear stale worker results on settings update",
    )
    cpp = one(
        cpp,
        "        gesture_zoom_velocity_ = 0.0f;\n        open_palm_active_ = false;",
        "        gesture_zoom_velocity_ = 0.0f;\n"
        "        gesture_zoom_anchor_ = cv::Point2f(0.5f, 0.5f);\n"
        "        gesture_zoom_anchor_target_ = cv::Point2f(0.5f, 0.5f);\n"
        "        open_palm_active_ = false;",
        "reset tracking anchor on disable",
    )
    cpp = one(
        cpp,
        "bool FocusBlurFilter::loadGestureModelsLocked()\n{\n"
        "    if (palm_detector_session_ && hand_landmark_session_)\n",
        "bool FocusBlurFilter::loadGestureModelsLocked()\n{\n"
        "    std::lock_guard<std::mutex> modelLock(gesture_model_mutex_);\n"
        "    if (palm_detector_session_ && hand_landmark_session_)\n",
        "protect gesture sessions during load",
    )
    cpp = one(
        cpp,
        "    cpuOptions.SetIntraOpNumThreads(2);\n    cpuOptions.SetInterOpNumThreads(1);\n",
        "    cpuOptions.SetIntraOpNumThreads(1);\n    cpuOptions.SetInterOpNumThreads(1);\n",
        "limit CPU fallback threads for hand inference",
    )

    worker = r'''void FocusBlurFilter::gestureWorkerLoop()
{
    for (;;) {
        cv::Mat frame;
        {
            std::unique_lock<std::mutex> lock(gesture_worker_mutex_);
            gesture_worker_cv_.wait(lock, [this] {
                return gesture_worker_stop_ || gesture_job_pending_;
            });
            if (gesture_worker_stop_)
                return;
            frame = std::move(gesture_job_frame_);
            gesture_job_pending_ = false;
        }

        bool openPalm = false;
        cv::Point2f handCenter(0.5f, 0.5f);
        try {
            std::lock_guard<std::mutex> modelLock(gesture_model_mutex_);
            openPalm = detectOpenPalmLocked(frame, &handCenter);
        } catch (const std::exception &e) {
            blog(LOG_WARNING, "[FocusBlur] Background hand inference failed: %s", e.what());
        }

        {
            std::lock_guard<std::mutex> lock(gesture_worker_mutex_);
            if (gesture_worker_stop_)
                return;
            gesture_result_open_palm_ = openPalm;
            gesture_result_center_ = handCenter;
            ++gesture_result_sequence_;
            gesture_result_ready_ = true;
        }
    }
}

'''
    cpp = one(
        cpp,
        "void FocusBlurFilter::updateGestureZoomLocked(",
        worker + "void FocusBlurFilter::updateGestureZoomLocked(",
        "insert background hand worker",
    )

    cpp = one(
        cpp,
        "                zoom_direction_ = next_zoom_direction_;\n"
        "                next_zoom_direction_ = -next_zoom_direction_;\n"
        "                gesture_zoom_anchor_.x = std::clamp(gesture_candidate_center_.x, 0.0f, 1.0f);\n"
        "                gesture_zoom_anchor_.y = std::clamp(gesture_candidate_center_.y, 0.0f, 1.0f);",
        "                zoom_direction_ = gesture_zoom_ > 1.04f ? -1 : 1;\n"
        "                gesture_zoom_anchor_target_.x = std::clamp(handCenter.x, 0.0f, 1.0f);\n"
        "                gesture_zoom_anchor_target_.y = std::clamp(handCenter.y, 0.0f, 1.0f);",
        "choose zoom direction from actual current zoom",
    )
    cpp = one(
        cpp,
        "    if (openPalmDetected) {\n"
        "        gesture_missed_frames_ = 0;\n"
        "        if (!open_palm_active_) {",
        "    if (openPalmDetected) {\n"
        "        gesture_missed_frames_ = 0;\n"
        "        if (open_palm_active_) {\n"
        "            // Update the target continuously; the video callback smooths it.\n"
        "            gesture_zoom_anchor_target_.x = std::clamp(handCenter.x, 0.0f, 1.0f);\n"
        "            gesture_zoom_anchor_target_.y = std::clamp(handCenter.y, 0.0f, 1.0f);\n"
        "        } else {",
        "track palm while gesture remains active",
    )
    cpp = one(
        cpp,
        "            if (++gesture_missed_frames_ >= 2) {",
        "            if (++gesture_missed_frames_ >= 3) {",
        "tolerate short detector misses while hand moves",
    )
    cpp = one(
        cpp,
        "    if (!gesture_zoom_enabled_ || !palm_detector_session_ || !hand_landmark_session_) {",
        "    if (!gesture_zoom_enabled_) {",
        "remove render-thread access to worker-owned sessions",
    )

    old = '''    if (gesture_zoom_enabled_ && palm_detector_session_ && hand_landmark_session_ &&
        (last_gesture_inference_.time_since_epoch().count() == 0 ||
         now - last_gesture_inference_ >= std::chrono::milliseconds(200))) {
        try {
            cv::Point2f handCenter(0.5f, 0.5f);
            const bool openPalm = detectOpenPalmLocked(original, &handCenter);
            updateGestureZoomLocked(openPalm, handCenter);
        } catch (const std::exception &e) {
            if (!logged_gesture_error_) {
                blog(LOG_ERROR, "[FocusBlur] Hand gesture inference failed: %s", e.what());
                logged_gesture_error_ = true;
            }
            updateGestureZoomLocked(false, cv::Point2f(0.5f, 0.5f));
        }
        last_gesture_inference_ = now;
    }
'''
    new = '''    if (gesture_zoom_enabled_ && gesture_worker_.joinable() &&
        (last_gesture_inference_.time_since_epoch().count() == 0 ||
         now - last_gesture_inference_ >= std::chrono::milliseconds(200))) {
        {
            std::lock_guard<std::mutex> workerLock(gesture_worker_mutex_);
            if (!gesture_worker_stop_) {
                // Keep one pending frame only: newer camera data replaces stale work.
                gesture_job_frame_ = original.clone();
                gesture_job_pending_ = true;
            }
        }
        gesture_worker_cv_.notify_one();
        last_gesture_inference_ = now;
    }

    bool hasGestureResult = false;
    bool detectedOpenPalm = false;
    cv::Point2f detectedHandCenter(0.5f, 0.5f);
    {
        std::lock_guard<std::mutex> workerLock(gesture_worker_mutex_);
        if (gesture_result_ready_ && gesture_result_sequence_ != gesture_consumed_sequence_) {
            detectedOpenPalm = gesture_result_open_palm_;
            detectedHandCenter = gesture_result_center_;
            gesture_consumed_sequence_ = gesture_result_sequence_;
            hasGestureResult = true;
        }
    }
    if (gesture_zoom_enabled_ && hasGestureResult)
        updateGestureZoomLocked(detectedOpenPalm, detectedHandCenter);
'''
    cpp = one(cpp, old, new, "replace blocking hand inference in OBS video callback")

    cpp = one(
        cpp,
        "    last_zoom_update_ = now;\n    const float desiredZoomVelocity =",
        "    last_zoom_update_ = now;\n"
        "    const float anchorSmoothing = 1.0f - std::exp(-zoomDt / 0.32f);\n"
        "    gesture_zoom_anchor_.x += (gesture_zoom_anchor_target_.x - gesture_zoom_anchor_.x) * anchorSmoothing;\n"
        "    gesture_zoom_anchor_.y += (gesture_zoom_anchor_target_.y - gesture_zoom_anchor_.y) * anchorSmoothing;\n"
        "    const float desiredZoomVelocity =",
        "smooth crop follow movement",
    )

    process_body = cpp[cpp.index("obs_source_frame *FocusBlurFilter::process("):]
    if "detectOpenPalmLocked(original" in process_body:
        raise RuntimeError("Synchronous hand model inference remains in process().")
    if "gesture_zoom_ > 1.04f ? -1 : 1" not in cpp:
        raise RuntimeError("Zoom direction selection was not changed.")
    if "gesture_zoom_anchor_target_" not in cpp or "gestureWorkerLoop" not in cpp:
        raise RuntimeError("Smooth follow worker changes are incomplete.")

    cpp_path.write_text(cpp, encoding="utf-8")
    hpp_path.write_text(hpp, encoding="utf-8")
    print("Applied asynchronous hand inference, state-based zoom-out, and smooth hand-follow tracking.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--project-dir", type=Path, default=Path("project"))
    args = parser.parse_args()
    patch(args.project_dir)
