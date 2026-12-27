#include "region-model.hpp"
#include <QJsonDocument>
#include <QBuffer>
#include <QJsonValue>
#include <QUuid>
#include <algorithm>

namespace lc {
namespace {
std::mutex registryMutex;
std::vector<std::weak_ptr<FilterState>> registry;
QString frontendSceneName;

QJsonObject pointToJson(const QPointF &p) {
    return QJsonObject{{"x", p.x()}, {"y", p.y()}};
}
QPointF pointFromJson(const QJsonValue &v) {
    const auto o = v.toObject();
    return QPointF(o.value("x").toDouble(), o.value("y").toDouble());
}
}

FilterState::~FilterState() = default;

QJsonObject regionToJson(const Region &r) {
    QJsonObject o;
    o["id"] = r.id;
    o["name"] = r.name;
    o["enabled"] = r.enabled;
    o["inverted"] = r.inverted;
    o["feather"] = r.feather;
    QJsonObject c;
    c["brightness"] = r.correction.brightness;
    c["contrast"] = r.correction.contrast;
    c["saturation"] = r.correction.saturation;
    c["temperature"] = r.correction.temperature;
    c["hue"] = r.correction.hue;
    c["exposure"] = r.correction.exposure;
    c["gamma"] = r.correction.gamma;
    c["red"] = r.correction.red;
    c["green"] = r.correction.green;
    c["blue"] = r.correction.blue;
    c["opacity"] = r.correction.opacity;
    c["sharpness"] = r.correction.sharpness;
    o["correction"] = c;
    QJsonArray contours;
    for (const auto &contour : r.contours) {
        QJsonObject co;
        co["closed"] = contour.closed;
        co["subtract"] = contour.subtract;
        QJsonArray anchors;
        for (const auto &a : contour.anchors) {
            QJsonObject ao;
            ao["p"] = pointToJson(a.point);
            ao["in"] = pointToJson(a.inHandle);
            ao["out"] = pointToJson(a.outHandle);
            anchors.append(ao);
        }
        co["anchors"] = anchors;
        contours.append(co);
    }
    o["contours"] = contours;
    if (!r.rasterMask.isNull()) {
        QByteArray png;
        QBuffer buffer(&png);
        if (buffer.open(QIODevice::WriteOnly) && r.rasterMask.save(&buffer, "PNG"))
            o["rasterMask"] = QString::fromLatin1(png.toBase64());
    }
    return o;
}

Region regionFromJson(const QJsonObject &o) {
    Region r;
    r.id = o.value("id").toString(QUuid::createUuid().toString(QUuid::WithoutBraces));
    r.name = o.value("name").toString("Область");
    r.enabled = o.value("enabled").toBool(true);
    r.inverted = o.value("inverted").toBool(false);
    r.feather = std::clamp(o.value("feather").toDouble(8.0), 0.0, 48.0);
    const auto c = o.value("correction").toObject();
    r.correction.brightness = c.value("brightness").toDouble(0.0);
    r.correction.contrast = c.value("contrast").toDouble(0.0);
    r.correction.saturation = c.value("saturation").toDouble(0.0);
    r.correction.temperature = c.value("temperature").toDouble(0.0);
    r.correction.hue = c.value("hue").toDouble(0.0);
    r.correction.exposure = c.value("exposure").toDouble(0.0);
    r.correction.gamma = c.value("gamma").toDouble(0.0);
    r.correction.red = c.value("red").toDouble(1.0);
    r.correction.green = c.value("green").toDouble(1.0);
    r.correction.blue = c.value("blue").toDouble(1.0);
    r.correction.opacity = c.value("opacity").toDouble(1.0);
    r.correction.sharpness = c.value("sharpness").toDouble(0.0);
    const QByteArray maskPng = QByteArray::fromBase64(o.value("rasterMask").toString().toLatin1());
    if (!maskPng.isEmpty()) {
        const QImage mask = QImage::fromData(maskPng, "PNG");
        if (!mask.isNull()) r.rasterMask = mask.convertToFormat(QImage::Format_Grayscale8);
    }
    for (const auto &cv : o.value("contours").toArray()) {
        const auto co = cv.toObject();
        Contour contour;
        contour.closed = co.value("closed").toBool(false);
        contour.subtract = co.value("subtract").toBool(false);
        for (const auto &av : co.value("anchors").toArray()) {
            const auto ao = av.toObject();
            Anchor a;
            a.point = pointFromJson(ao.value("p"));
            a.inHandle = pointFromJson(ao.value("in"));
            a.outHandle = pointFromJson(ao.value("out"));
            contour.anchors.append(a);
        }
        r.contours.append(contour);
    }
    return r;
}

QString serializeRegions(const QVector<Region> &regions) {
    QJsonArray a;
    for (const auto &r : regions)
        a.append(regionToJson(r));
    return QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact));
}

QVector<Region> deserializeRegions(const QString &json) {
    QVector<Region> result;
    const auto doc = QJsonDocument::fromJson(json.toUtf8());
    for (const auto &v : doc.array()) {
        if (result.size() >= MaxRegions)
            break;
        result.append(regionFromJson(v.toObject()));
    }
    return result;
}

