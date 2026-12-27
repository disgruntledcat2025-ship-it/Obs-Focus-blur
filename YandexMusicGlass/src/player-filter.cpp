#include "player-filter.hpp"
#include "audio-meter.hpp"

#include <obs.h>
#include <obs-interaction.h>
#include <graphics/graphics.h>
#include <graphics/effect.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/base.h>

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QString>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <utility>
#include <unordered_set>
#include <memory>

namespace ymgp {
namespace {
using namespace std::chrono_literals;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;

constexpr int kLogicalImageWidth = 1200;
constexpr int kLogicalImageHeight = 820;
constexpr int kImageWidth = kLogicalImageWidth;
constexpr int kImageHeight = kLogicalImageHeight;
constexpr int kLogicalWaveWidth = 1044;
constexpr int kLogicalWaveHeight = 116;
constexpr int kWaveWidth = kLogicalWaveWidth;
constexpr int kWaveHeight = kLogicalWaveHeight;

enum class PlayerCommand {
    Previous,
    Toggle,
    Next,
    Play,
    Pause
};

struct PlayerState {
    QString title;
    QString artist;
    QString album;
    QString sourceId;
    QImage cover;
    double position = 0.0;
    double duration = 0.0;
    bool playing = false;
};

struct FilterData {
    obs_source_t *source = nullptr;
    obs_source_t *backgroundScene = nullptr;
    gs_texrender_t *backgroundRender = nullptr;
    bool recursionWarned = false;
    bool renderWarningLogged = false;

    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    std::atomic<bool> stopping{false};
    std::deque<PlayerCommand> commands;

    PlayerState state;
    std::unique_ptr<AudioMeter> audioMeter;
    QImage overlay;
    uint64_t overlayRevision = 1;
    bool targetVisible = false;

    std::string selectedSessionId;
    std::vector<std::pair<std::string, std::string>> discoveredSessions;
    uint64_t sessionListRevision = 0;
    bool refreshSessionsRequested = false;

    int xPercent = 5;
    int yPercent = 5;
    int widthPercent = 50;
    int blurStrength = 82;
    int fadeMs = 360;

    int hoveredButton = -1;
    int pressedButton = -1;
    uint32_t frameWidth = 1920;
    uint32_t frameHeight = 1080;

    gs_texture_t *widgetTexture = nullptr;
    uint32_t widgetTextureWidth = 0;
    uint32_t widgetTextureHeight = 0;
    gs_texture_t *waveTexture = nullptr;
    uint32_t waveTextureWidth = 0;
    uint32_t waveTextureHeight = 0;
    std::chrono::steady_clock::time_point lastWaveTextureUpdate{};
    uint64_t uploadedRevision = 0;
    float opacity = 0.0f;
    std::chrono::steady_clock::time_point lastOpacityUpdate =
        std::chrono::steady_clock::now();
};

gs_effect_t *g_effect = nullptr;

QString formatTime(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    const int total = static_cast<int>(seconds);
    return QStringLiteral("%1:%2")
        .arg(total / 60)
        .arg(total % 60, 2, 10, QLatin1Char('0'));
}

QImage cropSquare(const QImage &source, int size)
{
    if (source.isNull())
        return {};
    const QImage scaled = source.scaled(size, size, Qt::KeepAspectRatioByExpanding,
                                         Qt::SmoothTransformation);
    const int left = std::max(0, (scaled.width() - size) / 2);
    const int top = std::max(0, (scaled.height() - size) / 2);
    return scaled.copy(left, top, size, size).convertToFormat(QImage::Format_RGBA8888);
}

void drawPrevious(QPainter &p, const QPointF &center)
{
    QPainterPath triangle;
    triangle.moveTo(center.x() + 15, center.y() - 19);
    triangle.lineTo(center.x() - 10, center.y());
    triangle.lineTo(center.x() + 15, center.y() + 19);
    triangle.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 245));
    p.drawRoundedRect(QRectF(center.x() - 22, center.y() - 19, 6, 38), 2, 2);
    p.drawPath(triangle);
}

void drawNext(QPainter &p, const QPointF &center)
{
    QPainterPath triangle;
    triangle.moveTo(center.x() - 15, center.y() - 19);
    triangle.lineTo(center.x() + 10, center.y());
    triangle.lineTo(center.x() - 15, center.y() + 19);
    triangle.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 245));
    p.drawRoundedRect(QRectF(center.x() + 16, center.y() - 19, 6, 38), 2, 2);
    p.drawPath(triangle);
}

void drawPause(QPainter &p, const QPointF &center)
{
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 248));
    p.drawRoundedRect(QRectF(center.x() - 15, center.y() - 21, 10, 42), 3, 3);
    p.drawRoundedRect(QRectF(center.x() + 5, center.y() - 21, 10, 42), 3, 3);
}

