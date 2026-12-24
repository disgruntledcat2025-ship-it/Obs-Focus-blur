from __future__ import annotations

import argparse
from pathlib import Path


def replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected exactly one match, found {count}")
    return text.replace(old, new, 1)


def replace_function(text: str, start: str, end: str, new: str, label: str) -> str:
    a = text.find(start)
    if a < 0:
        raise RuntimeError(f"{label}: function start not found")
    b = text.find(end, a)
    if b < 0:
        raise RuntimeError(f"{label}: function end not found")
    return text[:a] + new + "\n\n" + text[b:]


def patch(project: Path) -> None:
    cpp_path = project / "src" / "focus_blur_filter.cpp"
    hpp_path = project / "src" / "focus_blur_filter.hpp"

    cpp = cpp_path.read_text(encoding="utf-8-sig")
    hpp = hpp_path.read_text(encoding="utf-8-sig")

    hpp = replace_once(
        hpp,
        "    bool detectOpenPalmLocked(const cv::Mat &bgr);\n",
        "    bool detectOpenPalmLocked(const cv::Mat &bgr, cv::Point2f *handCenter);\n",
        "hand center output parameter",
    )
    hpp = replace_once(
        hpp,
        "    void updateGestureZoomLocked(bool openPalmDetected);\n",
        "    void updateGestureZoomLocked(bool openPalmDetected, const cv::Point2f &handCenter);\n",
        "gesture update hand center parameter",
    )
    hpp = replace_once(
        hpp,
        "    int gesture_missed_frames_ = 0;\n    int zoom_direction_ = 0;\n",
        "    int gesture_missed_frames_ = 0;\n"
        "    cv::Point2f gesture_candidate_center_{-1.0f, -1.0f};\n"
        "    cv::Point2f gesture_zoom_anchor_{0.5f, 0.5f};\n"
        "    int zoom_direction_ = 0;\n",
        "candidate stability and zoom anchor state",
    )

    cpp = replace_once(
        cpp,
        "bool fingerExtended(const float *points, int mcp, int pip, int tip, float scale)",
        "bool fingerExtended(const float *points, int mcp, int pip, int tip, float scale)",
        "finger extension helper anchor",
    )
    cpp = replace_once(
        cpp,
        "    return wristToTip > wristToPip * 1.08f &&\n"
        "           wristToTip > wristToMcp * 1.24f && directionCos < -0.25f;",
        "    return wristToTip > wristToPip * 1.14f &&\n"
        "           wristToTip > wristToMcp * 1.30f && directionCos < -0.40f;",
        "stricter long-finger extension geometry",
    )

    cpp = replace_once(
        cpp,
        "bool FocusBlurFilter::detectOpenPalmLocked(const cv::Mat &bgr)\n{\n"
        "    if (!palm_detector_session_ || !hand_landmark_session_ || bgr.empty())\n"
        "        return false;",
        "bool FocusBlurFilter::detectOpenPalmLocked(const cv::Mat &bgr, cv::Point2f *handCenter)\n{\n"
        "    if (handCenter)\n"
        "        *handCenter = cv::Point2f(0.5f, 0.5f);\n"
        "    if (!palm_detector_session_ || !hand_landmark_session_ || bgr.empty())\n"
        "        return false;",
        "detect hand output location",
    )
    cpp = replace_once(cpp, "    float bestScore = 0.58f;", "    float bestScore = 0.68f;",
                       "increase palm detector confidence")
    cpp = replace_once(cpp, "    if (presence < 0.62f)\n", "    if (presence < 0.76f)\n",
                       "increase landmark presence confidence")

    cpp = replace_once(
        cpp,
        "    const bool thumbExtended = thumbToWrist > thumbIpToWrist * 1.10f &&\n"
        "                               thumbToIndex > thumbIpToIndex * 1.10f &&\n"
        "                               thumbIpToTip > thumbMcpToIp * 0.55f &&\n"
        "                               thumbJointCos < -0.05f;\n\n"
        "    // Exactly five: every long finger and the thumb must be extended.\n"
        "    return indexExtended && middleExtended && ringExtended && pinkyExtended && thumbExtended;",
        "    const bool thumbExtended = thumbToWrist > thumbIpToWrist * 1.15f &&\n"
        "                               thumbToIndex > thumbIpToIndex * 1.15f &&\n"
        "                               thumbIpToTip > thumbMcpToIp * 0.65f &&\n"
        "                               thumbJointCos < -0.15f;\n"
        "    const float palmWidth = landmarkDistance(points, 5, 17, coordinateScale);\n"
        "    const bool fingersSeparated = palmWidth > 1.0f &&\n"
        "        landmarkDistance(points, 8, 12, coordinateScale) > palmWidth * 0.10f &&\n"
        "        landmarkDistance(points, 12, 16, coordinateScale) > palmWidth * 0.10f &&\n"
        "        landmarkDistance(points, 16, 20, coordinateScale) > palmWidth * 0.10f;\n\n"
        "    // Require a deliberate five-finger pose: four straight fingers, an\n"
        "    // extended thumb, and visible gaps between neighbouring fingertips.\n"
        "    const bool fiveFingerPose = indexExtended && middleExtended && ringExtended &&\n"
        "                                pinkyExtended && thumbExtended && fingersSeparated;\n"
        "    if (fiveFingerPose && handCenter) {\n"
        "        handCenter->x = std::clamp(palmCenter.x / static_cast<float>(bgr.cols), 0.0f, 1.0f);\n"
        "        handCenter->y = std::clamp(palmCenter.y / static_cast<float>(bgr.rows), 0.0f, 1.0f);\n"
        "    }\n"
        "    return fiveFingerPose;",
        "strict five-finger pose plus hand anchor",
    )

    update_function = r'''void FocusBlurFilter::updateGestureZoomLocked(bool openPalmDetected, const cv::Point2f &handCenter)
{
    if (!gesture_zoom_enabled_ || !palm_detector_session_ || !hand_landmark_session_) {
        zoom_direction_ = 0;
        gesture_armed_ = false;
        open_palm_active_ = false;
        gesture_clear_frames_ = 0;
        gesture_candidate_frames_ = 0;
        gesture_missed_frames_ = 0;
        gesture_candidate_center_ = cv::Point2f(-1.0f, -1.0f);
        return;
    }

    // Require a neutral interval after startup, before any gesture can trigger.
    if (!gesture_armed_) {
        zoom_direction_ = 0;
        gesture_candidate_frames_ = 0;
        gesture_candidate_center_ = cv::Point2f(-1.0f, -1.0f);
        if (openPalmDetected) {
            gesture_clear_frames_ = 0;
        } else if (++gesture_clear_frames_ >= 4) {
            gesture_armed_ = true;
            gesture_clear_frames_ = 0;
            blog(LOG_INFO, "[FocusBlur] Gesture recognition armed. Hold a stable five-finger pose.");
        }
        return;
    }

    if (openPalmDetected) {
        gesture_missed_frames_ = 0;
        if (!open_palm_active_) {
            // Moving hands and transient landmark guesses must not trigger zoom.
            // The detected palm center must stay within a small region for five
            // consecutive 100 ms inference samples (about half a second).
            if (gesture_candidate_frames_ == 0) {
                gesture_candidate_center_ = handCenter;
                gesture_candidate_frames_ = 1;
            } else {
                const float drift = std::hypot(
                    handCenter.x - gesture_candidate_center_.x,
                    handCenter.y - gesture_candidate_center_.y);
                if (drift > 0.045f) {
                    gesture_candidate_center_ = handCenter;
                    gesture_candidate_frames_ = 1;
                } else {
                    ++gesture_candidate_frames_;
                }
            }

            if (gesture_candidate_frames_ >= 5) {
                open_palm_active_ = true;
                zoom_direction_ = next_zoom_direction_;
                next_zoom_direction_ = -next_zoom_direction_;
                gesture_zoom_anchor_.x = std::clamp(gesture_candidate_center_.x, 0.0f, 1.0f);
                gesture_zoom_anchor_.y = std::clamp(gesture_candidate_center_.y, 0.0f, 1.0f);
                gesture_candidate_frames_ = 0;
                blog(LOG_INFO,
                     "[FocusBlur] Stable five-finger gesture; zoom %s toward (%.2f, %.2f).",
                     zoom_direction_ > 0 ? "in" : "out",
                     gesture_zoom_anchor_.x, gesture_zoom_anchor_.y);
            }
        }
    } else {
        gesture_candidate_frames_ = 0;
        gesture_candidate_center_ = cv::Point2f(-1.0f, -1.0f);
        if (open_palm_active_) {
            if (++gesture_missed_frames_ >= 2) {
                open_palm_active_ = false;
                gesture_missed_frames_ = 0;
                zoom_direction_ = 0;
                blog(LOG_INFO, "[FocusBlur] Five-finger pose released; zoom stopped.");
            }
        }
    }
}'''
    cpp = replace_function(
        cpp,
        "void FocusBlurFilter::updateGestureZoomLocked(",
        "bool FocusBlurFilter::runSegmentationLocked(",
        update_function,
        "stable gesture state machine",
    )

    cpp = replace_once(
        cpp,
        "            const int cropX = std::clamp((processed.cols - cropWidth) / 2, 0, processed.cols - cropWidth);\n"
        "            const int cropY = std::clamp((processed.rows - cropHeight) / 2, 0, processed.rows - cropHeight);",
        "            const float anchorX = std::clamp(gesture_zoom_anchor_.x, 0.0f, 1.0f);\n"
        "            const float anchorY = std::clamp(gesture_zoom_anchor_.y, 0.0f, 1.0f);\n"
        "            const int cropX = std::clamp(\n"
        "                static_cast<int>(std::round(anchorX * processed.cols - cropWidth * 0.5f)),\n"
        "                0, processed.cols - cropWidth);\n"
        "            const int cropY = std::clamp(\n"
        "                static_cast<int>(std::round(anchorY * processed.rows - cropHeight * 0.5f)),\n"
        "                0, processed.rows - cropHeight);",
        "anchor zoom crop around gesture hand location",
    )

    cpp = replace_once(
        cpp,
        "            const bool openPalm = detectOpenPalmLocked(original);\n"
        "            updateGestureZoomLocked(openPalm);",
        "            cv::Point2f handCenter(0.5f, 0.5f);\n"
        "            const bool openPalm = detectOpenPalmLocked(original, &handCenter);\n"
        "            updateGestureZoomLocked(openPalm, handCenter);",
        "pass detected hand position into gesture state",
    )
    cpp = replace_once(
        cpp,
        "            updateGestureZoomLocked(false);",
        "            updateGestureZoomLocked(false, cv::Point2f(0.5f, 0.5f));",
        "handle gesture inference exception",
    )

    if "gesture_zoom_anchor_" not in cpp or "gesture_candidate_center_" not in hpp:
        raise RuntimeError("Gesture anchor/stability state was not added.")
    if "updateGestureZoomLocked(openPalm, handCenter)" not in cpp:
        raise RuntimeError("Hand center is not connected to zoom.")
    if "bestScore = 0.68f" not in cpp or "presence < 0.76f" not in cpp:
        raise RuntimeError("Stricter confidence thresholds are missing.")

    cpp_path.write_text(cpp, encoding="utf-8")
    hpp_path.write_text(hpp, encoding="utf-8")
    print("Applied stricter five-finger confidence, stable-hand dwell, and hand-position anchored zoom.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--project-dir", type=Path, default=Path("project"))
    args = parser.parse_args()
    patch(args.project_dir)
