from __future__ import annotations

import argparse
from pathlib import Path


def rep(text: str, old: str, new: str, label: str) -> str:
    n = text.count(old)
    if n != 1:
        raise RuntimeError(f"{label}: expected exactly one match, got {n}")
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

    cpp = rep(cpp,
        '    far_person_height_ = static_cast<float>(obs_data_get_double(settings, "far_person_height"));',
        '    far_person_height_ = static_cast<float>(obs_data_get_double(settings, "far_person_height_v2"));',
        "read new far-distance threshold")
    cpp = rep(cpp,
        '    motion_blur_reduction_ = static_cast<float>(obs_data_get_double(settings, "motion_blur_reduction_v2"));',
        '    motion_blur_reduction_ = static_cast<float>(obs_data_get_double(settings, "motion_blur_reduction_v4"));',
        "read motion reduction v3")

    old_dist = '''            const float personHeight = static_cast<float>(bounds.height) / static_cast<float>(analysisMask.rows);
            const float t = std::clamp((personHeight - far_person_height_) /
                                       (near_person_height_ - far_person_height_), 0.0f, 1.0f);
            target = t <= 0.025f
                ? 0.0f
                : static_cast<float>(min_blur_) + t * static_cast<float>(max_blur_ - min_blur_);'''
    new_dist = '''            const float personHeight = static_cast<float>(bounds.height) / static_cast<float>(analysisMask.rows);
            const float t = std::clamp((personHeight - far_person_height_) /
                                       (near_person_height_ - far_person_height_), 0.0f, 1.0f);
            const float distanceEase = t * t * (3.0f - 2.0f * t);
            // Below the far threshold there is deliberately no blur.
            target = t <= 0.04f ? 0.0f : static_cast<float>(max_blur_) * distanceEase;'''
    cpp = rep(cpp, old_dist, new_dist, "smooth distance gate")

    old_motion = '''    const float observedMotion = std::max(motionAmount, mask_motion_level_);
    motion_level_ = std::max(observedMotion, motion_level_ * 0.68f);
    const float motionFactor = 1.0f - motion_blur_reduction_ * motion_level_;
    target *= motionFactor;

    // Smooth reduction during movement, slower recovery when the user stops.
    const float response = target < smoothed_blur_ ? 0.40f : 0.14f;
    smoothed_blur_ += (target - smoothed_blur_) * response;'''
    new_motion = '''    const float observedMotion = std::max(motionAmount, mask_motion_level_);
    // Filter short mask fluctuations; only sustained, noticeable movement
    // should affect the blur amount.
    motion_level_ = motion_level_ * 0.82f + observedMotion * 0.18f;
    const float motionT = std::clamp((motion_level_ - 0.18f) / 0.72f, 0.0f, 1.0f);
    const float motionEase = motionT * motionT * (3.0f - 2.0f * motionT);
    const float motionFactor = 1.0f - motion_blur_reduction_ * motionEase;
    target *= motionFactor;

    // Soft reduction during movement, with a slow stable recovery.
    const float response = target < smoothed_blur_ ? 0.18f : 0.09f;
    smoothed_blur_ += (target - smoothed_blur_) * response;'''
    cpp = rep(cpp, old_motion, new_motion, "motion always suppresses blur")
    cpp = rep(cpp, "        smoothed_blur_ *= 0.55f;", "        smoothed_blur_ *= 0.22f;", "fast no-person fade")
    cpp = rep(cpp,
        "                    const float observedMotion = std::clamp((changedPixels - 0.006f) * 28.0f, 0.0f, 1.0f);",
        "                    const float observedMotion = std::clamp((changedPixels - 0.025f) * 8.0f, 0.0f, 1.0f);",
        "motion-mask threshold")

    old_focus_tail = '''            const float ratioConfidence = std::clamp((ratio - ratioThreshold) / 0.9f, 0.0f, 1.0f);
            const float detailConfidence = std::clamp((static_cast<float>(objectDetail) - 2.5f) / 7.5f, 0.0f, 1.0f);
            focusConfidence = ratioConfidence * detailConfidence;'''
    new_focus_tail = '''            const float ratioConfidence = std::clamp((ratio - ratioThreshold) / 0.9f, 0.0f, 1.0f);
            const float detailConfidence = std::clamp((static_cast<float>(objectDetail) - 2.5f) / 7.5f, 0.0f, 1.0f);
            focusConfidence = ratioConfidence * detailConfidence;

            near_object_rect_ = cv::Rect();
            if (focusConfidence > 0.04f) {
                cv::Mat detailEdges, nonPersonEdges;
                const double edgeCutoff = std::max(4.0, objectDetail * 0.48);
                cv::threshold(sharpness(focusRect), detailEdges, edgeCutoff, 255.0, cv::THRESH_BINARY);
                detailEdges.convertTo(detailEdges, CV_8U);
                cv::bitwise_and(detailEdges, nonPerson(focusRect), nonPersonEdges);
                const cv::Mat objectKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5));
                cv::morphologyEx(nonPersonEdges, nonPersonEdges, cv::MORPH_CLOSE, objectKernel);
                std::vector<cv::Point> objectEdgePoints;
                cv::findNonZero(nonPersonEdges, objectEdgePoints);

                cv::Rect detectedRect;
                if (objectEdgePoints.size() >= 8) {
                    cv::Rect localRect = cv::boundingRect(objectEdgePoints);
                    detectedRect = cv::Rect(focusRect.x + localRect.x,
                                            focusRect.y + localRect.y,
                                            localRect.width, localRect.height);
                    const cv::Point center = (detectedRect.tl() + detectedRect.br()) * 0.5;
                    const int maxWidth = std::max(8, static_cast<int>(focusRect.width * 0.58f));
                    const int maxHeight = std::max(8, static_cast<int>(focusRect.height * 0.58f));
                    const int width = std::min(maxWidth, std::max(12, static_cast<int>(detectedRect.width * 1.35f)));
                    const int height = std::min(maxHeight, std::max(12, static_cast<int>(detectedRect.height * 1.35f)));
                    detectedRect = cv::Rect(center.x - width / 2, center.y - height / 2, width, height);
                    detectedRect &= focusRect;
                }
                if (detectedRect.area() < 36) {
                    const int width = std::max(10, static_cast<int>(focusRect.width * 0.30f));
                    const int height = std::max(10, static_cast<int>(focusRect.height * 0.28f));
                    detectedRect = cv::Rect(focusRect.x + (focusRect.width - width) / 2,
                                            focusRect.y + (focusRect.height - height) / 2,
                                            width, height);
                }
                near_object_rect_ = detectedRect & cv::Rect(0, 0, mask.cols, mask.rows);
            }'''
    cpp = rep(cpp, old_focus_tail, new_focus_tail, "derive focused object protection rectangle")

    old_protection = '''    cv::Mat compositeMask = mask;
    if (near_object_focus_ > 0.03f) {
        cv::Mat objectProtection = cv::Mat::zeros(mask.size(), CV_32F);
        const cv::Point objectCenter(mask.cols / 2, static_cast<int>(mask.rows * 0.58f));
        const cv::Size objectAxes(std::max(4, static_cast<int>(mask.cols * 0.18f)),
                                  std::max(4, static_cast<int>(mask.rows * 0.22f)));
        cv::ellipse(objectProtection, objectCenter, objectAxes, 0.0, 0.0, 360.0,
                    cv::Scalar(near_object_focus_), cv::FILLED, cv::LINE_AA);
        cv::GaussianBlur(objectProtection, objectProtection, cv::Size(0, 0), 4.0, 4.0);
        cv::max(mask, objectProtection, compositeMask);
    }'''
    new_protection = '''    cv::Mat compositeMask = mask.clone();
    if (near_object_focus_ > 0.03f && near_object_rect_.area() > 0) {
        cv::Mat objectProtection = cv::Mat::zeros(mask.size(), CV_32F);
        const cv::Rect safeObjectRect = near_object_rect_ & cv::Rect(0, 0, mask.cols, mask.rows);
        // Keep the identified item sharp; apply the pixelated texture only behind it.
        cv::rectangle(objectProtection, safeObjectRect, cv::Scalar(0.92f), cv::FILLED, cv::LINE_AA);
        cv::GaussianBlur(objectProtection, objectProtection, cv::Size(0, 0), 3.0, 3.0);
        cv::max(mask, objectProtection, compositeMask);
    }'''
    cpp = rep(cpp, old_protection, new_protection, "use detected item area instead of fixed ellipse")

    cpp = rep(cpp,
        "    blurAmount = std::clamp(blurAmount + near_object_blur_boost_ * near_object_focus_, 0.0f, 40.0f);\n",
        "",
        "remove global blur increase on focus")

    old_mix = '''    cv::Mat inverseMask;
    cv::subtract(cv::Scalar::all(1.0), compositeMask, inverseMask);
    cv::Mat result;
    cv::blendLinear(original, blurred, mask, inverseMask, result);'''
    new_mix = '''    if (near_object_focus_ > 0.03f && near_object_blur_boost_ > 0) {
        const int blockSize = 6 + near_object_blur_boost_;
        const cv::Size pixelSize(std::max(1, original.cols / blockSize),
                                 std::max(1, original.rows / blockSize));
        cv::Mat tiny, pixelated;
        cv::resize(original, tiny, pixelSize, 0.0, 0.0, cv::INTER_AREA);
        cv::resize(tiny, pixelated, original.size(), 0.0, 0.0, cv::INTER_NEAREST);
        const double pixelMix = std::clamp(0.10 + near_object_blur_boost_ * 0.025, 0.0, 0.32)
                                * near_object_focus_;
        cv::addWeighted(blurred, 1.0 - pixelMix, pixelated, pixelMix, 0.0, blurred);
    }

    cv::Mat inverseMask;
    cv::subtract(cv::Scalar::all(1.0), compositeMask, inverseMask);
    cv::Mat result;
    cv::blendLinear(original, blurred, compositeMask, inverseMask, result);'''
    cpp = rep(cpp, old_mix, new_mix, "pixelated background with sharp object protection")

    main = rep(main,
        '    obs_data_set_default_double(settings, "far_person_height", 0.24);',
        '    obs_data_set_default_double(settings, "far_person_height_v2", 0.34);',
        "far distance default")
    main = rep(main,
        '    obs_data_set_default_double(settings, "motion_blur_reduction_v2", 0.70);',
        '    obs_data_set_default_double(settings, "motion_blur_reduction_v4", 0.35);',
        "motion reduction default")
    main = rep(main,
        '    obs_properties_add_float_slider(props, "far_person_height", obs_module_text("FocusBlur.FarThreshold"), 0.05, 0.85, 0.01);',
        '    obs_properties_add_float_slider(props, "far_person_height_v2", obs_module_text("FocusBlur.FarThreshold"), 0.10, 0.85, 0.01);',
        "far distance setting key")
    main = rep(main,
        '    obs_properties_add_float_slider(props, "motion_blur_reduction_v2", obs_module_text("FocusBlur.MotionReduction"), 0.0, 1.0, 0.01);',
        '    obs_properties_add_float_slider(props, "motion_blur_reduction_v4", obs_module_text("FocusBlur.MotionReduction"), 0.0, 0.65, 0.01);',
        "motion slider key")

    hpp = rep(hpp,
        '    float near_object_focus_ = 0.0f;\n',
        '    float near_object_focus_ = 0.0f;\n    cv::Rect near_object_rect_;\n',
        "near object rectangle member")

    ru = ru.replace('FocusBlur.NearObjectBoost="Сила доп. блюра при фокусе камеры на предмете"',
                    'FocusBlur.NearObjectBoost="Сила лёгкой пикселизации фона при фокусе на предмете"')
    ru = ru.replace('FocusBlur.FarThreshold="Размер человека в кадре для минимального блюра"',
                    'FocusBlur.FarThreshold="Размер человека в кадре, ниже которого блюра нет"')
    ru = ru.replace('FocusBlur.MotionReduction="Плавное снижение блюра при движении (0–100%)"',
                    'FocusBlur.MotionReduction="Насколько сильно блюр плавно снижается при движении"')
    ru = ru.replace('Дополнительный блюр включается только когда центральная область кадра становится заметно резче лица — например, когда камера фокусируется на предмете, поднесённом близко к объективу.',
                    'Лёгкая пикселизация применяется только к фону, когда центральный предмет становится заметно резче лица. Сам предмет защищается отдельной маской. При движении блюр плавно уменьшается, а когда человек далеко — отключается.')
    en = en.replace('FocusBlur.NearObjectBoost="Extra blur when the camera focuses on an object"',
                    'FocusBlur.NearObjectBoost="Light background pixelation when focus shifts to an object"')
    en = en.replace('FocusBlur.FarThreshold="Person frame size for minimum blur"',
                    'FocusBlur.FarThreshold="Person size below which background blur is off"')
    en = en.replace('FocusBlur.MotionReduction="Smooth blur reduction while moving (0–100%)"',
                    'FocusBlur.MotionReduction="How strongly blur fades while moving"')

    if 'cv::blendLinear(original, blurred, compositeMask, inverseMask, result);' not in cpp:
        raise RuntimeError('Final composite must protect both person and focused object.')
    if 'target = t <= 0.04f ? 0.0f' not in cpp:
        raise RuntimeError('Far-distance zero-blur gate missing.')
    if 'motion_blur_reduction_v4' not in main:
        raise RuntimeError('Motion setting v4 missing from UI defaults.')
    if 'blurAmount + near_object_blur_boost_' in cpp:
        raise RuntimeError('Old global focus blur boost remains.')

    cpp_path.write_text(cpp, encoding='utf-8')
    hpp_path.write_text(hpp, encoding='utf-8')
    main_path.write_text(main, encoding='utf-8')
    ru_path.write_text(ru, encoding='utf-8')
    en_path.write_text(en, encoding='utf-8')
    print('Corrected motion suppression, far-distance zero blur, sharp object protection, and subtle pixelated background.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--project-dir', type=Path, default=Path('project'))
    args = parser.parse_args()
    patch(args.project_dir)