QImage drawPlayerCard(const PlayerState &state, int hoverButton,
                      uint32_t targetWidth, uint32_t targetHeight)
{
    targetWidth = std::max<uint32_t>(1, targetWidth);
    targetHeight = std::max<uint32_t>(1, targetHeight);

    QImage image(static_cast<int>(targetWidth), static_cast<int>(targetHeight),
                 QImage::Format_RGBA8888);
    image.fill(Qt::transparent);

    QPainter p(&image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing |
                     QPainter::SmoothPixmapTransform, true);
    // Rasterize paths and glyphs directly at the final OBS source dimensions.
    const double scaleX = static_cast<double>(targetWidth) / kLogicalImageWidth;
    const double scaleY = static_cast<double>(targetHeight) / kLogicalImageHeight;
    p.scale(scaleX, scaleY);

    // Layered translucent glass: cool neutral tint, soft reflections and a fine
    // refractive edge instead of an opaque blue panel.
    const QRectF plateRect(24, 24, 1152, 772);
    QPainterPath platePath;
    platePath.addRoundedRect(plateRect, 72, 72);

    QPainterPath shadowPath;
    shadowPath.addRoundedRect(plateRect.translated(0, 9), 74, 74);
    p.fillPath(shadowPath, QColor(2, 8, 22, 34));

    QLinearGradient glassBase(plateRect.topLeft(), plateRect.bottomRight());
    glassBase.setColorAt(0.00, QColor(246, 251, 255, 82));
    glassBase.setColorAt(0.20, QColor(219, 234, 250, 54));
    glassBase.setColorAt(0.58, QColor(151, 177, 207, 36));
    glassBase.setColorAt(1.00, QColor(226, 239, 252, 61));
    p.fillPath(platePath, glassBase);

    QRadialGradient upperLight(QPointF(300, 60), 720);
    upperLight.setColorAt(0.00, QColor(255, 255, 255, 88));
    upperLight.setColorAt(0.36, QColor(239, 248, 255, 30));
    upperLight.setColorAt(1.00, QColor(255, 255, 255, 0));
    p.fillPath(platePath, upperLight);

    QRadialGradient lowerRefraction(QPointF(1030, 740), 520);
    lowerRefraction.setColorAt(0.00, QColor(172, 216, 255, 55));
    lowerRefraction.setColorAt(1.00, QColor(172, 216, 255, 0));
    p.fillPath(platePath, lowerRefraction);

    QPainterPath innerPath;
    innerPath.addRoundedRect(plateRect.adjusted(3, 3, -3, -3), 68, 68);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(255, 255, 255, 148), 2.0));
    p.drawPath(platePath);
    p.setPen(QPen(QColor(255, 255, 255, 48), 1.0));
    p.drawPath(innerPath);

    // A broad curved reflection gives the top edge the soft liquid-glass sheen.
    QPainterPath reflection;
    reflection.moveTo(105, 42);
    reflection.cubicTo(260, 8, 540, 30, 740, 46);
    reflection.cubicTo(920, 61, 1040, 55, 1090, 74);
    QLinearGradient reflectionGradient(105, 24, 1090, 90);
    reflectionGradient.setColorAt(0.0, QColor(255, 255, 255, 0));
    reflectionGradient.setColorAt(0.22, QColor(255, 255, 255, 105));
    reflectionGradient.setColorAt(0.58, QColor(255, 255, 255, 38));
    reflectionGradient.setColorAt(1.0, QColor(255, 255, 255, 0));
    p.setPen(QPen(QBrush(reflectionGradient), 3.0, Qt::SolidLine, Qt::RoundCap));
    p.drawPath(reflection);

    // The visualizer sits in its own shallow glass capsule; the animated bars
    // are composited by the GPU shader from the live Windows output meter.
    const QRectF waveCapsule(78, 380, 1044, 116);
    QPainterPath wavePath;
    wavePath.addRoundedRect(waveCapsule, 39, 39);
    QLinearGradient waveGlass(waveCapsule.topLeft(), waveCapsule.bottomLeft());
    waveGlass.setColorAt(0.0, QColor(255, 255, 255, 22));
    waveGlass.setColorAt(0.5, QColor(228, 241, 255, 12));
    waveGlass.setColorAt(1.0, QColor(255, 255, 255, 24));
    p.fillPath(wavePath, waveGlass);
    p.setPen(QPen(QColor(255, 255, 255, 42), 1.2));
    p.setBrush(Qt::NoBrush);
    p.drawPath(wavePath);
    p.setPen(QPen(QColor(255, 255, 255, 28), 1.0));
    p.drawLine(QPointF(112, 438), QPointF(1088, 438));

    const QRectF coverRect(82, 104, 248, 248);
    const int coverPixelSize = std::max(1, static_cast<int>(std::lround(248.0 * scaleX)));
    const QImage cover = cropSquare(state.cover, coverPixelSize);
    QPainterPath coverPath;
    coverPath.addRoundedRect(coverRect, 39, 39);
    p.save();
    p.setClipPath(coverPath);
    if (!cover.isNull()) {
        p.drawImage(coverRect, cover);
        QLinearGradient coverSheen(coverRect.topLeft(), coverRect.bottomLeft());
        coverSheen.setColorAt(0.0, QColor(255, 255, 255, 42));
        coverSheen.setColorAt(0.42, QColor(255, 255, 255, 0));
        coverSheen.setColorAt(1.0, QColor(3, 12, 24, 48));
        p.fillRect(coverRect, coverSheen);
    } else {
        QLinearGradient placeholder(coverRect.topLeft(), coverRect.bottomRight());
        placeholder.setColorAt(0.0, QColor(190, 218, 247, 205));
        placeholder.setColorAt(1.0, QColor(86, 126, 173, 165));
        p.fillRect(coverRect, placeholder);
        p.setPen(QColor(255, 255, 255, 235));
        QFont noteFont(QStringLiteral("Segoe UI Symbol"), 88, QFont::DemiBold);
        p.setFont(noteFont);
        p.drawText(coverRect, Qt::AlignCenter, QString::fromUtf8("♫"));
    }
    p.restore();

    p.setPen(QPen(QColor(255, 255, 255, 175), 2.0));
    p.setBrush(Qt::NoBrush);
    p.drawPath(coverPath);
    p.setPen(QPen(QColor(255, 255, 255, 42), 1.0));
    p.drawRoundedRect(coverRect.adjusted(3, 3, -3, -3), 36, 36);

    const QString title = state.title.trimmed().isEmpty()
        ? (state.playing ? QStringLiteral("Яндекс Музыка")
                         : QStringLiteral("Ожидание Яндекс Музыки"))
        : state.title;
    const QString artist = state.artist.trimmed().isEmpty()
        ? (state.playing ? QStringLiteral("Получаем информацию о треке")
                         : QStringLiteral("Запусти воспроизведение"))
        : state.artist;

    QFont titleFont(QStringLiteral("Segoe UI"), 43, QFont::DemiBold);
    p.setFont(titleFont);
    p.setPen(QColor(255, 255, 255, 252));
    const QFontMetrics titleMetrics(titleFont);
    p.drawText(QRectF(390, 105, 735, 76), Qt::AlignLeft | Qt::AlignVCenter,
               titleMetrics.elidedText(title, Qt::ElideRight, 730));

    QFont artistFont(QStringLiteral("Segoe UI"), 31, QFont::Normal);
    p.setFont(artistFont);
    p.setPen(QColor(246, 250, 255, 226));
    const QFontMetrics artistMetrics(artistFont);
    p.drawText(QRectF(392, 174, 725, 58), Qt::AlignLeft | Qt::AlignVCenter,
               artistMetrics.elidedText(artist, Qt::ElideRight, 720));

    QFont albumFont(QStringLiteral("Segoe UI"), 19, QFont::Normal);
    p.setFont(albumFont);
    p.setPen(QColor(239, 246, 255, 176));
    const QString album = state.album.trimmed().isEmpty()
        ? QStringLiteral("NOW PLAYING")
        : state.album;
    p.drawText(QRectF(394, 244, 720, 34), Qt::AlignLeft | Qt::AlignVCenter,
               QFontMetrics(albumFont).elidedText(album, Qt::ElideRight, 710));

    const double duration = std::max(0.0, state.duration);
    const double position = duration > 0.0 ? std::clamp(state.position, 0.0, duration) : 0.0;
    const double progress = duration > 0.0 ? position / duration : 0.0;

    QFont timeFont(QStringLiteral("Segoe UI"), 22, QFont::Normal);
    p.setFont(timeFont);
    p.setPen(QColor(255, 255, 255, 225));
    p.drawText(QRectF(105, 520, 170, 36), Qt::AlignLeft | Qt::AlignVCenter,
               formatTime(position));
    p.drawText(QRectF(925, 520, 170, 36), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("-") + formatTime(std::max(0.0, duration - position)));

    const QRectF progressTrack(105, 580, 990, 8);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 92));
    p.drawRoundedRect(progressTrack, 4, 4);
    QRectF progressFill = progressTrack;
    progressFill.setWidth(progressTrack.width() * progress);
    QLinearGradient progressGradient(progressFill.topLeft(), progressFill.bottomRight());
    progressGradient.setColorAt(0.0, QColor(255, 255, 255, 245));
    progressGradient.setColorAt(1.0, QColor(204, 230, 255, 235));
    p.setBrush(progressGradient);
    if (progressFill.width() > 1.0)
        p.drawRoundedRect(progressFill, 4, 4);

    const QPointF knob(progressTrack.left() + progressTrack.width() * progress,
                       progressTrack.center().y());
    p.setBrush(QColor(255, 255, 255, 65));
    p.drawEllipse(knob, 15, 15);
    p.setBrush(QColor(255, 255, 255, 250));
    p.drawEllipse(knob, 7.5, 7.5);

    const QPointF centers[3] = {
        QPointF(505, 700), QPointF(620, 700), QPointF(735, 700)
    };
    for (int i = 0; i < 3; ++i) {
        const bool hovered = hoverButton == i;
        QRadialGradient buttonGlass(centers[i] - QPointF(12, 17), 66);
        buttonGlass.setColorAt(0.0, QColor(255, 255, 255, hovered ? 118 : 76));
        buttonGlass.setColorAt(0.6, QColor(234, 244, 255, hovered ? 62 : 35));
        buttonGlass.setColorAt(1.0, QColor(222, 239, 255, hovered ? 34 : 17));
        p.setPen(QPen(QColor(255, 255, 255, hovered ? 170 : 105), 1.6));
        p.setBrush(buttonGlass);
        p.drawEllipse(centers[i], hovered ? 48 : 43, hovered ? 48 : 43);
        p.setPen(QPen(QColor(255, 255, 255, 45), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(centers[i], 39, 39);
    }

    drawPrevious(p, centers[0]);
    drawPause(p, centers[1]);
    drawNext(p, centers[2]);

    return image;
}

QImage readThumbnail(
    const winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionMediaProperties &properties)
{
    try {
        auto thumbnail = properties.Thumbnail();
        if (!thumbnail)
            return {};

        auto stream = thumbnail.OpenReadAsync().get();
        const uint64_t reported = stream.Size();
        if (reported == 0 || reported > 8ULL * 1024ULL * 1024ULL)
            return {};

        const uint32_t count = static_cast<uint32_t>(reported);
        winrt::Windows::Storage::Streams::Buffer buffer(count);
        stream.ReadAsync(buffer, count,
            winrt::Windows::Storage::Streams::InputStreamOptions::None).get();

        const uint32_t length = buffer.Length();
        if (length == 0 || length > count)
            return {};

        auto reader = winrt::Windows::Storage::Streams::DataReader::FromBuffer(buffer);
        std::vector<uint8_t> bytes(length);
        reader.ReadBytes(winrt::array_view<uint8_t>{bytes.data(), bytes.data() + bytes.size()});
        return QImage::fromData(bytes.data(), static_cast<int>(bytes.size()))
            .convertToFormat(QImage::Format_RGBA8888);
    } catch (const winrt::hresult_error &) {
        return {};
    } catch (...) {
        return {};
    }
}

std::string lowerAscii(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string sessionDisplayName(const std::string &id)
{
    const std::string lower = lowerAscii(id);
    if (lower.find("yandex") != std::string::npos)
        return "Яндекс Музыка (" + id + ")";
    if (lower.find("chrome") != std::string::npos)
        return "Google Chrome (" + id + ")";
    if (lower.find("msedge") != std::string::npos)
        return "Microsoft Edge (" + id + ")";
    if (lower.find("firefox") != std::string::npos)
        return "Mozilla Firefox (" + id + ")";
    if (lower.find("opera") != std::string::npos)
        return "Opera (" + id + ")";
    return id;
}

GlobalSystemMediaTransportControlsSession chooseSession(
    const GlobalSystemMediaTransportControlsSessionManager &manager,
    const std::string &selectedSessionId)
{
    const auto sessions = manager.GetSessions();

    if (!selectedSessionId.empty()) {
        for (const auto &session : sessions) {
            if (winrt::to_string(session.SourceAppUserModelId()) == selectedSessionId)
                return session;
        }
        // A selected source must never silently fall back to another player's audio.
        return nullptr;
    }

    auto current = manager.GetCurrentSession();
    if (current)
        return current;

    for (const auto &session : sessions) {
        try {
            if (session.GetPlaybackInfo().PlaybackStatus() ==
                GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing)
                return session;
        } catch (...) {
        }
    }
    return nullptr;
}

void setFrame(FilterData *data, const PlayerState &state)
{
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        data->state = state;
        ++data->overlayRevision;
        // Playback state is authoritative. Metadata may arrive a little later;
        // do not hide the entire card just because title/artist are still empty.
        data->targetVisible = state.playing;
    }
}

void redrawForHover(FilterData *data)
{
    if (!data)
        return;
    std::lock_guard<std::mutex> lock(data->mutex);
    ++data->overlayRevision;
}

void executeCommand(const GlobalSystemMediaTransportControlsSession &session,
                    PlayerCommand command)
{
    if (!session)
        return;
    try {
        switch (command) {
        case PlayerCommand::Previous:
            session.TrySkipPreviousAsync().get();
            break;
        case PlayerCommand::Toggle:
            session.TryTogglePlayPauseAsync().get();
            break;
        case PlayerCommand::Next:
            session.TrySkipNextAsync().get();
            break;
        case PlayerCommand::Play:
            session.TryPlayAsync().get();
            break;
        case PlayerCommand::Pause:
            session.TryPauseAsync().get();
            break;
        }
    } catch (const winrt::hresult_error &error) {
        blog(LOG_WARNING, "[YandexMusicGlass] Playback command was rejected: %s",
             winrt::to_string(error.message()).c_str());
    } catch (...) {
        blog(LOG_WARNING, "[YandexMusicGlass] Playback command failed.");
    }
}

void mediaWorker(FilterData *data)
{
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (const winrt::hresult_error &error) {
        blog(LOG_ERROR, "[YandexMusicGlass] Could not initialize Windows media session: %s",
             winrt::to_string(error.message()).c_str());
        return;
    }

    GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
    PlayerState previousState;
    std::string previousSignature;
    bool managerLogged = false;

    while (!data->stopping.load()) {
        try {
            if (!manager) {
                manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                managerLogged = false;
            }

            const auto available = manager.GetSessions();
            std::vector<std::pair<std::string, std::string>> foundSessions;
            for (const auto &candidate : available) {
                const std::string id = winrt::to_string(candidate.SourceAppUserModelId());
                if (id.empty())
                    continue;
                const auto duplicate = std::find_if(foundSessions.begin(), foundSessions.end(),
                    [&id](const auto &entry) { return entry.first == id; });
                if (duplicate == foundSessions.end())
                    foundSessions.emplace_back(id, sessionDisplayName(id));
            }

            std::string selectedSessionId;
            {
                std::lock_guard<std::mutex> lock(data->mutex);
                const bool forcedRefresh = data->refreshSessionsRequested;
                data->refreshSessionsRequested = false;
                if (foundSessions != data->discoveredSessions || forcedRefresh) {
                    data->discoveredSessions = foundSessions;
                    ++data->sessionListRevision;
                }
                selectedSessionId = data->selectedSessionId;
            }

            auto session = chooseSession(manager, selectedSessionId);
            PlayerState next = previousState;
            next.playing = false;

            if (session) {
                next.sourceId = QString::fromStdString(
                    winrt::to_string(session.SourceAppUserModelId()));

                const auto playback = session.GetPlaybackInfo();
                next.playing = playback.PlaybackStatus() ==
                    GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;

                auto properties = session.TryGetMediaPropertiesAsync().get();
                if (properties) {
                    next.title = QString::fromStdString(winrt::to_string(properties.Title()));
                    next.artist = QString::fromStdString(winrt::to_string(properties.Artist()));
                    next.album = QString::fromStdString(winrt::to_string(properties.AlbumTitle()));

                    const std::string signature =
                        winrt::to_string(session.SourceAppUserModelId()) + "|" +
                        winrt::to_string(properties.Title()) + "|" +
                        winrt::to_string(properties.Artist()) + "|" +
                        winrt::to_string(properties.AlbumTitle());

                    if (signature != previousSignature || previousState.cover.isNull()) {
                        next.cover = readThumbnail(properties);
                        previousSignature = signature;
                    }
                }

                try {
                    const auto timeline = session.GetTimelineProperties();
                    const double start = static_cast<double>(timeline.StartTime().count()) / 10000000.0;
                    const double end = static_cast<double>(timeline.EndTime().count()) / 10000000.0;
                    const double position = static_cast<double>(timeline.Position().count()) / 10000000.0;
                    next.duration = std::max(0.0, end - start);
                    next.position = std::max(0.0, position - start);
                    if (next.duration > 0.0)
                        next.position = std::min(next.position, next.duration);
                } catch (...) {
                    // Timeline information is optional for some media sessions.
                }

                if (!managerLogged) {
                    blog(LOG_INFO, "[YandexMusicGlass] Connected to Windows media session: %s",
                         winrt::to_string(session.SourceAppUserModelId()).c_str());
                    managerLogged = true;
                }
            } else {
                next.playing = false;
                next.sourceId.clear();
            }

            setFrame(data, next);
            previousState = next;

            std::deque<PlayerCommand> pending;
            {
                std::lock_guard<std::mutex> lock(data->mutex);
                pending.swap(data->commands);
            }
            for (const auto command : pending)
                executeCommand(session, command);
        } catch (const winrt::hresult_error &error) {
            blog(LOG_WARNING, "[YandexMusicGlass] Windows media session temporarily unavailable: %s",
                 winrt::to_string(error.message()).c_str());
            manager = nullptr;
            PlayerState hidden = previousState;
            hidden.playing = false;
            setFrame(data, hidden);
        } catch (const std::exception &error) {
            blog(LOG_WARNING, "[YandexMusicGlass] Media polling error: %s", error.what());
            manager = nullptr;
            PlayerState hidden = previousState;
            hidden.playing = false;
            setFrame(data, hidden);
        } catch (...) {
            blog(LOG_WARNING, "[YandexMusicGlass] Unknown media polling error.");
            manager = nullptr;
            PlayerState hidden = previousState;
            hidden.playing = false;
            setFrame(data, hidden);
        }

        std::unique_lock<std::mutex> lock(data->mutex);
        data->wake.wait_for(lock, 500ms, [data] {
            return data->stopping.load() || !data->commands.empty() ||
                   data->refreshSessionsRequested;
        });
    }

    manager = nullptr;
    winrt::uninit_apartment();
}

void queueCommand(FilterData *data, PlayerCommand command)
{
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        data->commands.push_back(command);
    }
    data->wake.notify_one();
}

