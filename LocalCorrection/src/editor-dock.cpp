#include "editor-dock.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>
#include <QFrame>
#include <QGridLayout>
#include <QLineF>
#include <QSignalBlocker>
#include <QTransform>
#include <cstdint>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <vector>

namespace lc {
namespace {
QSlider *makeSlider(QWidget *parent, int min, int max, int value) {
    auto *s = new QSlider(Qt::Horizontal, parent);
    s->setRange(min, max);
    s->setValue(value);
    s->setTracking(true);
    return s;
}
QWidget *sliderRow(const QString &title, QSlider *slider, QWidget *parent) {
    auto *row = new QWidget(parent);
    auto *layout = new QVBoxLayout(row);
    layout->setContentsMargins(0, 2, 0, 2);
    auto *head = new QHBoxLayout();
    head->addWidget(new QLabel(title, row));
    head->addStretch();
    auto *valueLabel = new QLabel(row);
    valueLabel->setMinimumWidth(44);
    valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    head->addWidget(valueLabel);
    layout->addLayout(head);
    layout->addWidget(slider);
    QObject::connect(slider, &QSlider::valueChanged, row, [valueLabel](int v) {
        valueLabel->setText(QString::number(v));
    });
    valueLabel->setText(QString::number(slider->value()));
    return row;
}
QColor regionColor(int i) {
    static const QColor colors[] = {QColor(77, 190, 255), QColor(255, 168, 77),
        QColor(113, 226, 158), QColor(218, 143, 255), QColor(255, 116, 137),
        QColor(255, 219, 92), QColor(93, 225, 224), QColor(190, 202, 218)};
    return colors[i % (sizeof(colors) / sizeof(colors[0]))];
}
QPainterPath regionPath(const Region &r, const QRectF &bounds) {
    QPainterPath combined;
    bool hasPositive = false;
    for (const auto &contour : r.contours) {
        if (!contour.closed || contour.anchors.size() < 3)
            continue;
        QPainterPath part = buildContourPath(contour, QSizeF(bounds.width(), bounds.height()));
        QTransform t;
        t.translate(bounds.left(), bounds.top());
        part = t.map(part);
        if (contour.subtract && hasPositive)
            combined = combined.subtracted(part);
        else {
            combined = hasPositive ? combined.united(part) : part;
            hasPositive = true;
        }
    }
    if (r.inverted) {
        QPainterPath full;
        full.addRect(bounds);
        combined = full.subtracted(combined);
    }
    return combined;
}

QImage makeSmartMask(const QImage &source, const QPointF &normalized) {
    if (source.isNull()) return {};
    const QImage rgb = source.scaled(MaskWidth, MaskHeight, Qt::IgnoreAspectRatio,
                                     Qt::FastTransformation).convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width(), h = rgb.height();
    const int seedX = std::clamp(int(normalized.x() * w), 0, w - 1);
    const int seedY = std::clamp(int(normalized.y() * h), 0, h - 1);

    double sr = 0.0, sg = 0.0, sb = 0.0;
    int samples = 0;
    for (int oy = -2; oy <= 2; ++oy) {
        for (int ox = -2; ox <= 2; ++ox) {
            const int x = std::clamp(seedX + ox, 0, w - 1);
            const int y = std::clamp(seedY + oy, 0, h - 1);
            const QRgb px = reinterpret_cast<const QRgb *>(rgb.constScanLine(y))[x];
            sr += qRed(px); sg += qGreen(px); sb += qBlue(px); ++samples;
        }
    }
    const double seedR = sr / samples, seedG = sg / samples, seedB = sb / samples;
    const auto colorAt = [&](int x, int y) {
        return reinterpret_cast<const QRgb *>(rgb.constScanLine(y))[x];
    };
    const auto distance = [](QRgb a, double r, double g, double b) {
        const double dr = qRed(a) - r, dg = qGreen(a) - g, db = qBlue(a) - b;
        return std::sqrt(dr * dr + dg * dg + db * db);
    };

    const int count = w * h;
    std::vector<uint8_t> visited(size_t(count), 0);
    QVector<int> queue;
    queue.reserve(count / 5);
    QImage mask(w, h, QImage::Format_Grayscale8);
    mask.fill(0);
    const int seed = seedY * w + seedX;
    queue.append(seed);
    visited[size_t(seed)] = 1;
    mask.scanLine(seedY)[seedX] = 255;
    int accepted = 0;
    const int dx[4] = {1, -1, 0, 0};
    const int dy[4] = {0, 0, 1, -1};
    int head = 0;
    while (head < queue.size() && accepted < count * 7 / 10) {
        const int index = queue[head++];
        const int x = index % w, y = index / w;
        const QRgb current = colorAt(x, y);
        for (int k = 0; k < 4; ++k) {
            const int nx = x + dx[k], ny = y + dy[k];
            if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
            const int ni = ny * w + nx;
            if (visited[size_t(ni)]) continue;
            visited[size_t(ni)] = 1;
            const QRgb candidate = colorAt(nx, ny);
            const double seedDistance = distance(candidate, seedR, seedG, seedB);
            const double edgeDistance = distance(candidate, qRed(current), qGreen(current), qBlue(current));
            // Seed-colour similarity limits drift; a local edge barrier helps preserve object borders.
            if (seedDistance <= 66.0 && edgeDistance <= 76.0) {
                mask.scanLine(ny)[nx] = 255;
                queue.append(ni);
                ++accepted;
            }
        }
    }
    if (accepted < 24 || accepted > count * 65 / 100)
        return {};
    return mask;
}
}

RegionCanvas::RegionCanvas(QWidget *parent) : QWidget(parent) {
    setMinimumSize(480, 270);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setStyleSheet("background:#10151d;border:1px solid #333d4b;border-radius:6px;");
}
void RegionCanvas::setState(const FilterStatePtr &state) {
    state_ = state;
    update();
}
void RegionCanvas::setRegionIndex(int index) {
    regionIndex_ = index;
    update();
}
void RegionCanvas::setPenMode(bool enabled) {
    penMode_ = enabled;
    setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
}
QRectF RegionCanvas::contentRect() const {
    const double w = width(), h = height();
    const double aspect = 16.0 / 9.0;
    double cw = w, ch = w / aspect;
    if (ch > h) { ch = h; cw = h * aspect; }
    return QRectF((w - cw) / 2.0, (h - ch) / 2.0, cw, ch);
}
QPointF RegionCanvas::toNormalized(const QPointF &p) const {
    const auto r = contentRect();
    return QPointF(std::clamp((p.x() - r.left()) / r.width(), 0.0, 1.0),
                   std::clamp((p.y() - r.top()) / r.height(), 0.0, 1.0));
}
QPointF RegionCanvas::fromNormalized(const QPointF &p) const {
    const auto r = contentRect();
    return QPointF(r.left() + p.x() * r.width(), r.top() + p.y() * r.height());
}
void RegionCanvas::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(14, 18, 25));
    const QRectF bounds = contentRect();
    painter.fillRect(bounds, QColor(26, 33, 44));

    QImage preview;
    QVector<Region> regions;
    if (state_) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        preview = state_->preview;
        regions = state_->regions;
    }
    if (!preview.isNull())
        painter.drawImage(bounds, preview);
    else {
        QLinearGradient g(bounds.topLeft(), bounds.bottomRight());
        g.setColorAt(0.0, QColor(43, 57, 76));
        g.setColorAt(1.0, QColor(21, 29, 40));
        painter.fillRect(bounds, g);
        painter.setPen(QColor(192, 203, 218));
        painter.drawText(bounds, Qt::AlignCenter, "Ожидание кадра от фильтра камеры");
    }
    for (int i = 0; i < regions.size(); ++i) {
        const auto &region = regions[i];
        if (region.rasterMask.isNull()) continue;
        const QImage gray = region.rasterMask.scaled(512, 288, Qt::IgnoreAspectRatio,
                                                      Qt::FastTransformation).convertToFormat(QImage::Format_Grayscale8);
        QImage tint(gray.size(), QImage::Format_RGBA8888);
        const QColor color = regionColor(i);
        for (int y = 0; y < gray.height(); ++y) {
            const auto *src = gray.constScanLine(y);
            auto *dst = tint.scanLine(y);
            for (int x = 0; x < gray.width(); ++x) {
                dst[x * 4 + 0] = uchar(color.red());
                dst[x * 4 + 1] = uchar(color.green());
                dst[x * 4 + 2] = uchar(color.blue());
                dst[x * 4 + 3] = uchar(src[x] * 0.24);
            }
        }
        painter.drawImage(bounds, tint);
    }

    painter.setPen(QPen(QColor(255, 255, 255, 45), 1, Qt::DashLine));
    for (int x = 1; x < 4; ++x)
        painter.drawLine(QPointF(bounds.left() + bounds.width() * x / 4.0, bounds.top()),
                         QPointF(bounds.left() + bounds.width() * x / 4.0, bounds.bottom()));
    for (int y = 1; y < 4; ++y)
        painter.drawLine(QPointF(bounds.left(), bounds.top() + bounds.height() * y / 4.0),
                         QPointF(bounds.right(), bounds.top() + bounds.height() * y / 4.0));

    for (int i = 0; i < regions.size(); ++i) {
        const auto &region = regions[i];
        const QColor color = regionColor(i);
        painter.setBrush(QColor(color.red(), color.green(), color.blue(), i == regionIndex_ ? 40 : 18));
        painter.setPen(QPen(color, i == regionIndex_ ? 2.4 : 1.4));
        painter.drawPath(regionPath(region, bounds));
        if (i == regionIndex_) {
            for (const auto &contour : region.contours) {
                for (const auto &anchor : contour.anchors) {
                    const QPointF p = fromNormalized(anchor.point);
                    painter.setPen(QPen(QColor(8, 12, 18), 1));
                    painter.setBrush(QColor(244, 248, 255));
                    painter.drawEllipse(p, 4.2, 4.2);
                    if (!anchor.inHandle.isNull()) {
                        const QPointF h = fromNormalized(anchor.inHandle);
                        painter.setPen(QPen(color, 1, Qt::DashLine));
                        painter.drawLine(p, h);
                        painter.setBrush(QColor(color.red(), color.green(), color.blue(), 170));
                        painter.drawEllipse(h, 3, 3);
                    }
                    if (!anchor.outHandle.isNull()) {
                        const QPointF h = fromNormalized(anchor.outHandle);
                        painter.setPen(QPen(color, 1, Qt::DashLine));
                        painter.drawLine(p, h);
                        painter.setBrush(color);
                        painter.drawEllipse(h, 3, 3);
                    }
                }
            }
        }
    }
    painter.setPen(QColor(210, 222, 238));
    painter.drawText(QRectF(bounds.left() + 8, bounds.top() + 6, bounds.width() - 16, 20),
                     Qt::AlignLeft | Qt::AlignVCenter, penMode_ ? "PEN TOOL · клик — точка, перетаскивание — кривая" : "РЕДАКТИРОВАНИЕ · перетаскивай точки");
}
void RegionCanvas::mousePressEvent(QMouseEvent *event) {
    if (!state_ || event->button() != Qt::LeftButton)
        return;
    const QPointF n = toNormalized(event->position());

    if (event->modifiers().testFlag(Qt::ShiftModifier)) {
        QImage preview;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            preview = state_->preview;
        }
        const QImage mask = makeSmartMask(preview, n);
        if (mask.isNull()) {
            if (onMessage) onMessage("Не удалось выделить область: попробуй точку с более выраженной границей или используй Pen Tool.");
            return;
        }
        bool createdRegion = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (regionIndex_ < 0 || regionIndex_ >= state_->regions.size()) {
                if (state_->regions.size() >= MaxRegions) {
                    if (onMessage) onMessage("Достигнут лимит: в фильтре может быть до 8 областей.");
                    return;
                }
                Region region;
                region.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                region.name = QString("Область %1").arg(state_->regions.size() + 1);
                state_->regions.append(region);
                regionIndex_ = state_->regions.size() - 1;
                createdRegion = true;
            }
            state_->regions[regionIndex_].rasterMask = mask;
            state_->regions[regionIndex_].contours.clear();
            ++state_->revision;
        }
        if (createdRegion && onRegionCreated) onRegionCreated(regionIndex_);
        if (onMessage) onMessage("Автовыделение создано. Это экспериментальная сегментация по цвету и границам, не нейросетевая модель.");
        update();
        if (onChanged) onChanged();
        return;
    }
    if (regionIndex_ < 0)
        return;

    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (regionIndex_ >= state_->regions.size())
            return;
        auto &region = state_->regions[regionIndex_];
        if (penMode_) {
            if (region.contours.isEmpty() || region.contours.last().closed)
                region.contours.append(Contour{});
            auto &contour = region.contours.last();
            if (contour.anchors.size() >= 3 &&
                QLineF(fromNormalized(n), fromNormalized(contour.anchors.first().point)).length() < 13.0) {
                contour.closed = true;
                dragging_ = false;
                draggedAnchor_ = -1;
                draggedContour_ = -1;
            } else {
                Anchor a;
                a.point = n;
                contour.anchors.append(a);
                draggedContour_ = region.contours.size() - 1;
                draggedAnchor_ = contour.anchors.size() - 1;
                draggedHandle_ = 2;
                dragging_ = true;
            }
        } else {
            double best = 13.0;
            draggedAnchor_ = -1;
            draggedContour_ = -1;
            draggedHandle_ = 0;
            for (int ci = 0; ci < region.contours.size(); ++ci) {
                for (int ai = 0; ai < region.contours[ci].anchors.size(); ++ai) {
                    const auto &anchor = region.contours[ci].anchors[ai];
                    const QPointF p = fromNormalized(anchor.point);
                    const double dAnchor = QLineF(event->position(), p).length();
                    if (dAnchor < best) {
                        best = dAnchor; draggedContour_ = ci; draggedAnchor_ = ai; draggedHandle_ = 0;
                    }
                    if (!anchor.inHandle.isNull()) {
                        const double d = QLineF(event->position(), fromNormalized(anchor.inHandle)).length();
                        if (d < best) {
                            best = d; draggedContour_ = ci; draggedAnchor_ = ai; draggedHandle_ = 1;
                        }
                    }
                    if (!anchor.outHandle.isNull()) {
                        const double d = QLineF(event->position(), fromNormalized(anchor.outHandle)).length();
                        if (d < best) {
                            best = d; draggedContour_ = ci; draggedAnchor_ = ai; draggedHandle_ = 2;
                        }
                    }
                }
            }
            dragging_ = draggedAnchor_ >= 0;
        }
        ++state_->revision;
    }
    update();
    if (onChanged) onChanged();
}
void RegionCanvas::mouseMoveEvent(QMouseEvent *event) {
    if (!dragging_ || !state_ || draggedAnchor_ < 0)
        return;
    const QPointF n = toNormalized(event->position());
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (regionIndex_ >= state_->regions.size())
            return;
        auto &region = state_->regions[regionIndex_];
        if (draggedContour_ < 0 || draggedContour_ >= region.contours.size())
            return;
        auto &contour = region.contours[draggedContour_];
        if (draggedAnchor_ >= contour.anchors.size())
            return;
        auto &a = contour.anchors[draggedAnchor_];
        if (penMode_) {
            const QPointF delta = n - a.point;
            a.outHandle = n;
            a.inHandle = a.point - delta;
        } else if (draggedHandle_ == 1) {
            a.inHandle = n;
        } else if (draggedHandle_ == 2) {
            a.outHandle = n;
        } else {
            const QPointF delta = n - a.point;
            a.point = n;
            if (!a.inHandle.isNull()) a.inHandle += delta;
            if (!a.outHandle.isNull()) a.outHandle += delta;
        }
        ++state_->revision;
    }
    update();
    if (onChanged) onChanged();
}
void RegionCanvas::mouseReleaseEvent(QMouseEvent *event) {
    Q_UNUSED(event);
    dragging_ = false;
    draggedAnchor_ = -1;
    draggedContour_ = -1;
    draggedHandle_ = 0;
}

