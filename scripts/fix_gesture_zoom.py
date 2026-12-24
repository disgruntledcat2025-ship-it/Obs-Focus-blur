from __future__ import annotations

import argparse
from pathlib import Path


def replace_once(text: str, old: str, new: str, label: str) -> str:
    count = text.count(old)
    if count != 1:
        raise RuntimeError(f"{label}: expected one match, found {count}")
    return text.replace(old, new, 1)


def patch(project: Path) -> None:
    cpp_path = project / "src" / "focus_blur_filter.cpp"
    hpp_path = project / "src" / "focus_blur_filter.hpp"
    ru_path = project / "data" / "locale" / "ru-RU.ini"
    en_path = project / "data" / "locale" / "en-US.ini"

    cpp = cpp_path.read_text(encoding="utf-8-sig")
    hpp = hpp_path.read_text(encoding="utf-8-sig")
    ru = ru_path.read_text(encoding="utf-8-sig")
    en = en_path.read_text(encoding="utf-8-sig")

    cpp = replace_once(
        cpp,
        "        zoom_level_ = 1.0f;\n        open_palm_active_ = false;\n        zoom_direction_ = 0;",
        "        zoom_level_ = 1.0f;\n"
        "        open_palm_active_ = false;\n"
        "        gesture_armed_ = false;\n"
        "        palm_clear_frames_ = 0;\n"
        "        palm_candidate_frames_ = 0;\n"
        "        palm_missed_frames_ = 0;\n"
        "        zoom_direction_ = 0;\n"
        "        next_zoom_direction_ = 1;",
        "reset gesture state when feature disabled",
    )

    cpp = replace_once(
        cpp,
        "        if (area < frameArea * 0.0010 || area > frameArea * 0.20)\n",
        "        if (area < frameArea * 0.0007 || area > frameArea * 0.35)\n",
        "allow closer/larger hand contours",
    )
    cpp = replace_once(
        cpp,
        "        if (centerY < 0.25f)\n",
        "        if (centerY < 0.28f || centerY > 0.94f)\n",
        "exclude face and bottom-frame noise",
    )
    cpp = replace_once(
        cpp,
        "        const float minDepth = std::max(2.5f, std::min(bounds.width, bounds.height) * 0.035f);",
        "        const float minDepth = std::max(1.7f, std::min(bounds.width, bounds.height) * 0.025f);",
        "make finger valleys work at 640x360",
    )
    cpp = replace_once(
        cpp,
        "        // An open five-finger palm normally creates at least three clear\n"
        "        // valleys between fingers; a fist or a face does not.\n"
        "        if (fingerValleys >= 3 && solidity < 0.90)\n",
        "        // Camera preview and the small AI processing frame soften narrow\n"
        "        // finger gaps. Two stable valleys plus a non-solid contour are\n"
        "        // enough; boot-time neutral arming below prevents false triggers.\n"
        "        if (fingerValleys >= 2 && solidity < 0.96)\n",
        "tolerant open-palm contour test",
    )

    old_state = """void FocusBlurFilter::updateGestureZoomLocked(bool openPalmDetected)
{
    if (!gesture_zoom_enabled_) {
        open_palm_active_ = false;
        palm_candidate_frames_ = 0;
        palm_missed_frames_ = 0;
        zoom_direction_ = 0;
        return;
    }

    if (openPalmDetected) {
        palm_missed_frames_ = 0;
        if (!open_palm_active_) {
            ++palm_candidate_frames_;
            if (palm_candidate_frames_ >= 2) {
                open_palm_active_ = true;
                zoom_direction_ = next_zoom_direction_;
                next_zoom_direction_ = -next_zoom_direction_;
            }
        }
    } else {
        palm_candidate_frames_ = 0;
        if (open_palm_active_) {
            ++palm_missed_frames_;
            if (palm_missed_frames_ >= 2) {
                open_palm_active_ = false;
                palm_missed_frames_ = 0;
                zoom_direction_ = 0;
            }
        }
    }
}"""
    new_state = """void FocusBlurFilter::updateGestureZoomLocked(bool openPalmDetected)
{
    if (!gesture_zoom_enabled_) {
        open_palm_active_ = false;
        gesture_armed_ = false;
        palm_clear_frames_ = 0;
        palm_candidate_frames_ = 0;
        palm_missed_frames_ = 0;
        zoom_direction_ = 0;
        return;
    }

    // Do not accept contours during camera/model startup. First require a
    // short neutral interval with no open palm; this prevents a false positive
    // from immediately zooming the image as soon as the filter is enabled.
    if (!gesture_armed_) {
        open_palm_active_ = false;
        palm_candidate_frames_ = 0;
        palm_missed_frames_ = 0;
        zoom_direction_ = 0;
        if (openPalmDetected) {
            palm_clear_frames_ = 0;
        } else if (++palm_clear_frames_ >= 6) {
            gesture_armed_ = true;
            palm_clear_frames_ = 0;
            blog(LOG_INFO, "[FocusBlur] Gesture zoom armed; show an open palm to zoom in.");
        }
        return;
    }

    if (openPalmDetected) {
        palm_missed_frames_ = 0;
        if (!open_palm_active_) {
            ++palm_candidate_frames_;
            if (palm_candidate_frames_ >= 3) {
                open_palm_active_ = true;
                zoom_direction_ = next_zoom_direction_;
                next_zoom_direction_ = -next_zoom_direction_;
                blog(LOG_INFO, "[FocusBlur] Open-palm gesture accepted; zoom %s.",
                     zoom_direction_ > 0 ? "in" : "out");
            }
        }
    } else {
        palm_candidate_frames_ = 0;
        if (open_palm_active_) {
            ++palm_missed_frames_;
            if (palm_missed_frames_ >= 4) {
                open_palm_active_ = false;
                palm_missed_frames_ = 0;
                zoom_direction_ = 0;
                blog(LOG_INFO, "[FocusBlur] Open palm released; zoom stopped.");
            }
        }
    }
}"""
    cpp = replace_once(cpp, old_state, new_state, "replace gesture state machine")

    hpp = replace_once(
        hpp,
        "    int palm_candidate_frames_ = 0;\n    int palm_missed_frames_ = 0;\n    bool open_palm_active_ = false;",
        "    int palm_candidate_frames_ = 0;\n"
        "    int palm_missed_frames_ = 0;\n"
        "    int palm_clear_frames_ = 0;\n"
        "    bool gesture_armed_ = false;\n"
        "    bool open_palm_active_ = false;",
        "add gesture startup arming state",
    )

    ru = ru.replace(
        'FocusBlur.GestureZoom="Управление зумом открытой ладонью"',
        'FocusBlur.GestureZoom="Управление зумом жестом: открытая ладонь"',
    )
    ru = ru.replace(
        'FocusBlur.GestureZoomSpeed="Скорость зума"',
        'FocusBlur.GestureZoomSpeed="Скорость зума (убери ладонь для остановки)"',
    )
    en = en.replace(
        'FocusBlur.GestureZoom="Open-palm gesture zoom"',
        'FocusBlur.GestureZoom="Open-palm gesture zoom"',
    )

    if "gesture_armed_" not in hpp or "Gesture zoom armed" not in cpp:
        raise RuntimeError("Gesture startup calibration is incomplete.")

    cpp_path.write_text(cpp, encoding="utf-8")
    hpp_path.write_text(hpp, encoding="utf-8")
    ru_path.write_text(ru, encoding="utf-8")
    en_path.write_text(en, encoding="utf-8")
    print("Improved hand contour detection and added neutral startup arming, stable trigger/release, and zoom direction logging.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--project-dir", type=Path, default=Path("project"))
    args = parser.parse_args()
    patch(args.project_dir)