int hitTestButton(FilterData *data, int x, int y)
{
    uint32_t frameWidth = 1920;
    uint32_t frameHeight = 1080;
    int xPercent = 5, yPercent = 5, widthPercent = 50;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        frameWidth = data->frameWidth;
        frameHeight = data->frameHeight;
        xPercent = data->xPercent;
        yPercent = data->yPercent;
        widthPercent = data->widthPercent;
    }

    const double cardWidth = static_cast<double>(frameWidth) * widthPercent / 100.0;
    const double cardHeight = cardWidth * static_cast<double>(kLogicalImageHeight) / kLogicalImageWidth;
    const double left = std::min<double>(frameWidth - cardWidth,
        static_cast<double>(frameWidth) * xPercent / 100.0);
    const double top = std::min<double>(frameHeight - cardHeight,
        static_cast<double>(frameHeight) * yPercent / 100.0);
    const double localX = (x - left) * kLogicalImageWidth / cardWidth;
    const double localY = (y - top) * kLogicalImageHeight / cardHeight;

    if (localY < 645.0 || localY > 765.0)
        return -1;
    if (localX >= 455.0 && localX <= 565.0)
        return 0;
    if (localX >= 565.0 && localX <= 675.0)
        return 1;
    if (localX >= 675.0 && localX <= 785.0)
        return 2;
    return -1;
}

