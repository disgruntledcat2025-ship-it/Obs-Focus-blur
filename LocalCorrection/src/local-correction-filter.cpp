#include "local-correction-filter.hpp"
#include "region-model.hpp"
#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/platform.h>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QTransform>
#include <QUuid>
#include <array>
#include <algorithm>
#include <cmath>
#include <vector>

namespace lc {
namespace {
struct FilterInstance {
    FilterStatePtr state;
    obs_source_t *context = nullptr;
    gs_effect_t *effect = nullptr;
    std::array<gs_texture_t *, MaxRegions> masks{};
    gs_texture_t *emptyMask = nullptr;
    uint64_t maskRevision = 0;
};

QPainterPath buildRegionPath(const Region &region) {
    QPainterPath combined;
    bool hasPositive = false;
    const QSizeF size(MaskWidth, MaskHeight);
    for (const auto &contour : region.contours) {
        if (!contour.closed || contour.anchors.size() < 3)
            continue;
        QPainterPath part = buildContourPath(contour, size);
        if (contour.subtract) {
            if (hasPositive) combined = combined.subtracted(part);
        } else {
            combined = hasPositive ? combined.united(part) : part;
            hasPositive = true;
        }
    }
    return combined;
}

void blurMask(QImage &image, int radius) {
    radius = std::clamp(radius, 0, 32);
    if (radius <= 0 || image.isNull())
        return;
    const int w = image.width();
    const int h = image.height();
    std::vector<unsigned char> source(size_t(w) * h);
    std::vector<unsigned char> horizontal(size_t(w) * h);
    std::vector<unsigned char> output(size_t(w) * h);
    for (int y = 0; y < h; ++y) {
        const auto *line = image.constScanLine(y);
        for (int x = 0; x < w; ++x)
            source[size_t(y) * w + x] = line[x * 4 + 3];
    }
    const int window = radius * 2 + 1;
    for (int y = 0; y < h; ++y) {
        int sum = 0;
        for (int k = -radius; k <= radius; ++k)
            sum += source[size_t(y) * w + std::clamp(k, 0, w - 1)];
        for (int x = 0; x < w; ++x) {
            horizontal[size_t(y) * w + x] = static_cast<unsigned char>(sum / window);
            const int removeX = std::clamp(x - radius, 0, w - 1);
            const int addX = std::clamp(x + radius + 1, 0, w - 1);
            sum += int(source[size_t(y) * w + addX]) - int(source[size_t(y) * w + removeX]);
        }
    }
    for (int x = 0; x < w; ++x) {
        int sum = 0;
        for (int k = -radius; k <= radius; ++k)
            sum += horizontal[size_t(std::clamp(k, 0, h - 1)) * w + x];
        for (int y = 0; y < h; ++y) {
            output[size_t(y) * w + x] = static_cast<unsigned char>(sum / window);
            const int removeY = std::clamp(y - radius, 0, h - 1);
            const int addY = std::clamp(y + radius + 1, 0, h - 1);
            sum += int(horizontal[size_t(addY) * w + x]) - int(horizontal[size_t(removeY) * w + x]);
        }
    }
    for (int y = 0; y < h; ++y) {
        auto *line = image.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const uchar v = output[size_t(y) * w + x];
            line[x * 4 + 0] = v;
            line[x * 4 + 1] = v;
            line[x * 4 + 2] = v;
            line[x * 4 + 3] = 255;
        }
    }
}

QImage makeMask(const Region &region) {
    QImage image(MaskWidth, MaskHeight, QImage::Format_RGBA8888);
    image.fill(Qt::transparent);

    if (!region.rasterMask.isNull()) {
        const QImage gray = region.rasterMask.scaled(MaskWidth, MaskHeight,
            Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
        for (int y = 0; y < MaskHeight; ++y) {
            auto *dst = image.scanLine(y);
            const auto *src = gray.constScanLine(y);
            for (int x = 0; x < MaskWidth; ++x) {
                dst[x * 4 + 0] = 255;
                dst[x * 4 + 1] = 255;
                dst[x * 4 + 2] = 255;
                dst[x * 4 + 3] = src[x];
            }
        }
    }

    const QPainterPath path = buildRegionPath(region);
    if (!path.isEmpty()) {
        QImage contour(MaskWidth, MaskHeight, QImage::Format_RGBA8888);
        contour.fill(Qt::transparent);
        QPainter painter(&contour);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Qt::white);
        painter.drawPath(path);
        painter.end();
        for (int y = 0; y < MaskHeight; ++y) {
            auto *dst = image.scanLine(y);
            const auto *src = contour.constScanLine(y);
            for (int x = 0; x < MaskWidth; ++x) {
                const uchar a = std::max(dst[x * 4 + 3], src[x * 4 + 3]);
                dst[x * 4 + 0] = 255;
                dst[x * 4 + 1] = 255;
                dst[x * 4 + 2] = 255;
                dst[x * 4 + 3] = a;
            }
        }
    }

    if (region.inverted) {
        for (int y = 0; y < MaskHeight; ++y) {
            auto *line = image.scanLine(y);
            for (int x = 0; x < MaskWidth; ++x)
                line[x * 4 + 3] = uchar(255 - line[x * 4 + 3]);
        }
    }
    blurMask(image, int(std::round(region.feather * 0.55)));
    return image;
}

gs_texture_t *createMaskTexture(const Region *region) {
    QImage image(MaskWidth, MaskHeight, QImage::Format_RGBA8888);
    if (region)
        image = makeMask(*region);
    else
        image.fill(Qt::transparent);
    const uint8_t *planes[1] = { image.constBits() };
    return gs_texture_create(MaskWidth, MaskHeight, GS_RGBA, 1, planes, GS_TEXTURE_DYNAMIC);
}

void destroyMaskTextures(FilterInstance *filter) {
    for (auto &texture : filter->masks) {
        if (texture) {
            gs_texture_destroy(texture);
            texture = nullptr;
        }
    }
    if (filter->emptyMask) {
        gs_texture_destroy(filter->emptyMask);
        filter->emptyMask = nullptr;
    }
}

void updateMaskTextures(FilterInstance *filter, const QVector<Region> &regions, uint64_t revision) {
    if (filter->maskRevision == revision)
        return;
    destroyMaskTextures(filter);
    for (int i = 0; i < MaxRegions; ++i) {
        const Region *region = i < regions.size() && regions[i].enabled ? &regions[i] : nullptr;
        filter->masks[size_t(i)] = createMaskTexture(region);
    }
    filter->maskRevision = revision;
}

void convertPreview(const obs_source_frame *frame, QImage &out) {
    if (!frame || !frame->width || !frame->height || !frame->data[0])
        return;
    const uint32_t w = frame->width;
    const uint32_t h = frame->height;
    const int scale = std::max(1, int(std::ceil(std::max(w / 640.0, h / 360.0))));
    const int dw = int(w / scale);
    const int dh = int(h / scale);
    QImage image(dw, dh, QImage::Format_ARGB32);
    for (int y = 0; y < dh; ++y) {
        auto *dst = reinterpret_cast<QRgb *>(image.scanLine(y));
        const uint32_t sy = std::min(h - 1, uint32_t(y * scale));
        for (int x = 0; x < dw; ++x) {
            const uint32_t sx = std::min(w - 1, uint32_t(x * scale));
            int r = 0, g = 0, b = 0;
            switch (frame->format) {
            case VIDEO_FORMAT_BGRA:
            case VIDEO_FORMAT_BGRX: {
                const auto *p = frame->data[0] + size_t(sy) * frame->linesize[0] + sx * 4;
                b = p[0]; g = p[1]; r = p[2];
                break;
            }
            case VIDEO_FORMAT_RGBA: {
                const auto *p = frame->data[0] + size_t(sy) * frame->linesize[0] + sx * 4;
                r = p[0]; g = p[1]; b = p[2];
                break;
            }
            case VIDEO_FORMAT_BGR3: {
                const auto *p = frame->data[0] + size_t(sy) * frame->linesize[0] + sx * 3;
                b = p[0]; g = p[1]; r = p[2];
                break;
            }
            case VIDEO_FORMAT_YUY2:
            case VIDEO_FORMAT_YVYU:
            case VIDEO_FORMAT_UYVY: {
                const auto *p = frame->data[0] + size_t(sy) * frame->linesize[0] + (sx / 2) * 4;
                int Y = 0, U = 128, V = 128;
                if (frame->format == VIDEO_FORMAT_YUY2) {
                    Y = p[(sx & 1) ? 2 : 0]; U = p[1]; V = p[3];
                } else if (frame->format == VIDEO_FORMAT_YVYU) {
                    Y = p[(sx & 1) ? 2 : 0]; V = p[1]; U = p[3];
                } else {
                    U = p[0]; Y = p[(sx & 1) ? 3 : 1]; V = p[2];
                }
                const int C = frame->full_range ? Y : std::max(0, Y - 16);
                const int D = U - 128;
                const int E = V - 128;
                r = (298 * C + 409 * E + 128) >> 8;
                g = (298 * C - 100 * D - 208 * E + 128) >> 8;
                b = (298 * C + 516 * D + 128) >> 8;
                break;
            }
            case VIDEO_FORMAT_NV12:
            case VIDEO_FORMAT_I420: {
                const int Y = frame->data[0][size_t(sy) * frame->linesize[0] + sx];
                int U = 128, V = 128;
                if (frame->format == VIDEO_FORMAT_NV12 && frame->data[1]) {
                    const auto *uv = frame->data[1] + size_t(sy / 2) * frame->linesize[1] + (sx / 2) * 2;
                    U = uv[0]; V = uv[1];
                } else if (frame->format == VIDEO_FORMAT_I420 && frame->data[1] && frame->data[2]) {
                    U = frame->data[1][size_t(sy / 2) * frame->linesize[1] + sx / 2];
                    V = frame->data[2][size_t(sy / 2) * frame->linesize[2] + sx / 2];
                }
                const int C = frame->full_range ? Y : std::max(0, Y - 16);
                const int D = U - 128;
                const int E = V - 128;
                r = (298 * C + 409 * E + 128) >> 8;
                g = (298 * C - 100 * D - 208 * E + 128) >> 8;
                b = (298 * C + 516 * D + 128) >> 8;
                break;
            }
            case VIDEO_FORMAT_Y800: {
                const int v = frame->data[0][size_t(sy) * frame->linesize[0] + sx];
                r = g = b = v;
                break;
            }
            default:
                out = {};
                return;
            }
            dst[x] = qRgba(std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255), 255);
        }
    }
    out = std::move(image);
}

