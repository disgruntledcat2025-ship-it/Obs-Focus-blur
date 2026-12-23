from __future__ import annotations

import argparse
from pathlib import Path


def replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected exactly one match, got {count}")
    return text.replace(old, new, 1)


def patch(project: Path) -> None:
    cpp_path = project / "src" / "focus_blur_filter.cpp"
    hpp_path = project / "src" / "focus_blur_filter.hpp"
    main_path = project / "src" / "plugin-main.cpp"
    ru_path = project / "data" / "locale" / "ru-RU.ini"
    en_path = project / "data" / "locale" / "en-US.ini"
    cpp = cpp_path.read_text(encoding="utf-8-sig")
    hpp = hpp_path.read_text(encoding="utf-8-sig")
    main = main_path.read_text(encoding="utf-8-sig")
    ru = ru_path.read_text(encoding="utf-8-sig")
    en = en_path.read_text(encoding="utf-8-sig")

    # Remove the previous always-on boost tied to person size.
    old_boost = '''            // Additional background blur as the foreground fills the frame.
            // This is an apparent-size estimate, not true depth sensing.
            target += static_cast<float>(near_object_blur_boost_) * t * t;
'''
    cpp = cpp.replace(old_boost, "", 1)

    if "near_object_sensitivity_" not in hpp:
        hpp = replace_once(
            hpp,
            "    int near_object_blur_boost_ = 12;\n",
            "    int near_object_blur_boost_ = 3;\n"
            "    int near_object_sensitivity_ = 55;\n"
            "    float near_object_focus_ = 0.0f;\n"
            "    float mask_motion_level_ = 0.0f;\n"
            "    float motion_level_ = 0.0f;\n",
            "add focus and motion state",
        )

    # New setting keys intentionally reset the old too-high value of 12.
    cpp = replace_once(
        cpp,
        '    motion_blur_reduction_ = static_cast<float>(obs_data_get_double(settings, "motion_blur_reduction"));\n',
        '    motion_blur_reduction_ = static_cast<float>(obs_data_get_double(settings, "motion_blur_reduction_v2"));\n',
        "read versioned motion setting",
    )
    cpp = replace_once(
        cpp,
        '    near_object_blur_boost_ = static_cast<int>(obs_data_get_int(settings, "near_object_blur_boost"));\n',
        '    near_object_blur_boost_ = static_cast<int>(obs_data_get_int(settings, "near_object_blur_boost_v2"));\n'
        '    near_object_sensitivity_ = static_cast<int>(obs_data_get_int(settings, "near_object_sensitivity"));\n',
        "read versioned close-object settings",
    )
    cpp = replace_once(
        cpp,
        '    near_object_blur_boost_ = std::clamp(near_object_blur_boost_, 0, 30);\n',
        '    near_object_blur_boost_ = std::clamp(near_object_blur_boost_, 0, 8);\n'
        '    near_object_sensitivity_ = std::clamp(near_object_sensitivity_, 0, 100);\n',
        "clamp close-object settings",
    )

    # During movement, use more of the newest segmentation mask so its edge
    # follows the head/face instead of trailing behind it.
    old_mask_blend = '''                if (!previous_mask_.empty() && previous_mask_.size() == currentMask.size()) {
                    cv::addWeighted(currentMask, 1.0 - temporal_smoothing_,
                                    previous_mask_, temporal_smoothing_, 0.0, currentMask);
                }
'''
    new_mask_blend = '''                if (!previous_mask_.empty() && previous_mask_.size() == currentMask.size()) {
                    cv::Mat maskDelta;
                    cv::absdiff(currentMask, previous_mask_, maskDelta);
                    const float changedPixels = static_cast<float>(cv::mean(maskDelta)[0]);
                    const float observedMotion = std::clamp((changedPixels - 0.006f) * 28.0f, 0.0f, 1.0f);
                    mask_motion_level_ = std::max(observedMotion, mask_motion_level_ * 0.62f);
                    const float adaptiveSmoothing = temporal_smoothing_ *
                        (1.0f - 0.82f * mask_motion_level_);
                    cv::addWeighted(currentMask, 1.0f - adaptiveSmoothing,
                                    previous_mask_, adaptiveSmoothing, 0.0, currentMask);
                } else {
                    mask_motion_level_ = 0.0f;
                }
'''
    cpp = replace_once(cpp, old_mask_blend, new_mask_blend, "motion-aware mask smoothing")

    old_expansion = '''                if (foreground_expansion_px_ > 0) {
                    const int k = foreground_expansion_px_ * 2 + 1;
                    const cv::Mat expandKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(k, k));
                    cv::dilate(currentMask, currentMask, expandKernel);
                }
'''
    new_expansion = '''                // Slightly widen foreground protection while moving so the
                // mask is less likely to shave off the face.
                const int dynamicExpansion = std::clamp(
                    foreground_expansion_px_ + static_cast<int>(std::round(mask_motion_level_ * 2.0f)),
                    0, 10);
                if (dynamicExpansion > 0) {
                    const int k = dynamicExpansion * 2 + 1;
                    const cv::Mat expandKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(k, k));
                    cv::dilate(currentMask, currentMask, expandKernel);
                }
'''
    cpp = replace_once(cpp, old_expansion, new_expansion, "motion-aware foreground protection")

    # Combine person-centre movement and mask changes. Motion reduces blur to
    # zero according to the slider; it fades down quickly and recovers slowly.
    old_motion = '''        // Reduce the blur briefly while the person is moving quickly, so edges
    // stay visually cleaner during a change of position.
    const float motionFactor = 1.0f - motion_blur_reduction_ * motionAmount;
    if (auto_blur_)
        target = static_cast<float>(min_blur_) + (target - static_cast<float>(min_blur_)) * motionFactor;
    else
        target *= motionFactor;

    smoothed_blur_ = smoothed_blur_ * 0.72f + target * 0.28f;
    return smoothed_blur_;
'''
    new_motion = '''    const float observedMotion = std::max(motionAmount, mask_motion_level_);
    motion_level_ = std::max(observedMotion, motion_level_ * 0.68f);
    const float motionFactor = 1.0f - motion_blur_reduction_ * motion_level_;
    target *= motionFactor;

    // Smooth reduction during movement, slower recovery when the user stops.
    const float response = target < smoothed_blur_ ? 0.40f : 0.14f;
    smoothed_blur_ += (target - smoothed_blur_) * response;
    return smoothed_blur_;
'''
    cpp = replace_once(cpp, old_motion, new_motion, "smooth motion blur response")
    cpp = cpp.replace("bodyLengthsPerSecond / 2.0f", "bodyLengthsPerSecond / 0.95f")
    cpp = cpp.replace(
        "        smoothed_blur_ *= 0.55f;",
        "        motion_level_ *= 0.55f;\n"
        "        near_object_focus_ *= 0.65f;\n"
        "        smoothed_blur_ *= 0.55f;",
    )

    # Detect the autofocus shift from image sharpness: detail in the central
    # non-person area must be markedly sharper than the face region. This only
    # runs at AI inference cadence, not on every video frame.
    old_mask_line = '''    const cv::Mat &mask = previous_mask_;
    const float blurAmount = newSegmentationFrame
        ? calculateAdaptiveBlurLocked(mask, true)
        : smoothed_blur_;
'''
    new_focus_block = '''    const cv::Mat &mask = previous_mask_;
    if (newSegmentationFrame && near_object_blur_boost_ > 0) {
        cv::Mat gray, laplacian, sharpness;
        cv::cvtColor(original, gray, cv::COLOR_BGR2GRAY);
        cv::Laplacian(gray, laplacian, CV_32F, 3);
        cv::absdiff(laplacian, cv::Scalar::all(0), sharpness);

        cv::Mat personBinary, nonPerson;
        cv::compare(mask, 0.35f, personBinary, cv::CMP_GT);
        cv::bitwise_not(personBinary, nonPerson);
        std::vector<cv::Point> personPixels;
        cv::findNonZero(personBinary, personPixels);

        float focusConfidence = 0.0f;
        if (personPixels.size() > 80) {
            const cv::Rect personBounds = cv::boundingRect(personPixels);
            const int faceHeight = std::max(4, static_cast<int>(personBounds.height * 0.36f));
            cv::Rect faceRect(personBounds.x + personBounds.width / 5,
                              personBounds.y,
                              std::max(4, personBounds.width * 3 / 5),
                              faceHeight);
            faceRect &= cv::Rect(0, 0, mask.cols, mask.rows);

            cv::Rect focusRect(static_cast<int>(mask.cols * 0.28f),
                               static_cast<int>(mask.rows * 0.22f),
                               std::max(4, static_cast<int>(mask.cols * 0.44f)),
                               std::max(4, static_cast<int>(mask.rows * 0.66f)));
            focusRect &= cv::Rect(0, 0, mask.cols, mask.rows);

            double faceDetail = 0.0;
            if (faceRect.width > 2 && faceRect.height > 2) {
                cv::Scalar faceMean, faceStd;
                cv::meanStdDev(sharpness(faceRect), faceMean, faceStd, personBinary(faceRect));
                faceDetail = faceMean[0] + 0.35 * faceStd[0];
            }
            double objectDetail = 0.0;
            if (focusRect.width > 2 && focusRect.height > 2) {
                cv::Scalar objectMean, objectStd;
                cv::meanStdDev(sharpness(focusRect), objectMean, objectStd, nonPerson(focusRect));
                objectDetail = objectMean[0] + 0.75 * objectStd[0];
            }

            const float sensitivity = static_cast<float>(near_object_sensitivity_) / 100.0f;
            const float ratioThreshold = 2.05f - sensitivity * 0.75f;
            const float ratio = static_cast<float>(objectDetail / std::max(faceDetail, 2.5));
            const float ratioConfidence = std::clamp((ratio - ratioThreshold) / 0.9f, 0.0f, 1.0f);
            const float detailConfidence = std::clamp((static_cast<float>(objectDetail) - 2.5f) / 7.5f, 0.0f, 1.0f);
            focusConfidence = ratioConfidence * detailConfidence;
        }

        const float focusResponse = focusConfidence > near_object_focus_ ? 0.34f : 0.16f;
        near_object_focus_ += (focusConfidence - near_object_focus_) * focusResponse;
        near_object_focus_ = std::clamp(near_object_focus_, 0.0f, 1.0f);
    }

    float blurAmount = newSegmentationFrame
        ? calculateAdaptiveBlurLocked(mask, true)
        : smoothed_blur_;
    // The new boost is modest and only active during a detected camera-focus shift.
    blurAmount = std::clamp(blurAmount + near_object_blur_boost_ * near_object_focus_, 0.0f, 40.0f);

    cv::Mat compositeMask = mask;
    if (near_object_focus_ > 0.03f) {
        cv::Mat objectProtection = cv::Mat::zeros(mask.size(), CV_32F);
        const cv::Point objectCenter(mask.cols / 2, static_cast<int>(mask.rows * 0.58f));
        const cv::Size objectAxes(std::max(4, static_cast<int>(mask.cols * 0.18f)),
                                  std::max(4, static_cast<int>(mask.rows * 0.22f)));
        cv::ellipse(objectProtection, objectCenter, objectAxes, 0.0, 0.0, 360.0,
                    cv::Scalar(near_object_focus_), cv::FILLED, cv::LINE_AA);
        cv::GaussianBlur(objectProtection, objectProtection, cv::Size(0, 0), 4.0, 4.0);
        cv::max(mask, objectProtection, compositeMask);
    }
'''
    cpp = replace_once(cpp, old_mask_line, new_focus_block, "autofocus-based object focus detection")

    cpp = cpp.replace("        mask.convertTo(grayscale, CV_8U, 255.0);",
                      "        compositeMask.convertTo(grayscale, CV_8U, 255.0);")
    cpp = replace_once(
        cpp,
        "    cv::subtract(cv::Scalar::all(1.0), mask, inverseMask);\n",
        "    cv::subtract(cv::Scalar::all(1.0), compositeMask, inverseMask);\n",
        "blend with protected near-object region",
    )

    main = main.replace(
        'obs_data_set_default_double(settings, "motion_blur_reduction", 0.35);',
        'obs_data_set_default_double(settings, "motion_blur_reduction_v2", 0.70);',
    )
    main = main.replace(
        'obs_data_set_default_int(settings, "near_object_blur_boost", 12);',
        'obs_data_set_default_int(settings, "near_object_blur_boost_v2", 3);\n'
        '    obs_data_set_default_int(settings, "near_object_sensitivity", 55);',
    )
    main = main.replace(
        'obs_properties_add_int_slider(props, "near_object_blur_boost", obs_module_text("FocusBlur.NearObjectBoost"), 0, 30, 1);',
        'obs_properties_add_int_slider(props, "near_object_blur_boost_v2", obs_module_text("FocusBlur.NearObjectBoost"), 0, 8, 1);\n'
        '    obs_properties_add_int_slider(props, "near_object_sensitivity", obs_module_text("FocusBlur.NearObjectSensitivity"), 0, 100, 1);',
    )
    main = main.replace(
        'obs_properties_add_float_slider(props, "motion_blur_reduction", obs_module_text("FocusBlur.MotionReduction"), 0.0, 1.0, 0.01);',
        'obs_properties_add_float_slider(props, "motion_blur_reduction_v2", obs_module_text("FocusBlur.MotionReduction"), 0.0, 1.0, 0.01);',
    )
    main = main.replace(
        'obs_properties_add_int_slider(props, "foreground_expansion_px", obs_module_text("FocusBlur.ForegroundProtection"), 0, 8, 1);',
        'obs_properties_add_int_slider(props, "foreground_expansion_px", obs_module_text("FocusBlur.ForegroundProtection"), 0, 5, 1);',
    )

    ru = ru.replace(
        'FocusBlur.NearObjectBoost="Доп. блюр при приближении к камере"',
        'FocusBlur.NearObjectBoost="Сила доп. блюра при фокусе камеры на предмете"',
    )
    ru_lines = [
        'FocusBlur.NearObjectSensitivity="Чувствительность обнаружения фокуса на предмете"',
        'FocusBlur.MotionReduction="Плавное снижение блюра при движении (0–100%)"',
        'FocusBlur.Info="Дополнительный блюр включается только когда центральная область кадра становится заметно резче лица — например, когда камера фокусируется на предмете, поднесённом близко к объективу. Это оценка по резкости изображения, а не аппаратное измерение расстояния. При движении маска быстрее подстраивается к контуру, а размытие плавно уменьшается."',
    ]
    for line in ru_lines:
        key = line.split("=", 1)[0]
        ru = "\n".join(x for x in ru.split("\n") if not x.startswith(key + "="))
        ru += ("\n" if not ru.endswith("\n") else "") + line

    en = en.replace(
        'FocusBlur.NearObjectBoost="Extra blur when moving close to the camera"',
        'FocusBlur.NearObjectBoost="Extra blur when the camera focuses on an object"',
    )
    en_lines = [
        'FocusBlur.NearObjectSensitivity="Near-object focus detection sensitivity"',
        'FocusBlur.MotionReduction="Smooth blur reduction while moving (0–100%)"',
        'FocusBlur.Info="Extra blur activates only when the central image becomes noticeably sharper than the face, such as when the camera focuses on an object held close to the lens. This estimates focus from image sharpness; it is not hardware depth measurement. During movement the mask adapts faster and blur smoothly decreases."',
    ]
    for line in en_lines:
        key = line.split("=", 1)[0]
        en = "\n".join(x for x in en.split("\n") if not x.startswith(key + "="))
        en += ("\n" if not en.endswith("\n") else "") + line

    if 'obs_data_set_default_double(settings, "motion_blur_reduction_v2", 0.70);' not in main:
        raise RuntimeError("Motion reduction default was not updated.")
    if 'obs_data_set_default_int(settings, "near_object_blur_boost_v2", 3);' not in main:
        raise RuntimeError("Near-object blur default was not updated.")
    if 'obs_data_set_default_int(settings, "near_object_sensitivity", 55);' not in main:
        raise RuntimeError("Near-object sensitivity setting was not added.")
    if 'target += static_cast<float>(near_object_blur_boost_) * t * t;' in cpp:
        raise RuntimeError("Old always-on near-object boost remains in code.")

    cpp_path.write_text(cpp, encoding="utf-8")
    hpp_path.write_text(hpp, encoding="utf-8")
    main_path.write_text(main, encoding="utf-8")
    ru_path.write_text(ru, encoding="utf-8")
    en_path.write_text(en, encoding="utf-8")
    print("Refined focus-gated object blur, foreground object protection, and motion-aware mask/blur smoothing.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--project-dir", type=Path, default=Path("project"))
    args = parser.parse_args()
    patch(args.project_dir)