void *filterCreate(obs_data_t *settings, obs_source_t *source)
{
    auto *data = new FilterData();
    data->source = source;
    const char *selectedSession = obs_data_get_string(settings, "session_source");
    data->selectedSessionId = selectedSession ? selectedSession : "";
    data->xPercent = static_cast<int>(obs_data_get_int(settings, "x_percent"));
    data->yPercent = static_cast<int>(obs_data_get_int(settings, "y_percent"));
    data->widthPercent = static_cast<int>(obs_data_get_int(settings, "width_percent"));
    // Migrate the previous stock width (47%) to the slightly larger new default.
    if (data->widthPercent == 47) {
        data->widthPercent = 50;
        obs_data_set_int(settings, "width_percent", 50);
    }
    data->blurStrength = static_cast<int>(obs_data_get_int(settings, "blur_strength"));
    data->fadeMs = static_cast<int>(obs_data_get_int(settings, "fade_ms"));

    const char *backgroundName = obs_data_get_string(settings, "background_scene");
    if (backgroundName && backgroundName[0]) {
        obs_source_t *candidate = obs_get_source_by_name(backgroundName);
        if (candidate && obs_source_is_scene(candidate))
            data->backgroundScene = candidate;
        else if (candidate)
            obs_source_release(candidate);
    }

    data->audioMeter = std::make_unique<AudioMeter>();
    data->audioMeter->start();
    data->worker = std::thread(mediaWorker, data);
    return data;
}

void filterDestroy(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return;

    data->stopping.store(true);
    data->wake.notify_one();
    if (data->audioMeter)
        data->audioMeter->stop();
    if (data->worker.joinable())
        data->worker.join();

    obs_enter_graphics();
    if (data->widgetTexture)
        gs_texture_destroy(data->widgetTexture);
    data->widgetTexture = nullptr;
    data->widgetTextureWidth = 0;
    data->widgetTextureHeight = 0;
    if (data->waveTexture)
        gs_texture_destroy(data->waveTexture);
    data->waveTexture = nullptr;
    data->waveTextureWidth = 0;
    data->waveTextureHeight = 0;
    if (data->backgroundRender)
        gs_texrender_destroy(data->backgroundRender);
    data->backgroundRender = nullptr;
    obs_leave_graphics();

    if (data->backgroundScene)
        obs_source_release(data->backgroundScene);
    data->backgroundScene = nullptr;
    delete data;
}