EditorDock::EditorDock(QWidget *parent) : QWidget(parent) {
    setObjectName("LocalCorrectionEditor");
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    auto *targetRow = new QHBoxLayout();
    targetRow->addWidget(new QLabel("Фильтр:", this));
    targetCombo_ = new QComboBox(this);
    targetRow->addWidget(targetCombo_, 1);
    root->addLayout(targetRow);

    auto *body = new QHBoxLayout();
    canvas_ = new RegionCanvas(this);
    body->addWidget(canvas_, 3);

    auto *side = new QWidget(this);
    side->setMinimumWidth(285);
    side->setMaximumWidth(390);
    auto *sideLayout = new QVBoxLayout(side);
    sideLayout->setContentsMargins(0, 0, 0, 0);

    sideLayout->addWidget(new QLabel("Слои областей", side));
    regionList_ = new QListWidget(side);
    regionList_->setMaximumHeight(145);
    sideLayout->addWidget(regionList_);

    auto *layerButtons = new QGridLayout();
    auto addButton = [&](const QString &name, int row, int col, auto fn) {
        auto *b = new QPushButton(name, side);
        layerButtons->addWidget(b, row, col);
        QObject::connect(b, &QPushButton::clicked, this, fn);
    };
    addButton("＋ Область", 0, 0, [this] { addRegion(); });
    addButton("− Удалить", 0, 1, [this] { deleteRegion(); });
    addButton("Копия", 1, 0, [this] { duplicateRegion(); });
    addButton("↑", 1, 1, [this] { moveRegion(-1); });
    addButton("↓", 1, 2, [this] { moveRegion(1); });
    addButton("＋ Контур", 2, 0, [this] { addContour(); });
    sideLayout->addLayout(layerButtons);

    auto *historyRow = new QHBoxLayout();
    auto *undoButton = new QPushButton("↶ Отменить", side);
    auto *redoButton = new QPushButton("Повторить ↷", side);
    historyRow->addWidget(undoButton);
    historyRow->addWidget(redoButton);
    sideLayout->addLayout(historyRow);
    QObject::connect(undoButton, &QPushButton::clicked, this, [this] { applyHistory(true); });
    QObject::connect(redoButton, &QPushButton::clicked, this, [this] { applyHistory(false); });

    auto *tools = new QHBoxLayout();
    auto *penButton = new QPushButton("Pen Tool", side);
    auto *selectButton = new QPushButton("Точки", side);
    auto *aiButton = new QPushButton("Shift + ЛКМ", side);
    aiButton->setToolTip("Удерживай Shift и щёлкни по объекту на предпросмотре для экспериментального автовыделения по цвету и границам.");
    tools->addWidget(penButton);
    tools->addWidget(selectButton);
    tools->addWidget(aiButton);
    sideLayout->addLayout(tools);
    QObject::connect(penButton, &QPushButton::clicked, this, [this] { penMode_ = true; canvas_->setPenMode(true); });
    QObject::connect(selectButton, &QPushButton::clicked, this, [this] { penMode_ = false; canvas_->setPenMode(false); });
    QObject::connect(aiButton, &QPushButton::clicked, this, [this] {
        status_->setText("Удерживай Shift и нажми левой кнопкой по объекту. Автовыделение использует цветовое сходство и локальные границы, а не нейросетевую модель.");
    });

    auto *flags = new QHBoxLayout();
    enabled_ = new QCheckBox("Активна", side);
    invert_ = new QCheckBox("Инверсия", side);
    subtractContour_ = new QCheckBox("Вычитать новый контур", side);
    flags->addWidget(enabled_);
    flags->addWidget(invert_);
    flags->addWidget(subtractContour_);
    sideLayout->addLayout(flags);

    auto *scrollContents = new QWidget(side);
    auto *form = new QVBoxLayout(scrollContents);
    form->setContentsMargins(0, 0, 0, 0);
    feather_ = makeSlider(scrollContents, 0, 48, 8); form->addWidget(sliderRow("Растушёвка", feather_, scrollContents));
    opacity_ = makeSlider(scrollContents, 0, 100, 100); form->addWidget(sliderRow("Сила эффекта", opacity_, scrollContents));
    brightness_ = makeSlider(scrollContents, -100, 100, 0); form->addWidget(sliderRow("Яркость", brightness_, scrollContents));
    contrast_ = makeSlider(scrollContents, -100, 100, 0); form->addWidget(sliderRow("Контраст", contrast_, scrollContents));
    saturation_ = makeSlider(scrollContents, -100, 100, 0); form->addWidget(sliderRow("Насыщенность", saturation_, scrollContents));
    temperature_ = makeSlider(scrollContents, -100, 100, 0); form->addWidget(sliderRow("Температура", temperature_, scrollContents));
    hue_ = makeSlider(scrollContents, -180, 180, 0); form->addWidget(sliderRow("Оттенок", hue_, scrollContents));
    exposure_ = makeSlider(scrollContents, -100, 100, 0); form->addWidget(sliderRow("Экспозиция", exposure_, scrollContents));
    gamma_ = makeSlider(scrollContents, -100, 100, 0); form->addWidget(sliderRow("Гамма", gamma_, scrollContents));
    red_ = makeSlider(scrollContents, 0, 200, 100); form->addWidget(sliderRow("Красный", red_, scrollContents));
    green_ = makeSlider(scrollContents, 0, 200, 100); form->addWidget(sliderRow("Зелёный", green_, scrollContents));
    blue_ = makeSlider(scrollContents, 0, 200, 100); form->addWidget(sliderRow("Синий", blue_, scrollContents));
    sharpness_ = makeSlider(scrollContents, 0, 100, 0); form->addWidget(sliderRow("Резкость", sharpness_, scrollContents));
    auto *scroll = new QScrollArea(side);
    scroll->setWidgetResizable(true);
    scroll->setWidget(scrollContents);
    sideLayout->addWidget(scroll, 1);
    auto *reset = new QPushButton("Сбросить настройки области", side);
    sideLayout->addWidget(reset);
    QObject::connect(reset, &QPushButton::clicked, this, [this] {
        updateSelectedCorrection([](Correction &c) { c = Correction{}; });
        refreshControls();
    });
    status_ = new QLabel("Добавь фильтр «Локальная коррекция изображения» на источник камеры.", this);
    status_->setWordWrap(true);
    root->addWidget(status_);
    body->addWidget(side, 1);
    root->addLayout(body, 1);

    connect(targetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index >= 0 && index < states_.size()) setCurrentState(states_[index]);
    });
    connect(regionList_, &QListWidget::currentRowChanged, this, [this](int row) {
        selectedRegion_ = row;
        canvas_->setRegionIndex(row);
        refreshControls();
    });
    connect(regionList_, &QListWidget::itemChanged, this, [this](QListWidgetItem *item) {
        if (updatingUi_ || !currentState_ || !item) return;
        const int row = regionList_->row(item);
        {
            std::lock_guard<std::mutex> lock(currentState_->mutex);
            if (row < 0 || row >= currentState_->regions.size()) return;
            currentState_->regions[row].name = item->text().mid(2).trimmed();
            ++currentState_->revision;
        }
        markChanged();
    });
    connect(enabled_, &QCheckBox::toggled, this, [this](bool v) {
        if (updatingUi_ || !currentState_) return;
        {
            std::lock_guard<std::mutex> lock(currentState_->mutex);
            if (auto *r = selectedRegionLocked(*currentState_)) r->enabled = v;
            ++currentState_->revision;
        }
        markChanged();
    });
    connect(invert_, &QCheckBox::toggled, this, [this](bool v) {
        if (updatingUi_ || !currentState_) return;
        {
            std::lock_guard<std::mutex> lock(currentState_->mutex);
            if (auto *r = selectedRegionLocked(*currentState_)) r->inverted = v;
            ++currentState_->revision;
        }
        markChanged();
    });
    auto bindInt = [this](QSlider *slider, std::function<void(Region &, int)> fn) {
        connect(slider, &QSlider::valueChanged, this, [this, fn](int value) {
            if (updatingUi_ || !currentState_) return;
            {
                std::lock_guard<std::mutex> lock(currentState_->mutex);
                if (auto *r = selectedRegionLocked(*currentState_)) fn(*r, value);
                ++currentState_->revision;
            }
            markChanged();
        });
    };
    bindInt(feather_, [](Region &r, int v) { r.feather = v; });
    bindInt(opacity_, [](Region &r, int v) { r.correction.opacity = v / 100.0; });
    bindInt(brightness_, [](Region &r, int v) { r.correction.brightness = v / 100.0; });
    bindInt(contrast_, [](Region &r, int v) { r.correction.contrast = v / 100.0; });
    bindInt(saturation_, [](Region &r, int v) { r.correction.saturation = v / 100.0; });
    bindInt(temperature_, [](Region &r, int v) { r.correction.temperature = v / 100.0; });
    bindInt(hue_, [](Region &r, int v) { r.correction.hue = v / 180.0; });
    bindInt(exposure_, [](Region &r, int v) { r.correction.exposure = v / 100.0; });
    bindInt(gamma_, [](Region &r, int v) { r.correction.gamma = v / 100.0; });
    bindInt(red_, [](Region &r, int v) { r.correction.red = v / 100.0; });
    bindInt(green_, [](Region &r, int v) { r.correction.green = v / 100.0; });
    bindInt(blue_, [](Region &r, int v) { r.correction.blue = v / 100.0; });
    bindInt(sharpness_, [](Region &r, int v) { r.correction.sharpness = v / 100.0; });

    canvas_->onChanged = [this] { markChanged(); refreshRegionList(); };
    canvas_->onMessage = [this](const QString &message) { status_->setText(message); };
    canvas_->onRegionCreated = [this](int row) {
        selectedRegion_ = row;
        refreshRegionList();
        refreshControls();
    };
    historyTimer_ = new QTimer(this);
    historyTimer_->setSingleShot(true);
    historyTimer_->setInterval(400);
    connect(historyTimer_, &QTimer::timeout, this, [this] { commitHistory(); });
    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(350);
    connect(refreshTimer_, &QTimer::timeout, this, [this] { refreshTargets(); canvas_->update(); });
    refreshTimer_->start();
    saveTimer_ = new QTimer(this);
    saveTimer_->setSingleShot(true);
    saveTimer_->setInterval(250);
    connect(saveTimer_, &QTimer::timeout, this, [this] { if (currentState_) saveStateToObs(currentState_); });
    refreshTargets();
}
Region *EditorDock::selectedRegionLocked(FilterState &state) {
    return selectedRegion_ >= 0 && selectedRegion_ < state.regions.size() ? &state.regions[selectedRegion_] : nullptr;
}
void EditorDock::setCurrentState(const FilterStatePtr &state) {
    currentState_ = state;
    selectedRegion_ = 0;
    if (state && !historyCurrent_.contains(state->id)) {
        std::lock_guard<std::mutex> lock(state->mutex);
        historyCurrent_[state->id] = serializeRegions(state->regions);
    }
    canvas_->setState(state);
    refreshRegionList();
    refreshControls();
}
void EditorDock::refreshCurrentState() {
    if (!currentState_) return;
    QString snapshot;
    QString id;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        id = currentState_->id;
        snapshot = serializeRegions(currentState_->regions);
    }
    historyCurrent_[id] = snapshot;
    undoHistory_[id].clear();
    redoHistory_[id].clear();
    refreshRegionList();
    refreshControls();
    canvas_->update();
}

