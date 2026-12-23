from __future__ import annotations

import argparse
import re
from pathlib import Path


def replace_once(text: str, pattern: str, replacement: str, label: str, flags: int = 0) -> str:
    updated, count = re.subn(pattern, replacement, text, count=1, flags=flags)
    if count != 1:
        raise RuntimeError(f"Could not patch {label}: expected one match, found {count}")
    return updated


def patch(project: Path) -> None:
    src_path = project / "src" / "focus_blur_filter.cpp"
    header_path = project / "src" / "focus_blur_filter.hpp"
    main_path = project / "src" / "plugin-main.cpp"
    for path in (src_path, header_path, main_path):
        if not path.exists():
            raise FileNotFoundError(path)

    src = src_path.read_text(encoding="utf-8-sig")
    header = header_path.read_text(encoding="utf-8-sig")
    main = main_path.read_text(encoding="utf-8-sig")

    # Do not include dml_provider_factory.h: it drags in a second copy of
    # onnxruntime_c_api.h and produces duplicate C++ declarations.
    src = re.sub(r"^\s*#include\s*<dml_provider_factory\.h>\s*\r?\n", "", src, flags=re.M)
    if "OrtSessionOptionsAppendExecutionProvider_DML" not in src:
        declaration = (
            '\nextern "C" {\n'
            'OrtStatus *ORT_API_CALL OrtSessionOptionsAppendExecutionProvider_DML(\n'
            '    OrtSessionOptions *options, int device_id);\n'
            '}\n'
        )
        src = replace_once(
            src,
            r"(#include\s*<stdexcept>\s*\r?\n)",
            r"\1" + declaration,
            "DirectML C API declaration",
        )

    # Use DirectML for model inference when it is available; retain a safe
    # CPU fallback for systems without a compatible DirectX 12 adapter.
    session_pattern = (
        r"Ort::SessionOptions options;\s*"
        r"options\.SetIntraOpNumThreads\(2\);\s*"
        r"options\.SetInterOpNumThreads\(1\);\s*"
        r"options\.SetGraphOptimizationLevel\(GraphOptimizationLevel::ORT_ENABLE_ALL\);\s*"
        r"session_\s*=\s*std::make_unique<Ort::Session>\(env_,\s*"
        r"std::filesystem::u8path\(path\)\.c_str\(\),\s*options\);"
    )
    session_code = r'''Ort::SessionOptions gpuOptions;
        gpuOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        gpuOptions.DisableMemPattern();
        gpuOptions.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);

        OrtStatus *dmlStatus = OrtSessionOptionsAppendExecutionProvider_DML(gpuOptions, 0);
        std::string dmlError;
        if (dmlStatus) {
            dmlError = Ort::GetApi().GetErrorMessage(dmlStatus);
            Ort::GetApi().ReleaseStatus(dmlStatus);
        } else {
            try {
                session_ = std::make_unique<Ort::Session>(
                    env_, std::filesystem::u8path(path).c_str(), gpuOptions);
            } catch (const std::exception &e) {
                dmlError = e.what();
                session_.reset();
            }
        }

        if (!session_) {
            blog(LOG_WARNING, "[FocusBlur] DirectML GPU unavailable; using CPU fallback: %s",
                 dmlError.empty() ? "provider initialization failed" : dmlError.c_str());
            Ort::SessionOptions cpuOptions;
            cpuOptions.SetIntraOpNumThreads(2);
            cpuOptions.SetInterOpNumThreads(1);
            cpuOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            session_ = std::make_unique<Ort::Session>(
                env_, std::filesystem::u8path(path).c_str(), cpuOptions);
            blog(LOG_INFO, "[FocusBlur] Inference backend: CPU fallback");
        } else {
            blog(LOG_INFO, "[FocusBlur] Inference backend: DirectML GPU");
        }'''
    src = replace_once(src, session_pattern, session_code, "DirectML session setup", flags=re.S)
    src = src.replace(
        "inference_fps_ = std::clamp(inference_fps_, 1, 30);",
        "inference_fps_ = std::clamp(inference_fps_, 1, 15);",
    )
    read_line = '    motion_blur_reduction_ = static_cast<float>(obs_data_get_double(settings, "motion_blur_reduction"));'
    clamp_line = '    motion_blur_reduction_ = std::clamp(motion_blur_reduction_, 0.0f, 1.0f);'
    if read_line not in src:
        raise RuntimeError("Could not find motion_blur_reduction_ settings read in base source.")
    src = src.replace(
        read_line,
        read_line + '\n'
        '    foreground_expansion_px_ = static_cast<int>(obs_data_get_int(settings, "foreground_expansion_px"));\n'
        '    near_object_blur_boost_ = static_cast<int>(obs_data_get_int(settings, "near_object_blur_boost"));',
        1,
    )
    if clamp_line not in src:
        raise RuntimeError("Could not find motion_blur_reduction_ clamp in base source.")
    src = src.replace(
        clamp_line,
        clamp_line + '\n'
        '    foreground_expansion_px_ = std::clamp(foreground_expansion_px_, 0, 8);\n'
        '    near_object_blur_boost_ = std::clamp(near_object_blur_boost_, 0, 30);',
        1,
    )

    old_adaptive = '''            const float t = std::clamp((personHeight - far_person_height_) /
                                       (near_person_height_ - far_person_height_), 0.0f, 1.0f);
            target = static_cast<float>(min_blur_) + t * static_cast<float>(max_blur_ - min_blur_);'''
    new_adaptive = '''            const float t = std::clamp((personHeight - far_person_height_) /
                                       (near_person_height_ - far_person_height_), 0.0f, 1.0f);
            target = t <= 0.025f
                ? 0.0f
                : static_cast<float>(min_blur_) + t * static_cast<float>(max_blur_ - min_blur_);
            // Additional background blur as the foreground fills the frame.
            // This is an apparent-size estimate, not true depth sensing.
            target += static_cast<float>(near_object_blur_boost_) * t * t;'''
    if old_adaptive not in src:
        raise RuntimeError("Could not find adaptive blur calculation in base source.")
    src = src.replace(old_adaptive, new_adaptive, 1)

    no_subject_replacement = r"""    if (!hasSubject && auto_blur_) {
        smoothed_blur_ *= 0.55f;
        if (smoothed_blur_ < 0.25f)
            smoothed_blur_ = 0.0f;
        return smoothed_blur_;
    }

    \1"""
    src = replace_once(
        src,
        r'(    // Reduce the blur briefly while the person is moving quickly, so edges)',
        no_subject_replacement,
        "fade blur when no person is in frame",
    )

    if "foreground_expansion_px_" not in header:
        header = replace_once(
            header,
            r"(float motion_blur_reduction_ = 0\.35f;\s*)",
            r"\1    int foreground_expansion_px_ = 2;\n    int near_object_blur_boost_ = 12;\n",
            "edge protection and near-object blur fields",
        )

    if "frameToBgrScaled" not in header:
        header = replace_once(
            header,
            r"(bool frameToBgr\(const obs_source_frame &frame, cv::Mat &bgr\) const;\s*)",
            r"\1    bool frameToBgrScaled(const obs_source_frame &frame, cv::Mat &bgr, const cv::Size &target) const;\n",
            "scaled frame helper declaration",
        )

    scaled_helper = r'''bool FocusBlurFilter::frameToBgrScaled(const obs_source_frame &frame, cv::Mat &bgr,
                                             const cv::Size &target) const
{
    const int width = static_cast<int>(frame.width);
    const int height = static_cast<int>(frame.height);
    if (target.width < 2 || target.height < 2 || width < 2 || height < 2 || !frame.data[0])
        return false;
    if (target.width >= width && target.height >= height)
        return frameToBgr(frame, bgr);

    try {
        switch (frame.format) {
        case VIDEO_FORMAT_BGRA:
        case VIDEO_FORMAT_BGRX:
        case VIDEO_FORMAT_RGBA: {
            cv::Mat source(height, width, CV_8UC4, frame.data[0], frame.linesize[0]);
            cv::Mat reduced;
            cv::resize(source, reduced, target, 0.0, 0.0, cv::INTER_AREA);
            cv::cvtColor(reduced, bgr,
                         frame.format == VIDEO_FORMAT_RGBA ? cv::COLOR_RGBA2BGR : cv::COLOR_BGRA2BGR);
            return true;
        }
        case VIDEO_FORMAT_NV12: {
            if (!frame.data[1] || (width & 1) || (height & 1) ||
                (target.width & 1) || (target.height & 1))
                return false;
            cv::Mat yPlane(height, width, CV_8UC1, frame.data[0], frame.linesize[0]);
            cv::Mat uvPlane(height / 2, width / 2, CV_8UC2, frame.data[1], frame.linesize[1]);
            cv::Mat reducedY, reducedUv;
            cv::resize(yPlane, reducedY, target, 0.0, 0.0, cv::INTER_AREA);
            cv::resize(uvPlane, reducedUv, cv::Size(target.width / 2, target.height / 2),
                       0.0, 0.0, cv::INTER_AREA);
            cv::cvtColorTwoPlane(reducedY, reducedUv, bgr, cv::COLOR_YUV2BGR_NV12);
            return true;
        }
        case VIDEO_FORMAT_I420: {
            if (!frame.data[1] || !frame.data[2] || (width & 1) || (height & 1) ||
                (target.width & 1) || (target.height & 1))
                return false;
            cv::Mat yPlane(height, width, CV_8UC1, frame.data[0], frame.linesize[0]);
            cv::Mat uPlane(height / 2, width / 2, CV_8UC1, frame.data[1], frame.linesize[1]);
            cv::Mat vPlane(height / 2, width / 2, CV_8UC1, frame.data[2], frame.linesize[2]);
            cv::Mat reducedY, reducedU, reducedV;
            const cv::Size chromaSize(target.width / 2, target.height / 2);
            cv::resize(yPlane, reducedY, target, 0.0, 0.0, cv::INTER_AREA);
            cv::resize(uPlane, reducedU, chromaSize, 0.0, 0.0, cv::INTER_AREA);
            cv::resize(vPlane, reducedV, chromaSize, 0.0, 0.0, cv::INTER_AREA);
            cv::Mat packed(target.height * 3 / 2, target.width, CV_8UC1);
            uint8_t *base = packed.data;
            for (int y = 0; y < target.height; ++y)
                std::memcpy(base + static_cast<size_t>(y) * target.width,
                            reducedY.ptr(y), static_cast<size_t>(target.width));
            uint8_t *u = base + static_cast<size_t>(target.width) * target.height;
            uint8_t *v = u + static_cast<size_t>(target.width / 2) * (target.height / 2);
            for (int y = 0; y < target.height / 2; ++y) {
                std::memcpy(u + static_cast<size_t>(y) * (target.width / 2),
                            reducedU.ptr(y), static_cast<size_t>(target.width / 2));
                std::memcpy(v + static_cast<size_t>(y) * (target.width / 2),
                            reducedV.ptr(y), static_cast<size_t>(target.width / 2));
            }
            cv::cvtColor(packed, bgr, cv::COLOR_YUV2BGR_I420);
            return true;
        }
        default: {
            // Less common packed formats keep the existing conversion path.
            cv::Mat full;
            if (!frameToBgr(frame, full))
                return false;
            cv::resize(full, bgr, target, 0.0, 0.0, cv::INTER_AREA);
            return true;
        }
        }
    } catch (const cv::Exception &) {
        return false;
    }
}

'''
    if "FocusBlurFilter::frameToBgrScaled" not in src:
        src = replace_once(
            src,
            r"bool FocusBlurFilter::bgrToFrame\(",
            scaled_helper + r"bool FocusBlurFilter::bgrToFrame(",
            "scaled frame conversion implementation",
        )

    # Run the whole effect at 640x360 for a 2K camera. The output is restored
    # to the unchanged OBS frame size. Segmentation/edge feathering happen only
    # 8 times per second; the smoothed mask is reused between AI updates.
    process_code = r'''obs_source_frame *FocusBlurFilter::process(obs_source_frame *frame)
{
    if (!frame)
        return frame;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_)
        return frame;

    const int frameWidth = static_cast<int>(frame->width);
    const int frameHeight = static_cast<int>(frame->height);
    if (frameWidth < 2 || frameHeight < 2)
        return frame;

    constexpr int kWorkWidth = 640;
    constexpr int kWorkHeight = 360;
    const double scale = std::min({1.0,
        static_cast<double>(kWorkWidth) / frameWidth,
        static_cast<double>(kWorkHeight) / frameHeight});
    int workWidth = std::max(2, static_cast<int>(std::round(frameWidth * scale)));
    int workHeight = std::max(2, static_cast<int>(std::round(frameHeight * scale)));
    workWidth &= ~1;
    workHeight &= ~1;
    const cv::Size workSize(workWidth, workHeight);

    cv::Mat original;
    if (!frameToBgrScaled(*frame, original, workSize)) {
        if (!logged_unsupported_format_) {
            blog(LOG_WARNING, "[FocusBlur] Could not downsample camera pixel format %d.",
                 static_cast<int>(frame->format));
            logged_unsupported_format_ = true;
        }
        return frame;
    }

    auto writeProcessedFrame = [&](const cv::Mat &processed) {
        if (processed.cols == frameWidth && processed.rows == frameHeight)
            return bgrToFrame(processed, *frame);
        cv::Mat outputBgr;
        cv::resize(processed, outputBgr, cv::Size(frameWidth, frameHeight),
                   0.0, 0.0, cv::INTER_LINEAR);
        return bgrToFrame(outputBgr, *frame);
    };

    const auto now = std::chrono::steady_clock::now();
    const auto inferenceInterval = std::chrono::duration<double>(1.0 / inference_fps_);
    bool newSegmentationFrame = false;
    if (previous_mask_.empty() || now - last_inference_ >= inferenceInterval) {
        cv::Mat currentMask;
        try {
            if (runSegmentationLocked(original, currentMask)) {
                if (!previous_mask_.empty() && previous_mask_.size() == currentMask.size()) {
                    cv::addWeighted(currentMask, 1.0 - temporal_smoothing_,
                                    previous_mask_, temporal_smoothing_, 0.0, currentMask);
                }
                // Close tiny holes in the silhouette and expand the
                // foreground protection mask slightly. This helps preserve
                // fingers, shoulders and loose hair from background blending.
                const cv::Mat closeKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(3, 3));
                cv::morphologyEx(currentMask, currentMask, cv::MORPH_CLOSE, closeKernel);
                if (foreground_expansion_px_ > 0) {
                    const int k = foreground_expansion_px_ * 2 + 1;
                    const cv::Mat expandKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(k, k));
                    cv::dilate(currentMask, currentMask, expandKernel);
                }
                if (edge_softness_ > 0.05f) {
                    const double sigma = std::max<double>(edge_softness_,
                        static_cast<double>(std::min(currentMask.cols, currentMask.rows)) * 0.0015);
                    cv::GaussianBlur(currentMask, currentMask, cv::Size(0, 0),
                                     sigma, sigma, cv::BORDER_REPLICATE);
                }
                previous_mask_ = currentMask;
                last_inference_ = now;
                newSegmentationFrame = true;
            }
        } catch (const std::exception &e) {
            if (!logged_model_error_) {
                blog(LOG_ERROR, "[FocusBlur] Segmentation failed: %s", e.what());
                logged_model_error_ = true;
            }
            return frame;
        }
    }

    if (previous_mask_.empty())
        return frame;

    const cv::Mat &mask = previous_mask_;
    const float blurAmount = newSegmentationFrame
        ? calculateAdaptiveBlurLocked(mask, true)
        : smoothed_blur_;

    if (debug_mask_) {
        cv::Mat grayscale;
        mask.convertTo(grayscale, CV_8U, 255.0);
        cv::cvtColor(grayscale, original, cv::COLOR_GRAY2BGR);
        writeProcessedFrame(original);
        return frame;
    }

    if (blurAmount < 0.5f)
        return frame;

    cv::Mat blurred;
    if (blurAmount <= 8.0f) {
        cv::GaussianBlur(original, blurred, cv::Size(0, 0), blurAmount,
                         blurAmount, cv::BORDER_REPLICATE);
    } else {
        cv::Mat reducedFrame, reducedBlur;
        const cv::Size reducedSize(std::max(2, original.cols / 4),
                                   std::max(2, original.rows / 4));
        cv::resize(original, reducedFrame, reducedSize, 0.0, 0.0, cv::INTER_AREA);
        cv::GaussianBlur(reducedFrame, reducedBlur, cv::Size(0, 0),
                         blurAmount / 4.0f, blurAmount / 4.0f, cv::BORDER_REPLICATE);
        cv::resize(reducedBlur, blurred, original.size(), 0.0, 0.0, cv::INTER_LINEAR);
    }

    cv::Mat inverseMask;
    cv::subtract(cv::Scalar::all(1.0), mask, inverseMask);
    cv::Mat result;
    cv::blendLinear(original, blurred, mask, inverseMask, result);

    if (!writeProcessedFrame(result) && !logged_unsupported_format_) {
        blog(LOG_WARNING, "[FocusBlur] Could not write the processed frame in pixel format %d.",
             static_cast<int>(frame->format));
        logged_unsupported_format_ = true;
    }
    return frame;
}
'''
    src = replace_once(
        src,
        r"obs_source_frame\s*\*FocusBlurFilter::process\(obs_source_frame\s*\*frame\)[\s\S]*\Z",
        process_code,
        "low-load frame processing",
        flags=re.S,
    )

    main = re.sub(
        r'(obs_data_set_default_int\(settings,\s*"inference_fps",\s*)\d+(\);)',
        r'\g<1>8\2',
        main,
        count=1,
    )
    main = main.replace(
        'obs_properties_add_int_slider(props, "inference_fps", obs_module_text("FocusBlur.InferenceFPS"), 1, 30, 1);',
        'obs_properties_add_int_slider(props, "inference_fps", obs_module_text("FocusBlur.InferenceFPS"), 1, 15, 1);',
    )
    main = main.replace(
        'obs_data_set_default_double(settings, "motion_blur_reduction", 0.35);',
        'obs_data_set_default_double(settings, "motion_blur_reduction", 0.35);\n'
        '    obs_data_set_default_int(settings, "foreground_expansion_px", 2);\n'
        '    obs_data_set_default_int(settings, "near_object_blur_boost", 12);',
    )
    main = main.replace(
        'obs_properties_add_float_slider(props, "edge_softness", obs_module_text("FocusBlur.EdgeSoftness"), 0.0, 8.0, 0.1);',
        'obs_properties_add_float_slider(props, "edge_softness", obs_module_text("FocusBlur.EdgeSoftness"), 0.0, 8.0, 0.1);\n'
        '    obs_properties_add_int_slider(props, "foreground_expansion_px", obs_module_text("FocusBlur.ForegroundProtection"), 0, 8, 1);\n'
        '    obs_properties_add_int_slider(props, "near_object_blur_boost", obs_module_text("FocusBlur.NearObjectBoost"), 0, 30, 1);',
    )

    locale_ru = project / "data" / "locale" / "ru-RU.ini"
    locale_en = project / "data" / "locale" / "en-US.ini"
    ru_lines = [
        'FocusBlur.ForegroundProtection="Защита контура (сохранение частей тела)"',
        'FocusBlur.NearObjectBoost="Доп. блюр при приближении к камере"',
        'FocusBlur.Info="Защита контура слегка расширяет AI-маску, чтобы пальцы и волосы реже размывались. Дополнительный блюр усиливается, когда силуэт занимает большую часть кадра. Это оценка по размеру, а не точное измерение глубины предмета."',
    ]
    en_lines = [
        'FocusBlur.ForegroundProtection="Foreground edge protection (preserve body details)"',
        'FocusBlur.NearObjectBoost="Extra blur when moving close to the camera"',
        'FocusBlur.Info="Edge protection slightly expands the AI mask to preserve fingers and hair. Extra blur increases as the foreground occupies more of the frame. This is an apparent-size estimate, not true object depth sensing."',
    ]
    for locale_path, additions in ((locale_ru, ru_lines), (locale_en, en_lines)):
        locale_text = locale_path.read_text(encoding="utf-8-sig")
        for line in additions:
            key = line.split("=", 1)[0]
            if key not in locale_text:
                locale_text += ("\n" if not locale_text.endswith("\n") else "") + line
        locale_path.write_text(locale_text, encoding="utf-8")
    if 'obs_data_set_default_int(settings, "inference_fps", 8);' not in main:
        raise RuntimeError("Could not set inference FPS default to 8.")
    if '\"inference_fps\"' not in main:
        raise RuntimeError("Could not find inference FPS setting.")

    src_path.write_text(src, encoding="utf-8")
    header_path.write_text(header, encoding="utf-8")
    main_path.write_text(main, encoding="utf-8")
    print("Applied DirectML GPU inference, 640x360 processing, 8 FPS AI updates, and cached feathered mask.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--project-dir", type=Path, default=Path("project"))
    args = parser.parse_args()
    patch(args.project_dir)