void filterUpdate(void *opaque, obs_data_t *settings)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return;

    const char *backgroundName = obs_data_get_string(settings, "background_scene");
    obs_source_t *newBackground = nullptr;
    if (backgroundName && backgroundName[0]) {
        obs_source_t *candidate = obs_get_source_by_name(backgroundName);
        if (candidate && obs_source_is_scene(candidate))
            newBackground = candidate;
        else if (candidate)
            obs_source_release(candidate);
    }

    obs_source_t *oldBackground = nullptr;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        oldBackground = data->backgroundScene;
        data->backgroundScene = newBackground;
        data->recursionWarned = false;

        const char *selectedSession = obs_data_get_string(settings, "session_source");
        data->selectedSessionId = selectedSession ? selectedSession : "";
        data->xPercent = static_cast<int>(obs_data_get_int(settings, "x_percent"));
        data->yPercent = static_cast<int>(obs_data_get_int(settings, "y_percent"));
        data->widthPercent = static_cast<int>(obs_data_get_int(settings, "width_percent"));
        if (data->widthPercent == 47) {
            data->widthPercent = 50;
            obs_data_set_int(settings, "width_percent", 50);
        }
        data->blurStrength = static_cast<int>(obs_data_get_int(settings, "blur_strength"));
        data->fadeMs = static_cast<int>(obs_data_get_int(settings, "fade_ms"));
    }
    if (oldBackground)
        obs_source_release(oldBackground);

    data->wake.notify_one();
}

void filterDefaults(obs_data_t *settings)
{
    obs_data_set_default_string(settings, "background_scene", "");
    obs_data_set_default_string(settings, "session_source", "");
    obs_data_set_default_int(settings, "x_percent", 5);
    obs_data_set_default_int(settings, "y_percent", 5);
    obs_data_set_default_int(settings, "width_percent", 50);
    obs_data_set_default_int(settings, "blur_strength", 82);
    obs_data_set_default_int(settings, "fade_ms", 360);
}

bool addSceneToList(void *param, obs_source_t *source)
{
    auto *property = static_cast<obs_property_t *>(param);
    if (!obs_source_is_scene(source))
        return true;

    const char *name = obs_source_get_name(source);
    if (name && name[0])
        obs_property_list_add_string(property, name, name);
    return true;
}

bool refreshSessionList(obs_properties_t *properties, obs_property_t *, void *param)
{
    auto *data = static_cast<FilterData *>(param);
    if (!data)
        return true;

    uint64_t previousRevision = 0;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        previousRevision = data->sessionListRevision;
        data->refreshSessionsRequested = true;
    }
    data->wake.notify_one();

    const auto deadline = std::chrono::steady_clock::now() + 1800ms;
    std::vector<std::pair<std::string, std::string>> sessions;
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(data->mutex);
            if (data->sessionListRevision != previousRevision) {
                sessions = data->discoveredSessions;
                break;
            }
        }
        std::this_thread::sleep_for(25ms);
    }

    obs_property_t *sourceList = obs_properties_get(properties, "session_source");
    if (sourceList) {
        obs_property_list_clear(sourceList);
        obs_property_list_add_string(sourceList, "Автоматически — активная медиасессия Windows", "");
        for (const auto &entry : sessions)
            obs_property_list_add_string(sourceList, entry.second.c_str(), entry.first.c_str());
    }
    return true;
}