void EditorDock::refreshTargets() {
    const auto found = registeredFilterStates();
    bool same = found.size() == states_.size();
    if (same) {
        for (int i = 0; i < found.size(); ++i)
            if (found[i]->id != states_[i]->id) { same = false; break; }
    }
    if (same) return;
    const QString currentId = currentState_ ? currentState_->id : QString();
    states_ = found;
    QSignalBlocker blocker(targetCombo_);
    targetCombo_->clear();
    int selected = -1;
    for (int i = 0; i < states_.size(); ++i) {
        targetCombo_->addItem(states_[i]->displayName, states_[i]->id);
        if (states_[i]->id == currentId) selected = i;
    }
    if (selected < 0 && !states_.isEmpty()) selected = 0;
    targetCombo_->setCurrentIndex(selected);
    if (selected >= 0) setCurrentState(states_[selected]);
    else {
        currentState_.reset();
        canvas_->setState({});
        status_->setText("Сначала добавь фильтр «Локальная коррекция изображения» на источник камеры.");
    }
}
void EditorDock::refreshRegionList() {
    QSignalBlocker blocker(regionList_);
    regionList_->clear();
    if (!currentState_) return;
    QVector<Region> regions;
    { std::lock_guard<std::mutex> lock(currentState_->mutex); regions = currentState_->regions; }
    for (const auto &r : regions) {
        auto *item = new QListWidgetItem((r.enabled ? "● " : "○ ") + r.name, regionList_);
        item->setFlags(item->flags() | Qt::ItemIsEditable);
    }
    if (selectedRegion_ >= regions.size()) selectedRegion_ = regions.size() - 1;
    regionList_->setCurrentRow(selectedRegion_);
    canvas_->setRegionIndex(selectedRegion_);
}
void EditorDock::refreshControls() {
    updatingUi_ = true;
    Region r;
    bool valid = false;
    if (currentState_) {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        if (const auto *found = selectedRegionLocked(*currentState_)) { r = *found; valid = true; }
    }
    const QSignalBlocker b0(enabled_), b1(invert_), b2(feather_), b3(opacity_), b4(brightness_), b5(contrast_),
        b6(saturation_), b7(temperature_), b8(hue_), b9(exposure_), b10(gamma_), b11(red_), b12(green_), b13(blue_), b14(sharpness_);
    enabled_->setEnabled(valid); invert_->setEnabled(valid);
    feather_->setEnabled(valid); opacity_->setEnabled(valid);
    enabled_->setChecked(valid && r.enabled); invert_->setChecked(valid && r.inverted);
    feather_->setValue(valid ? int(r.feather) : 8);
    opacity_->setValue(valid ? int(r.correction.opacity * 100) : 100);
    brightness_->setValue(valid ? int(r.correction.brightness * 100) : 0);
    contrast_->setValue(valid ? int(r.correction.contrast * 100) : 0);
    saturation_->setValue(valid ? int(r.correction.saturation * 100) : 0);
    temperature_->setValue(valid ? int(r.correction.temperature * 100) : 0);
    hue_->setValue(valid ? int(r.correction.hue * 180) : 0);
    exposure_->setValue(valid ? int(r.correction.exposure * 100) : 0);
    gamma_->setValue(valid ? int(r.correction.gamma * 100) : 0);
    red_->setValue(valid ? int(r.correction.red * 100) : 100);
    green_->setValue(valid ? int(r.correction.green * 100) : 100);
    blue_->setValue(valid ? int(r.correction.blue * 100) : 100);
    sharpness_->setValue(valid ? int(r.correction.sharpness * 100) : 0);
    for (auto *w : {feather_, opacity_, brightness_, contrast_, saturation_, temperature_, hue_, exposure_, gamma_, red_, green_, blue_, sharpness_})
        w->setEnabled(valid);
    status_->setText(valid ? "Изменения областей сохраняются в настройках фильтра OBS." :
        "Создай область кнопкой «＋ Область», затем обведи её контуром на предпросмотре.");
    updatingUi_ = false;
}
void EditorDock::markChanged(bool save) {
    if (!currentState_) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        ++currentState_->revision;
    }
    canvas_->update();
    if (save) {
        saveTimer_->start();
        historyTimer_->start();
    }
}
void EditorDock::addRegion() {
    if (!currentState_) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        if (currentState_->regions.size() >= MaxRegions) {
            status_->setText("В этой версии поддерживается до 8 областей на фильтр.");
            return;
        }
        Region r;
        r.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        r.name = QString("Область %1").arg(currentState_->regions.size() + 1);
        currentState_->regions.append(r);
        ++currentState_->revision;
        selectedRegion_ = currentState_->regions.size() - 1;
    }
    refreshRegionList(); refreshControls(); markChanged();
}
void EditorDock::deleteRegion() {
    if (!currentState_ || selectedRegion_ < 0) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        if (selectedRegion_ >= currentState_->regions.size()) return;
        currentState_->regions.removeAt(selectedRegion_);
        selectedRegion_ = std::min(selectedRegion_, int(currentState_->regions.size()) - 1);
        ++currentState_->revision;
    }
    refreshRegionList(); refreshControls(); markChanged();
}
void EditorDock::duplicateRegion() {
    if (!currentState_) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        if (selectedRegion_ < 0 || selectedRegion_ >= currentState_->regions.size() || currentState_->regions.size() >= MaxRegions) return;
        Region copy = currentState_->regions[selectedRegion_];
        copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        copy.name += " (копия)";
        currentState_->regions.insert(selectedRegion_ + 1, copy);
        ++selectedRegion_;
        ++currentState_->revision;
    }
    refreshRegionList(); refreshControls(); markChanged();
}
void EditorDock::moveRegion(int direction) {
    if (!currentState_) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        const int next = selectedRegion_ + direction;
        if (selectedRegion_ < 0 || next < 0 || next >= currentState_->regions.size()) return;
        currentState_->regions.swapItemsAt(selectedRegion_, next);
        selectedRegion_ = next;
        ++currentState_->revision;
    }
    refreshRegionList(); markChanged();
}
void EditorDock::addContour() {
    if (!currentState_) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        if (auto *r = selectedRegionLocked(*currentState_)) {
            Contour contour;
            contour.subtract = subtractContour_ && subtractContour_->isChecked();
            r->contours.append(contour);
        }
        ++currentState_->revision;
    }
    markChanged();
}
void EditorDock::updateSelectedCorrection(const std::function<void(Correction &)> &fn) {
    if (!currentState_) return;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        if (auto *r = selectedRegionLocked(*currentState_))
            fn(r->correction);
        ++currentState_->revision;
    }
    markChanged();
}

