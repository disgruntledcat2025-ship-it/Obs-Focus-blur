import argparse
from pathlib import Path

def once(s, old, new, label):
    n=s.count(old)
    if n != 1:
        raise RuntimeError(f"{label}: expected one match, found {n}")
    return s.replace(old,new,1)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--project-dir",required=True,type=Path)
    root=p.parse_args().project_dir
    cpp=root/"src/focus_blur_filter.cpp"
    hpp=root/"src/focus_blur_filter.hpp"
    s=cpp.read_text(encoding="utf-8")

    s=once(s,"bool FocusBlurFilter::detectOpenPalmLocked(const cv::Mat &bgr)",
        "bool FocusBlurFilter::detectOpenPalmLocked(const cv::Mat &bgr, cv::Point2f *handCenter)","detector signature")
    s=once(s,"float bestScore = 0.58f;","float bestScore = 0.72f;","palm confidence")
    s=once(s,"if (presence < 0.62f)","if (presence < 0.80f)","landmark presence")
    s=once(s,"return wristToTip > wristToPip * 1.08f &&\n           wristToTip > wristToMcp * 1.24f && directionCos < -0.25f;",
        "return wristToTip > wristToPip * 1.18f &&\n           wristToTip > wristToMcp * 1.36f && directionCos < -0.48f;","finger extension")
    s=once(s,"const bool thumbExtended = thumbToWrist > thumbIpToWrist * 1.10f &&\n                               thumbToIndex > thumbIpToIndex * 1.10f &&\n                               thumbIpToTip > thumbMcpToIp * 0.55f &&\n                               thumbJointCos < -0.05f;",
        "const bool thumbExtended = thumbToWrist > thumbIpToWrist * 1.18f &&\n                               thumbToIndex > thumbIpToIndex * 1.18f &&\n                               thumbIpToTip > thumbMcpToIp * 0.72f &&\n                               thumbJointCos < -0.20f;","thumb extension")

    old="""    // Exactly five: every long finger and the thumb must be extended.
    return indexExtended && middleExtended && ringExtended && pinkyExtended && thumbExtended;
}"""
    new="""    // Require clearly separated fingertips; a relaxed or partially folded hand must not count.
    const float palmWidth = landmarkDistance(points, 5, 17, coordinateScale);
    const bool fingersSpread = palmWidth > 1.0f &&
        landmarkDistance(points, 8, 12, coordinateScale) > palmWidth * 0.12f &&
        landmarkDistance(points, 12, 16, coordinateScale) > palmWidth * 0.12f &&
        landmarkDistance(points, 16, 20, coordinateScale) > palmWidth * 0.12f;
    const bool thumbSpread = palmWidth > 1.0f &&
        landmarkDistance(points, 4, 8, coordinateScale) > palmWidth * 0.30f;

    // Reject a hand resting flat on a desk: the palm plane must face the camera.
    const float v1x = (points[5 * 3] - points[0 * 3]) * coordinateScale;
    const float v1y = (points[5 * 3 + 1] - points[0 * 3 + 1]) * coordinateScale;
    const float v1z = (points[5 * 3 + 2] - points[0 * 3 + 2]) * coordinateScale;
    const float v2x = (points[17 * 3] - points[0 * 3]) * coordinateScale;
    const float v2y = (points[17 * 3 + 1] - points[0 * 3 + 1]) * coordinateScale;
    const float v2z = (points[17 * 3 + 2] - points[0 * 3 + 2]) * coordinateScale;
    const float normalX = v1y * v2z - v1z * v2y;
    const float normalY = v1z * v2x - v1x * v2z;
    const float normalZ = v1x * v2y - v1y * v2x;
    const float normalLength = std::sqrt(normalX * normalX + normalY * normalY + normalZ * normalZ);
    const bool palmFacesCamera = normalLength > 0.001f &&
        std::abs(normalZ) / normalLength > 0.55f;

    const bool fiveFingerPose = indexExtended && middleExtended && ringExtended &&
        pinkyExtended && thumbExtended && fingersSpread && thumbSpread && palmFacesCamera;
    if (!fiveFingerPose)
        return false;

    if (handCenter) {
        handCenter->x = std::clamp(palmCenter.x / static_cast<float>(bgr.cols), 0.0f, 1.0f);
        handCenter->y = std::clamp(palmCenter.y / static_cast<float>(bgr.rows), 0.0f, 1.0f);
    }
    return true;
}"""
    s=once(s,old,new,"strict five-finger geometry")
    s=once(s,"void FocusBlurFilter::updateGestureZoomLocked(bool openPalmDetected)",
        "void FocusBlurFilter::updateGestureZoomLocked(bool openPalmDetected, const cv::Point2f &handCenter)","state-machine signature")
    s=once(s,"        gesture_candidate_frames_ = 0;\n        gesture_missed_frames_ = 0;\n        return;\n    }",
        "        gesture_candidate_frames_ = 0;\n        gesture_candidate_center_valid_ = false;\n        gesture_missed_frames_ = 0;\n        return;\n    }","disabled state reset")

    old="""    if (openPalmDetected) {
        gesture_missed_frames_ = 0;
        if (!open_palm_active_) {
            ++gesture_candidate_frames_;
            if (gesture_candidate_frames_ >= 3) {
                open_palm_active_ = true;
                zoom_direction_ = next_zoom_direction_;
                next_zoom_direction_ = -next_zoom_direction_;
                blog(LOG_INFO, "[FocusBlur] Five-finger palm recognized; zoom %s.",
                     zoom_direction_ > 0 ? "in" : "out");
            }
        }
    } else {
        gesture_candidate_frames_ = 0;
        if (open_palm_active_) {
            if (++gesture_missed_frames_ >= 2) {
                open_palm_active_ = false;
                gesture_missed_frames_ = 0;
                zoom_direction_ = 0;
                blog(LOG_INFO, "[FocusBlur] Palm released; zoom stopped.");
            }
        }
    }"""
    new="""    if (openPalmDetected) {
        gesture_missed_frames_ = 0;
        if (!open_palm_active_) {
            // Require the hand to stay almost in place while the five-finger pose
            // is held. Ordinary movement continually restarts this confirmation.
            if (!gesture_candidate_center_valid_) {
                gesture_candidate_center_ = handCenter;
                gesture_candidate_center_valid_ = true;
                gesture_candidate_frames_ = 1;
            } else {
                const float drift = std::hypot(handCenter.x - gesture_candidate_center_.x,
                                               handCenter.y - gesture_candidate_center_.y);
                if (drift > 0.030f) {
                    gesture_candidate_center_ = handCenter;
                    gesture_candidate_frames_ = 1;
                } else {
                    ++gesture_candidate_frames_;
                }
            }

            // 7 samples at 10 Hz = about 0.7 seconds of a deliberate, stable gesture.
            if (gesture_candidate_frames_ >= 7) {
                open_palm_active_ = true;
                gesture_candidate_center_valid_ = false;
                zoom_direction_ = next_zoom_direction_;
                next_zoom_direction_ = -next_zoom_direction_;
                blog(LOG_INFO, "[FocusBlur] Stable five-finger palm recognized; zoom %s.",
                     zoom_direction_ > 0 ? "in" : "out");
            }
        }
    } else {
        gesture_candidate_frames_ = 0;
        gesture_candidate_center_valid_ = false;
        if (open_palm_active_) {
            if (++gesture_missed_frames_ >= 2) {
                open_palm_active_ = false;
                gesture_missed_frames_ = 0;
                zoom_direction_ = 0;
                blog(LOG_INFO, "[FocusBlur] Palm released; zoom stopped.");
            }
        }
    }"""
    s=once(s,old,new,"stable gesture state machine")
    s=once(s,"        try {\n            const bool openPalm = detectOpenPalmLocked(original);\n            updateGestureZoomLocked(openPalm);\n        } catch (const std::exception &e) {",
        "        try {\n            cv::Point2f handCenter(-1.0f, -1.0f);\n            const bool openPalm = detectOpenPalmLocked(original, &handCenter);\n            updateGestureZoomLocked(openPalm, handCenter);\n        } catch (const std::exception &e) {","inference call")
    s=once(s,"            updateGestureZoomLocked(false);",
        "            updateGestureZoomLocked(false, cv::Point2f(-1.0f, -1.0f));","error fallback")
    cpp.write_text(s,encoding="utf-8",newline="\n")

    h=hpp.read_text(encoding="utf-8")
    h=once(h,"    bool detectOpenPalmLocked(const cv::Mat &bgr);",
        "    bool detectOpenPalmLocked(const cv::Mat &bgr, cv::Point2f *handCenter);","header detector")
    h=once(h,"    void updateGestureZoomLocked(bool openPalmDetected);",
        "    void updateGestureZoomLocked(bool openPalmDetected, const cv::Point2f &handCenter);","header state machine")
    h=once(h,"    int gesture_candidate_frames_ = 0;",
        "    int gesture_candidate_frames_ = 0;\n    cv::Point2f gesture_candidate_center_{-1.0f, -1.0f};\n    bool gesture_candidate_center_valid_ = false;","candidate center fields")
    hpp.write_text(h,encoding="utf-8",newline="\n")

    for locale, old_line, new_line in [
        ("ru-RU.ini",'FocusBlur.GestureZoom="Зум только жестом «Пять» (все 5 пальцев раскрыты)"',
         'FocusBlur.GestureZoom="Зум только жестом «Пять» (ладонь к камере, неподвижно 0,7 с)"'),
        ("en-US.ini",'FocusBlur.GestureZoom="Open-palm gesture zoom (five fingers)"',
         'FocusBlur.GestureZoom="Zoom only with a steady, camera-facing five-finger palm"')]:
        lp=root/"data"/"locale"/locale
        t=lp.read_text(encoding="utf-8")
        t=once(t,old_line,new_line,f"{locale} gesture description")
        lp.write_text(t,encoding="utf-8",newline="\n")

    print("Applied stricter five-finger-only gesture recognition.")
    print("Palm confidence >= 0.72; landmark presence >= 0.80.")
    print("Five fingers extended and spread; palm faces camera.")
    print("Hand position stable for seven 10 Hz samples (~0.7 seconds).")

if __name__=="__main__":
    main()