obs_properties_t *filterProperties(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    obs_properties_t *properties = obs_properties_create();

    obs_property_t *background = obs_properties_add_list(
        properties, "background_scene", "Сцена для размытия под плеером (необязательно)",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(background, "Без размытия — только стеклянная карточка", "");
    obs_enum_sources(addSceneToList, background);

    obs_property_t *sourceList = obs_properties_add_list(
        properties, "session_source", "Источник музыки Windows",
        OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
    obs_property_list_add_string(sourceList, "Автоматически — активная медиасессия Windows", "");
    if (data) {
        std::lock_guard<std::mutex> lock(data->mutex);
        for (const auto &entry : data->discoveredSessions)
            obs_property_list_add_string(sourceList, entry.second.c_str(), entry.first.c_str());
    }
    obs_properties_add_button2(properties, "refresh_sessions", "Обновить список медиаплееров",
                                refreshSessionList, data);

    obs_properties_add_text(properties, "session_help",
        "Список содержит медиасессии Windows, а не все окна. Выбери Яндекс Музыку или браузер, который передаёт её медиаданные.",
        OBS_TEXT_INFO);

    obs_properties_add_int_slider(properties, "x_percent", "Положение слева (%)", 0, 100, 1);
    obs_properties_add_int_slider(properties, "y_percent", "Положение сверху (%)", 0, 100, 1);
    obs_properties_add_int_slider(properties, "width_percent", "Ширина карточки (%)", 25, 72, 1);
    obs_properties_add_int_slider(properties, "blur_strength", "Размытие фона", 0, 100, 1);
    obs_properties_add_int_slider(properties, "fade_ms", "Длительность появления/скрытия (мс)", 100, 1400, 20);

    return properties;
}

void filterTick(void *, float)
{
    // Opacity is advanced from video_render instead of video_tick. OBS may
    // render the source in the Interact preview without advancing video_tick.
}

uint32_t filterGetWidth(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return 1920;
    std::lock_guard<std::mutex> lock(data->mutex);
    return data->backgroundScene ? std::max(1u, obs_source_get_width(data->backgroundScene)) : 1920u;
}

uint32_t filterGetHeight(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return 1080;
    std::lock_guard<std::mutex> lock(data->mutex);
    return data->backgroundScene ? std::max(1u, obs_source_get_height(data->backgroundScene)) : 1080u;
}

QImage drawWaveformImage(float audioLevel, float phase, float opacity,
                          uint32_t targetWidth, uint32_t targetHeight)
{
    targetWidth = std::max<uint32_t>(1, targetWidth);
    targetHeight = std::max<uint32_t>(1, targetHeight);
    QImage image(static_cast<int>(targetWidth), static_cast<int>(targetHeight),
                 QImage::Format_RGBA8888);
    image.fill(Qt::transparent);

    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform, true);
    painter.scale(static_cast<double>(targetWidth) / kLogicalWaveWidth,
                  static_cast<double>(targetHeight) / kLogicalWaveHeight);
    painter.setPen(Qt::NoPen);

    const float energy = std::clamp(audioLevel, 0.0f, 1.0f);
    const float fade = std::clamp(opacity, 0.0f, 1.0f);
    const double spacing = 18.0;
    const double barWidth = 7.0;
    const double centerY = kLogicalWaveHeight * 0.5;

    for (int i = 0; i < 56; ++i) {
        const double shape = std::abs(
            std::sin(i * 1.23 + phase * 1.70) * 0.55 +
            std::cos(i * 0.57 - phase * 1.12) * 0.30 +
            std::sin(i * 2.20 + phase * 0.82) * 0.15);

        // Keep a visible low-level baseline; louder passages raise the bars
        // with a soft attack/release already smoothed by AudioMeter.
        const double height = 5.0 + energy * (9.0 + shape * 48.0);
        const double x = 18.0 + i * spacing;
        const QRectF glowRect(x - 1.5, centerY - height * 0.5 - 1.5,
                              barWidth + 3.0, height + 3.0);
        const QRectF barRect(x, centerY - height * 0.5, barWidth, height);

        painter.setBrush(QColor(228, 243, 255,
            static_cast<int>(38.0f * fade)));
        painter.drawRoundedRect(glowRect, 5.0, 5.0);
        painter.setBrush(QColor(250, 253, 255,
            static_cast<int>((168.0f + energy * 82.0f) * fade)));
        painter.drawRoundedRect(barRect, 3.5, 3.5);
    }

    return image;
}

void drawStandaloneTexture(FilterData *data, uint32_t frameWidth, uint32_t frameHeight,
                            double left, double top, double width, double height,
                            float opacity)
{
    if (!data || !data->widgetTexture || frameWidth == 0 || frameHeight == 0)
        return;

    struct vec4 rect;
    vec4_set(&rect,
        static_cast<float>(left / frameWidth),
        static_cast<float>(top / frameHeight),
        static_cast<float>(width / frameWidth),
        static_cast<float>(height / frameHeight));

    if (g_effect) {
        gs_effect_set_texture(gs_effect_get_param_by_name(g_effect, "widget"),
                              data->widgetTexture);
        gs_effect_set_vec4(gs_effect_get_param_by_name(g_effect, "playerRect"), &rect);
        gs_effect_set_float(gs_effect_get_param_by_name(g_effect, "opacity"),
                            std::clamp(opacity, 0.0f, 1.0f));
        // OBS_SOURCE_CUSTOM_DRAW guarantees that no outer default-effect
        // technique is active, so this pass is not nested inside OBS's pass.
        while (gs_effect_loop(g_effect, "DrawStandalone"))
            gs_draw_sprite(data->widgetTexture, 0, frameWidth, frameHeight);
        return;
    }

    // Last-resort fallback uses OBS's base effect in its own explicit pass.
    // This remains valid because CUSTOM_DRAW disables OBS's automatic wrapper.
    gs_effect_t *baseEffect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
    if (!baseEffect)
        return;

    gs_effect_set_texture(gs_effect_get_param_by_name(baseEffect, "image"),
                          data->widgetTexture);

    gs_matrix_push();
    gs_matrix_translate3f(static_cast<float>(left), static_cast<float>(top), 0.0f);
    gs_matrix_scale3f(static_cast<float>(width / data->widgetTextureWidth),
                      static_cast<float>(height / data->widgetTextureHeight), 1.0f);
    while (gs_effect_loop(baseEffect, "Draw"))
        gs_draw_sprite(data->widgetTexture, 0,
                       data->widgetTextureWidth, data->widgetTextureHeight);
    gs_matrix_pop();
}

void drawWaveTexture(FilterData *data, double cardLeft, double cardTop,
                      double cardWidth, double cardHeight)
{
    if (!data || !data->waveTexture)
        return;

    gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
    if (!effect)
        return;

    gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
    if (!image)
        return;
    gs_effect_set_texture(image, data->waveTexture);

    const double left = cardLeft + cardWidth * 78.0 / kLogicalImageWidth;
    const double top = cardTop + cardHeight * 380.0 / kLogicalImageHeight;
    const double width = cardWidth * 1044.0 / kLogicalImageWidth;
    const double height = cardHeight * 116.0 / kLogicalImageHeight;

    gs_matrix_push();
    gs_matrix_translate3f(static_cast<float>(left), static_cast<float>(top), 0.0f);
    gs_matrix_scale3f(static_cast<float>(width / data->waveTextureWidth),
                      static_cast<float>(height / data->waveTextureHeight), 1.0f);
    while (gs_effect_loop(effect, "Draw"))
        gs_draw_sprite(data->waveTexture, 0,
                       data->waveTextureWidth, data->waveTextureHeight);
    gs_matrix_pop();
}

void logRenderWarningOnce(FilterData *data, const char *message)
{
    bool shouldLog = false;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        if (!data->renderWarningLogged) {
            data->renderWarningLogged = true;
            shouldLog = true;
        }
    }
    if (shouldLog)
        blog(LOG_WARNING, "[YandexMusicGlass] %s", message);
}

bool sceneContainsSource(obs_source_t *sceneSource, obs_source_t *target,
                         int depth, std::unordered_set<obs_source_t *> &visited)
{
    if (!sceneSource || sceneSource == target)
        return sceneSource == target;
    if (depth > 16 || !obs_source_is_scene(sceneSource) || !visited.insert(sceneSource).second)
        return false;

    obs_scene_t *scene = obs_scene_from_source(sceneSource);
    if (!scene)
        return false;

    struct Context {
        obs_source_t *target;
        int depth;
        std::unordered_set<obs_source_t *> *visited;
        bool found;
    } context{target, depth, &visited, false};

    obs_scene_enum_items(scene, [](obs_scene_t *, obs_sceneitem_t *item, void *param) -> bool {
        auto *ctx = static_cast<Context *>(param);
        obs_source_t *child = obs_sceneitem_get_source(item);
        if (child && sceneContainsSource(child, ctx->target, ctx->depth + 1, *ctx->visited)) {
            ctx->found = true;
            return false;
        }
        return true;
    }, &context);

    return context.found;
}