void EditorDock::commitHistory() {
    if (!currentState_) return;
    QString id;
    QString current;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        id = currentState_->id;
        current = serializeRegions(currentState_->regions);
    }
    const QString previous = historyCurrent_.value(id);
    if (previous.isEmpty()) {
        historyCurrent_[id] = current;
        return;
    }
    if (previous == current) return;
    auto &undo = undoHistory_[id];
    undo.append(previous);
    while (undo.size() > 60) undo.removeFirst();
    redoHistory_[id].clear();
    historyCurrent_[id] = current;
}

void EditorDock::applyHistory(bool undo) {
    if (!currentState_) return;
    if (historyTimer_ && historyTimer_->isActive()) {
        historyTimer_->stop();
        commitHistory();
    }

    QString id;
    QString current;
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        id = currentState_->id;
        current = serializeRegions(currentState_->regions);
    }
    QString target;
    if (undo) {
        auto &stack = undoHistory_[id];
        if (stack.isEmpty()) {
            status_->setText("Нет действий для отмены.");
            return;
        }
        redoHistory_[id].append(current);
        target = stack.takeLast();
    } else {
        auto &stack = redoHistory_[id];
        if (stack.isEmpty()) {
            status_->setText("Нет действий для повтора.");
            return;
        }
        undoHistory_[id].append(current);
        target = stack.takeLast();
    }

    const QVector<Region> restored = deserializeRegions(target);
    {
        std::lock_guard<std::mutex> lock(currentState_->mutex);
        currentState_->regions = restored;
        ++currentState_->revision;
    }
    historyCurrent_[id] = target;
    saveStateToObs(currentState_);
    refreshRegionList();
    refreshControls();
    canvas_->update();
    status_->setText(undo ? "Последнее действие отменено." : "Действие повторено.");
}
}