const char *filterName(void *) {
    return obs_module_text("LocalCorrection.FilterName");
}

void filterDefaults(obs_data_t *settings) {
    obs_data_set_default_string(settings, "regions_json", "[]");
}

obs_properties_t *filterProperties(void *) {
    obs_properties_t *props = obs_properties_create();
    obs_properties_add_text(props, "editor_hint", obs_module_text("LocalCorrection.EditorHint"), OBS_TEXT_INFO);
    return props;
}

void *filterCreate(obs_data_t *settings, obs_source_t *context) {
    auto *filter = new FilterInstance();
    filter->context = context;
    filter->state = std::make_shared<FilterState>();
    filter->state->id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    filter->state->displayName = QString::fromUtf8(obs_source_get_name(context));
    filter->state->filterSource = context;
    loadStateFromSettings(filter->state, settings);

    char *effectPath = obs_module_file("effects/local_correction.effect");
    obs_enter_graphics();
    filter->effect = gs_effect_create_from_file(effectPath, nullptr);
    obs_leave_graphics();
    bfree(effectPath);
    if (!filter->effect) {
        obs_log(LOG_ERROR, "[LocalCorrection] Failed to load GPU effect.");
        delete filter;
        return nullptr;
    }
    registerFilterState(filter->state);
    return filter;
}