void registerFilterState(const FilterStatePtr &state) {
    QString scene;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        registry.erase(std::remove_if(registry.begin(), registry.end(),
            [](const auto &p) { return p.expired(); }), registry.end());
        registry.emplace_back(state);
        scene = frontendSceneName;
    }
    if (!scene.isEmpty()) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->activeSceneName = scene;
        const auto it = state->sceneProfiles.constFind(scene);
        if (it != state->sceneProfiles.cend())
            state->regions = it.value();
        else
            state->sceneProfiles.insert(scene, state->regions);
        ++state->revision;
    }
}

void setActiveScene(const QString &sceneName) {
    if (sceneName.isEmpty()) return;
    QVector<FilterStatePtr> states;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        if (frontendSceneName == sceneName) return;
        frontendSceneName = sceneName;
        auto it = registry.begin();
        while (it != registry.end()) {
            if (auto state = it->lock()) {
                states.append(state);
                ++it;
            } else {
                it = registry.erase(it);
            }
        }
    }
    for (const auto &state : states) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->activeSceneName == sceneName) continue;
            if (!state->activeSceneName.isEmpty())
                state->sceneProfiles.insert(state->activeSceneName, state->regions);
            const auto it = state->sceneProfiles.constFind(sceneName);
            if (it != state->sceneProfiles.cend())
                state->regions = it.value();
            else
                state->sceneProfiles.insert(sceneName, state->regions);
            state->activeSceneName = sceneName;
            ++state->revision;
            changed = true;
        }
        if (changed) saveStateToObs(state);
    }
}

void unregisterFilterState(const FilterStatePtr &state) {
    std::lock_guard<std::mutex> lock(registryMutex);
    registry.erase(std::remove_if(registry.begin(), registry.end(),
        [&](const auto &p) {
            auto s = p.lock();
            return !s || s == state;
        }), registry.end());
}

QVector<FilterStatePtr> registeredFilterStates() {
    QVector<FilterStatePtr> out;
    std::lock_guard<std::mutex> lock(registryMutex);
    auto it = registry.begin();
    while (it != registry.end()) {
        if (auto p = it->lock()) {
            out.append(p);
            ++it;
        } else {
            it = registry.erase(it);
        }
    }
    return out;
}

void loadStateFromSettings(const FilterStatePtr &state, obs_data_t *settings) {
    const char *raw = obs_data_get_string(settings, "regions_json");
    const char *profilesRaw = obs_data_get_string(settings, "scene_profiles_json");
    QVector<Region> parsed = deserializeRegions(QString::fromUtf8(raw ? raw : ""));
    QHash<QString, QVector<Region>> profiles;
    const QJsonDocument profilesDoc = QJsonDocument::fromJson(
        QByteArray(profilesRaw ? profilesRaw : "{}"));
    if (profilesDoc.isObject()) {
        const QJsonObject object = profilesDoc.object();
        for (auto it = object.begin(); it != object.end(); ++it) {
            const QByteArray encoded = QJsonDocument(it.value().toArray()).toJson(QJsonDocument::Compact);
            profiles.insert(it.key(), deserializeRegions(QString::fromUtf8(encoded)));
        }
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    state->regions = parsed;
    state->sceneProfiles = profiles;
    ++state->revision;
}

void saveStateToObs(const FilterStatePtr &state) {
    if (!state)
        return;
    QString json;
    QString profilesJson;
    obs_source_t *source = nullptr;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        source = state->filterSource ? obs_source_get_ref(state->filterSource) : nullptr;
        if (!state->activeSceneName.isEmpty())
            state->sceneProfiles.insert(state->activeSceneName, state->regions);
        json = serializeRegions(state->regions);
        QJsonObject profiles;
        for (auto it = state->sceneProfiles.cbegin(); it != state->sceneProfiles.cend(); ++it) {
            const QJsonDocument regionDoc = QJsonDocument::fromJson(serializeRegions(it.value()).toUtf8());
            profiles.insert(it.key(), regionDoc.array());
        }
        profilesJson = QString::fromUtf8(QJsonDocument(profiles).toJson(QJsonDocument::Compact));
    }
    if (!source)
        return;
    obs_data_t *settings = obs_source_get_settings(source);
    if (settings) {
        obs_data_set_string(settings, "regions_json", json.toUtf8().constData());
        obs_data_set_string(settings, "scene_profiles_json", profilesJson.toUtf8().constData());
        obs_source_update(source, settings);
        obs_data_release(settings);
    }
    obs_source_release(source);
}

QPainterPath buildContourPath(const Contour &contour, const QSizeF &size) {
    QPainterPath path;
    if (contour.anchors.isEmpty())
        return path;
    auto scale = [&](const QPointF &p) { return QPointF(p.x() * size.width(), p.y() * size.height()); };
    path.moveTo(scale(contour.anchors.first().point));
    for (int i = 1; i < contour.anchors.size(); ++i) {
        const auto &a = contour.anchors[i - 1];
        const auto &b = contour.anchors[i];
        const QPointF c1 = a.outHandle.isNull() ? a.point : a.outHandle;
        const QPointF c2 = b.inHandle.isNull() ? b.point : b.inHandle;
        path.cubicTo(scale(c1), scale(c2), scale(b.point));
    }
    if (contour.closed && contour.anchors.size() > 2) {
        const auto &a = contour.anchors.last();
        const auto &b = contour.anchors.first();
        const QPointF c1 = a.outHandle.isNull() ? a.point : a.outHandle;
        const QPointF c2 = b.inHandle.isNull() ? b.point : b.inHandle;
        path.cubicTo(scale(c1), scale(c2), scale(b.point));
        path.closeSubpath();
    }
    return path;
}
}
