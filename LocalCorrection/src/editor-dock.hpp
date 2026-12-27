#pragma once
#include "region-model.hpp"
#include <QWidget>
#include <QRectF>
#include <QVector>
#include <QHash>
#include <QStringList>
#include <functional>

class QComboBox;
class QListWidget;
class QSlider;
class QLabel;
class QTimer;
class QCheckBox;
class QPushButton;

namespace lc {
class RegionCanvas final : public QWidget {
public:
    explicit RegionCanvas(QWidget *parent = nullptr);
    void setState(const FilterStatePtr &state);
    void setRegionIndex(int index);
    void setPenMode(bool enabled);
    std::function<void()> onChanged;
    std::function<void(const QString &)> onMessage;
    std::function<void(int)> onRegionCreated;

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    QPointF toNormalized(const QPointF &point) const;
    QPointF fromNormalized(const QPointF &point) const;
    QRectF contentRect() const;
    FilterStatePtr state_;
    int regionIndex_ = -1;
    bool penMode_ = true;
    bool dragging_ = false;
    int draggedAnchor_ = -1;
    int draggedContour_ = -1;
    int draggedHandle_ = 0; // 0 = anchor, 1 = incoming handle, 2 = outgoing handle.
};

class EditorDock final : public QWidget {
public:
    explicit EditorDock(QWidget *parent = nullptr);
    void refreshTargets();
    void refreshCurrentState();

private:
    void setCurrentState(const FilterStatePtr &state);
    void refreshRegionList();
    void refreshControls();
    void markChanged(bool save = true);
    Region *selectedRegionLocked(FilterState &state);
    void addRegion();
    void deleteRegion();
    void duplicateRegion();
    void moveRegion(int direction);
    void addContour();
    void updateSelectedCorrection(const std::function<void(Correction &)> &fn);
    void commitHistory();
    void applyHistory(bool undo);

    QComboBox *targetCombo_ = nullptr;
    QListWidget *regionList_ = nullptr;
    RegionCanvas *canvas_ = nullptr;
    QLabel *status_ = nullptr;
    QCheckBox *enabled_ = nullptr;
    QCheckBox *invert_ = nullptr;
    QCheckBox *subtractContour_ = nullptr;
    QSlider *feather_ = nullptr;
    QSlider *opacity_ = nullptr;
    QSlider *brightness_ = nullptr;
    QSlider *contrast_ = nullptr;
    QSlider *saturation_ = nullptr;
    QSlider *temperature_ = nullptr;
    QSlider *hue_ = nullptr;
    QSlider *exposure_ = nullptr;
    QSlider *gamma_ = nullptr;
    QSlider *red_ = nullptr;
    QSlider *green_ = nullptr;
    QSlider *blue_ = nullptr;
    QSlider *sharpness_ = nullptr;
    QTimer *refreshTimer_ = nullptr;
    QTimer *saveTimer_ = nullptr;
    QTimer *historyTimer_ = nullptr;
    QHash<QString, QStringList> undoHistory_;
    QHash<QString, QStringList> redoHistory_;
    QHash<QString, QString> historyCurrent_;
    QVector<FilterStatePtr> states_;
    FilterStatePtr currentState_;
    int selectedRegion_ = -1;
    bool updatingUi_ = false;
    bool penMode_ = true;
};
}