void filterUpdate(void *data, obs_data_t *settings) {
    auto *filter = static_cast<FilterInstance *>(data);
    loadStateFromSettings(filter->state, settings);
}

void filterDestroy(void *data) {
    auto *filter = static_cast<FilterInstance *>(data);
    if (!filter)
        return;
    unregisterFilterState(filter->state);
    {
        std::lock_guard<std::mutex> lock(filter->state->mutex);
        filter->state->filterSource = nullptr;
    }
    obs_enter_graphics();
    destroyMaskTextures(filter);
    if (filter->effect)
        gs_effect_destroy(filter->effect);
    obs_leave_graphics();
    delete filter;
}

void setVec4(gs_effect_t *effect, const char *name, const float values[4]) {
    gs_eparam_t *param = gs_effect_get_param_by_name(effect, name);
    if (param)
        gs_effect_set_val(param, values, sizeof(float) * 4);
}

void filterRender(void *data, gs_effect_t *unused) {
    Q_UNUSED(unused);
    auto *filter = static_cast<FilterInstance *>(data);
    if (!filter || !filter->effect) {
        if (filter) obs_source_skip_video_filter(filter->context);
        return;
    }
    QVector<Region> regions;
    uint64_t revision = 0;
    {
        std::lock_guard<std::mutex> lock(filter->state->mutex);
        regions = filter->state->regions;
        revision = filter->state->revision;
    }
    bool hasEffect = false;
    for (const auto &r : regions)
        if (r.enabled && r.correction.opacity > 0.0) { hasEffect = true; break; }
    if (!hasEffect) {
        obs_source_skip_video_filter(filter->context);
        return;
    }
    updateMaskTextures(filter, regions, revision);
    if (!obs_source_process_filter_begin(filter->context, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING))
        return;

    for (int i = 0; i < MaxRegions; ++i) {
        const char *maskName = nullptr;
        const char *aName = nullptr;
        const char *bName = nullptr;
        const char *cName = nullptr;
        static const char *maskNames[MaxRegions] = {"mask0","mask1","mask2","mask3","mask4","mask5","mask6","mask7"};
        static const char *aNames[MaxRegions] = {"adj0a","adj1a","adj2a","adj3a","adj4a","adj5a","adj6a","adj7a"};
        static const char *bNames[MaxRegions] = {"adj0b","adj1b","adj2b","adj3b","adj4b","adj5b","adj6b","adj7b"};
        static const char *cNames[MaxRegions] = {"adj0c","adj1c","adj2c","adj3c","adj4c","adj5c","adj6c","adj7c"};
        maskName = maskNames[i]; aName = aNames[i]; bName = bNames[i]; cName = cNames[i];
        gs_eparam_t *maskParam = gs_effect_get_param_by_name(filter->effect, maskName);
        if (maskParam && filter->masks[size_t(i)])
            gs_effect_set_texture(maskParam, filter->masks[size_t(i)]);
        Correction c;
        if (i < regions.size())
            c = regions[i].correction;
        const float a[4] = {float(c.brightness), float(c.contrast), float(c.saturation), float(c.opacity)};
        const float b[4] = {float(c.temperature), float(c.hue), float(c.exposure), float(c.gamma)};
        const float cc[4] = {float(c.red), float(c.green), float(c.blue), float(c.sharpness)};
        setVec4(filter->effect, aName, a);
        setVec4(filter->effect, bName, b);
        setVec4(filter->effect, cName, cc);
    }
    obs_source_process_filter_end(filter->context, filter->effect, 0, 0);
}

