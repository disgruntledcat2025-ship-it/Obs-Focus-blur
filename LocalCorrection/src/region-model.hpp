#pragma once
#include <obs.h>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainterPath>
#include <QPointF>
#include <QString>
#include <QVector>
#include <memory>
#include <mutex>
#include <vector>

namespace lc {
constexpr int MaxRegions = 8;
constexpr int MaskWidth = 512;
constexpr int MaskHeight = 288;

struct Anchor {
    QPointF point{0.0, 0.0};
    QPointF inHandle{0.0, 0.0};
    QPointF outHandle{0.0, 0.0};
};

struct Contour {
    QVector<Anchor> anchors;
    bool closed = false;
    bool subtract = false;
};

struct Correction {
    double brightness = 0.0;
    double contrast = 0.0;
    double saturation = 0.0;
    double temperature = 0.0;
    double hue = 0.0;
    double exposure = 0.0;
    double gamma = 0.0;
    double red = 1.0;
    double green = 1.0;
    double blue = 1.0;
    double opacity = 1.0;
    double sharpness = 0.0;
};

struct Region {
    QString id;
    QString name;
    bool enabled = true;
    bool inverted = false;
    double feather = 8.0;
    Correction correction;
    QVector<Contour> contours;
};

struct FilterState {
    mutable std::mutex mutex;
    QString id;
    QString displayName;
    QVector<Region> regions;
    QImage preview;
    uint64_t revision = 1;
    uint64_t lastPreviewNs = 0;
    obs_source_t *filterSource = nullptr;
    ~FilterState();
};

using FilterStatePtr = std::shared_ptr<FilterState>;

QJsonObject regionToJson(const Region &region);
Region regionFromJson(const QJsonObject &object);
QString serializeRegions(const QVector<Region> &regions);
QVector<Region> deserializeRegions(const QString &json);
void registerFilterState(const FilterStatePtr &state);
void unregisterFilterState(const FilterStatePtr &state);
QVector<FilterStatePtr> registeredFilterStates();
void loadStateFromSettings(const FilterStatePtr &state, obs_data_t *settings);
void saveStateToObs(const FilterStatePtr &state);
QPainterPath buildContourPath(const Contour &contour, const QSizeF &canvasSize);
}