void filterRender(void *opaque, gs_effect_t *)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return;

    float renderOpacity = 0.0f;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        const auto now = std::chrono::steady_clock::now();
        const float elapsed = std::max(0.0f,
            std::chrono::duration<float>(now - data->lastOpacityUpdate).count());
        data->lastOpacityUpdate = now;

        const float duration = std::max(0.1f,
            static_cast<float>(data->fadeMs) / 1000.0f);
        const float step = elapsed / duration;

        if (data->targetVisible)
            data->opacity = std::min(1.0f, data->opacity + step);
        else
            data->opacity = std::max(0.0f, data->opacity - step);

        renderOpacity = data->opacity;
    }

    if (renderOpacity <= 0.001f)
        return;

    const float audioLevel = data->audioMeter ? data->audioMeter->level() : 0.0f;
    const float wavePhase = static_cast<float>(
        std::fmod(std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count(), 1000.0));

    obs_source_t *background = nullptr;
    PlayerState renderState;
    int hoverButton = -1;
    uint64_t revision = 0;
    uint32_t frameWidth = 1920, frameHeight = 1080;
    int xPercent = 5, yPercent = 5, widthPercent = 50, blurStrength = 82;

    {
        std::lock_guard<std::mutex> lock(data->mutex);
        if (data->backgroundScene)
            background = obs_source_get_ref(data->backgroundScene);
        renderState = data->state;
        hoverButton = data->hoveredButton;
        revision = data->overlayRevision;
        xPercent = data->xPercent;
        yPercent = data->yPercent;
        widthPercent = data->widthPercent;
        blurStrength = data->blurStrength;
        frameWidth = data->frameWidth;
        frameHeight = data->frameHeight;
    }

    bool useBackdrop = background != nullptr && g_effect != nullptr;

    // Backdrop blur is optional. A failed shader or an invalid recursive scene
    // must never suppress the player card itself.
    if (background && !g_effect) {
        logRenderWarningOnce(data, "Glass blur effect is unavailable; drawing the player without backdrop blur.");
        obs_source_release(background);
        background = nullptr;
        useBackdrop = false;
    }

    if (useBackdrop) {
        frameWidth = obs_source_get_width(background);
        frameHeight = obs_source_get_height(background);

        if (frameWidth == 0 || frameHeight == 0) {
            obs_source_release(background);
            background = nullptr;
            useBackdrop = false;
        }
    }

    if (useBackdrop) {
        std::unordered_set<obs_source_t *> visited;
        const bool recursive = sceneContainsSource(background, data->source, 0, visited);
        if (recursive) {
            bool warn = false;
            {
                std::lock_guard<std::mutex> lock(data->mutex);
                warn = !data->recursionWarned;
                data->recursionWarned = true;
            }
            if (warn) {
                blog(LOG_WARNING, "[YandexMusicGlass] The optional blur scene contains the player. Drawing the card without backdrop blur.");
            }
            obs_source_release(background);
            background = nullptr;
            useBackdrop = false;
        }
    }

    if (useBackdrop) {
        if (!data->backgroundRender)
            data->backgroundRender = gs_texrender_create(GS_RGBA, GS_ZS_NONE);

        bool renderedBackground = false;
        if (data->backgroundRender) {
            gs_texrender_reset(data->backgroundRender);
            if (gs_texrender_begin(data->backgroundRender, frameWidth, frameHeight)) {
                gs_projection_push();
                gs_ortho(0.0f, static_cast<float>(frameWidth),
                         0.0f, static_cast<float>(frameHeight), -100.0f, 100.0f);
                obs_source_video_render(background);
                gs_projection_pop();
                gs_texrender_end(data->backgroundRender);
                renderedBackground = true;
            }
        }

        if (!renderedBackground) {
            logRenderWarningOnce(data, "Could not render blur background; drawing the player without backdrop blur.");
            obs_source_release(background);
            background = nullptr;
            useBackdrop = false;
        }
    }

    if (frameWidth == 0 || frameHeight == 0) {
        if (background)
            obs_source_release(background);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(data->mutex);
        data->frameWidth = frameWidth;
        data->frameHeight = frameHeight;
    }

    const double cardWidth = static_cast<double>(frameWidth) * widthPercent / 100.0;
    const double cardHeight = cardWidth * static_cast<double>(kLogicalImageHeight) / kLogicalImageWidth;
    const uint32_t targetCardWidth = std::clamp<uint32_t>(
        static_cast<uint32_t>(std::max(1.0, std::round(cardWidth))), 1u, 8192u);
    const uint32_t targetCardHeight = std::clamp<uint32_t>(
        static_cast<uint32_t>(std::max(1.0, std::round(cardHeight))), 1u, 8192u);
    const uint32_t targetWaveWidth = std::max<uint32_t>(1,
        static_cast<uint32_t>(std::lround(cardWidth * kLogicalWaveWidth / kLogicalImageWidth)));
    const uint32_t targetWaveHeight = std::max<uint32_t>(1,
        static_cast<uint32_t>(std::lround(cardHeight * kLogicalWaveHeight / kLogicalImageHeight)));

    const bool cardSizeChanged =
        targetCardWidth != data->widgetTextureWidth ||
        targetCardHeight != data->widgetTextureHeight;
    if (!data->widgetTexture || cardSizeChanged) {
        if (data->widgetTexture)
            gs_texture_destroy(data->widgetTexture);
        data->widgetTexture = gs_texture_create(targetCardWidth, targetCardHeight,
                                                 GS_RGBA, 1, nullptr, GS_DYNAMIC);
        data->widgetTextureWidth = data->widgetTexture ? targetCardWidth : 0;
        data->widgetTextureHeight = data->widgetTexture ? targetCardHeight : 0;
        data->uploadedRevision = 0;
    }

    const bool waveSizeChanged =
        targetWaveWidth != data->waveTextureWidth ||
        targetWaveHeight != data->waveTextureHeight;
    if (!data->waveTexture || waveSizeChanged) {
        if (data->waveTexture)
            gs_texture_destroy(data->waveTexture);
        data->waveTexture = gs_texture_create(targetWaveWidth, targetWaveHeight,
                                               GS_RGBA, 1, nullptr, GS_DYNAMIC);
        data->waveTextureWidth = data->waveTexture ? targetWaveWidth : 0;
        data->waveTextureHeight = data->waveTexture ? targetWaveHeight : 0;
        data->lastWaveTextureUpdate = std::chrono::steady_clock::time_point{};
    }

    if (!data->widgetTexture || !data->waveTexture) {
        if (background)
            obs_source_release(background);
        return;
    }

    if (revision != data->uploadedRevision || cardSizeChanged) {
        const QImage cardImage = drawPlayerCard(renderState, hoverButton,
                                                targetCardWidth, targetCardHeight);
        const QImage rgba = cardImage.convertToFormat(QImage::Format_RGBA8888);
        gs_texture_set_image(data->widgetTexture, rgba.constBits(),
            static_cast<uint32_t>(rgba.bytesPerLine()), false);
        data->uploadedRevision = revision;
    }

    const auto now = std::chrono::steady_clock::now();
    if (waveSizeChanged || now - data->lastWaveTextureUpdate >= 33ms) {
        const QImage waveImage = drawWaveformImage(audioLevel, wavePhase, renderOpacity,
                                                   targetWaveWidth, targetWaveHeight);
        const QImage waveRgba = waveImage.convertToFormat(QImage::Format_RGBA8888);
        gs_texture_set_image(data->waveTexture, waveRgba.constBits(),
            static_cast<uint32_t>(waveRgba.bytesPerLine()), false);
        data->lastWaveTextureUpdate = now;
    }
    const double left = std::clamp(static_cast<double>(frameWidth) * xPercent / 100.0,
                                   0.0, std::max(0.0, static_cast<double>(frameWidth) - cardWidth));
    const double top = std::clamp(static_cast<double>(frameHeight) * yPercent / 100.0,
                                  0.0, std::max(0.0, static_cast<double>(frameHeight) - cardHeight));

    if (!useBackdrop) {
        // Use OBS's standard texture drawing path for the normal card. This
        // keeps the UI visible even if the optional custom blur effect fails.
        drawStandaloneTexture(data, frameWidth, frameHeight,
                              left, top, cardWidth, cardHeight, renderOpacity);
        drawWaveTexture(data, left, top, cardWidth, cardHeight);
        if (background)
            obs_source_release(background);
        return;
    }

    gs_texture_t *backgroundTexture = gs_texrender_get_texture(data->backgroundRender);
    if (!backgroundTexture) {
        obs_source_release(background);
        drawStandaloneTexture(data, frameWidth, frameHeight,
                              left, top, cardWidth, cardHeight, renderOpacity);
        drawWaveTexture(data, left, top, cardWidth, cardHeight);
        return;
    }

    struct vec4 rect;
    vec4_set(&rect,
        static_cast<float>(left / frameWidth),
        static_cast<float>(top / frameHeight),
        static_cast<float>(cardWidth / frameWidth),
        static_cast<float>(cardHeight / frameHeight));

    struct vec2 inverseSize;
    vec2_set(&inverseSize, 1.0f / static_cast<float>(frameWidth),
             1.0f / static_cast<float>(frameHeight));

    gs_effect_set_texture(gs_effect_get_param_by_name(g_effect, "image"), backgroundTexture);
    gs_effect_set_texture(gs_effect_get_param_by_name(g_effect, "widget"), data->widgetTexture);
    gs_effect_set_vec4(gs_effect_get_param_by_name(g_effect, "playerRect"), &rect);
    gs_effect_set_vec2(gs_effect_get_param_by_name(g_effect, "inverseFrameSize"), &inverseSize);
    gs_effect_set_float(gs_effect_get_param_by_name(g_effect, "blurPixels"),
                        20.0f * static_cast<float>(blurStrength) / 100.0f);
    gs_effect_set_float(gs_effect_get_param_by_name(g_effect, "opacity"), renderOpacity);
    while (gs_effect_loop(g_effect, "Draw"))
        gs_draw_sprite(backgroundTexture, 0, frameWidth, frameHeight);

    drawWaveTexture(data, left, top, cardWidth, cardHeight);
    obs_source_release(background);
}