struct obs_source_frame *filterVideo(void *data, struct obs_source_frame *frame) {
    auto *filter = static_cast<FilterInstance *>(data);
    if (!filter || !frame)
        return frame;
    bool shouldCopy = false;
    {
        std::lock_guard<std::mutex> lock(filter->state->mutex);
        if (frame->timestamp >= filter->state->lastPreviewNs + 200000000ULL) {
            filter->state->lastPreviewNs = frame->timestamp;
            shouldCopy = true;
        }
    }
    if (shouldCopy) {
        QImage preview;
        convertPreview(frame, preview);
        if (!preview.isNull()) {
            std::lock_guard<std::mutex> lock(filter->state->mutex);
            filter->state->preview = std::move(preview);
        }
    }
    return frame;
}

} // namespace

void registerLocalCorrectionFilter() {
    static obs_source_info info{};
    info.id = "local_correction_filter";
    info.type = OBS_SOURCE_TYPE_FILTER;
    info.output_flags = OBS_SOURCE_VIDEO;
    info.get_name = filterName;
    info.create = filterCreate;
    info.destroy = filterDestroy;
    info.get_defaults = filterDefaults;
    info.get_properties = filterProperties;
    info.update = filterUpdate;
    info.video_render = filterRender;
    info.filter_video = filterVideo;
    obs_register_source(&info);
}
}