void filterMouseClick(void *opaque, const obs_mouse_event *event,
                      int32_t type, bool mouseUp, uint32_t)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data || !event || type != MOUSE_LEFT)
        return;

    const int button = hitTestButton(data, event->x, event->y);
    if (!mouseUp) {
        // Remember which control was pressed. OBS sends a separate release
        // event, sometimes after the pointer has moved outside the source.
        std::lock_guard<std::mutex> lock(data->mutex);
        data->pressedButton = button;
        if (button >= 0) {
            blog(LOG_DEBUG, "[YandexMusicGlass] Interact press: button=%d x=%d y=%d",
                 button, event->x, event->y);
        }
        return;
    }

    int pressed = -1;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        pressed = data->pressedButton;
        data->pressedButton = -1;
    }

    if (pressed < 0 || pressed != button)
        return;

    blog(LOG_INFO, "[YandexMusicGlass] Interact click: button=%d", button);
    if (button == 0)
        queueCommand(data, PlayerCommand::Previous);
    else if (button == 1)
        queueCommand(data, PlayerCommand::Toggle);
    else if (button == 2)
        queueCommand(data, PlayerCommand::Next);
}

void filterMouseMove(void *opaque, const obs_mouse_event *event, bool mouseLeave)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return;

    const int button = mouseLeave || !event ? -1 : hitTestButton(data, event->x, event->y);
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(data->mutex);
        if (data->hoveredButton != button) {
            data->hoveredButton = button;
            changed = true;
        }
    }
    if (changed)
        redrawForHover(data);
}

void filterMediaPlayPause(void *opaque, bool pause)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (data)
        queueCommand(data, pause ? PlayerCommand::Pause : PlayerCommand::Play);
}

void filterMediaNext(void *opaque)
{
    if (auto *data = static_cast<FilterData *>(opaque))
        queueCommand(data, PlayerCommand::Next);
}

void filterMediaPrevious(void *opaque)
{
    if (auto *data = static_cast<FilterData *>(opaque))
        queueCommand(data, PlayerCommand::Previous);
}

const char *filterName(void *)
{
    return obs_module_text("YandexMusicGlass.Name");
}

int64_t filterMediaDuration(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return 0;
    std::lock_guard<std::mutex> lock(data->mutex);
    return static_cast<int64_t>(std::max(0.0, data->state.duration) * 1000.0);
}

int64_t filterMediaTime(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return 0;
    std::lock_guard<std::mutex> lock(data->mutex);
    return static_cast<int64_t>(std::max(0.0, data->state.position) * 1000.0);
}

obs_media_state filterMediaState(void *opaque)
{
    auto *data = static_cast<FilterData *>(opaque);
    if (!data)
        return OBS_MEDIA_STATE_NONE;
    std::lock_guard<std::mutex> lock(data->mutex);
    if (data->state.title.isEmpty())
        return OBS_MEDIA_STATE_NONE;
    return data->state.playing ? OBS_MEDIA_STATE_PLAYING : OBS_MEDIA_STATE_PAUSED;
}

obs_source_info makeFilterInfo()
{
    obs_source_info info{};
    info.id = "yandex_music_glass_player";
    info.type = OBS_SOURCE_TYPE_INPUT;
    // The source runs its own effect passes. Without CUSTOM_DRAW OBS wraps
    // video_render in its default effect pass, causing nested technique loops
    // and a blank output (including the Interact preview).
    info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW |
                        OBS_SOURCE_INTERACTION | OBS_SOURCE_CONTROLLABLE_MEDIA;
    info.get_name = filterName;
    info.create = filterCreate;
    info.destroy = filterDestroy;
    info.update = filterUpdate;
    info.get_defaults = filterDefaults;
    info.get_properties = filterProperties;
    info.get_width = filterGetWidth;
    info.get_height = filterGetHeight;
    info.video_tick = filterTick;
    info.video_render = filterRender;
    info.mouse_click = filterMouseClick;
    info.mouse_move = filterMouseMove;
    info.media_play_pause = filterMediaPlayPause;
    info.media_next = filterMediaNext;
    info.media_previous = filterMediaPrevious;
    info.media_get_duration = filterMediaDuration;
    info.media_get_time = filterMediaTime;
    info.media_get_state = filterMediaState;
    return info;
}

obs_source_info g_filterInfo = makeFilterInfo();

} // namespace

void registerPlayerFilter()
{
    char *effectPath = obs_module_file("effects/yandex_music_glass.effect");
    if (!effectPath) {
        blog(LOG_ERROR, "[YandexMusicGlass] Could not locate player effect.");
        return;
    }

    char *errors = nullptr;
    obs_enter_graphics();
    g_effect = gs_effect_create_from_file(effectPath, &errors);
    obs_leave_graphics();

    if (!g_effect) {
        blog(LOG_ERROR, "[YandexMusicGlass] Effect compilation failed: %s",
             errors ? errors : "unknown shader error");
    }
    bfree(errors);
    bfree(effectPath);

    obs_register_source(&g_filterInfo);
}

void unloadPlayerFilter()
{
    obs_enter_graphics();
    if (g_effect)
        gs_effect_destroy(g_effect);
    g_effect = nullptr;
    obs_leave_graphics();
}

} // namespace ymgp
