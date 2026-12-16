#pragma once

#include "core/Data.h"

#include <QColor>
#include <QRectF>
#include <QString>
#include <QWidget>
#include <cstdint>
#include <vector>

class QCheckBox;
class QComboBox;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QScrollArea;
class QToolButton;

namespace railweave::gui {

class QtSessionBridge;

/// 日式车站时刻表单个发车/到站单元格数据。
struct StationTimetableCell {
    QString trainId;
    QString occurrenceId;
    QString trainNumber;
    QString typeShortName;
    QColor typeColor;
    QString destinationName;
    QString directionLabel;
    QString platform;
    QString arrivalText;
    QString departureText;
    int hour = 0;
    int minute = 0;
    int64_t displaySeconds = 0;
    bool isPass = false;
    bool isTerminalArrival = false;
};

/// 日式车站时刻表自绘控件（按小时分栏展示种别简称、分钟、终到站并支持悬停提示与双击编辑）。
class JapaneseStationTimetableWidget : public QWidget {
    Q_OBJECT

public:
    explicit JapaneseStationTimetableWidget(QWidget* parent = nullptr);

    void setTimetableData(const QString& headerTitle,
                          std::vector<StationTimetableCell> cells);
    void setMinViewportWidth(int width);

    int hourRowCount() const { return hourRowCount_; }
    int entryCount() const { return static_cast<int>(cells_.size()); }
    const std::vector<StationTimetableCell>& cells() const { return cells_; }
    bool triggerDoubleClickFirstEntry();

signals:
    void entryDoubleClicked(const QString& trainId, const QString& occurrenceId);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    struct CellHitBox {
        std::size_t cellIndex = 0;
        QRectF rect;
    };

    void rebuildLayout();
    int hitTestCell(const QPoint& pos) const;
    static QString buildCellTooltip(const StationTimetableCell& cell);

    QString headerTitle_;
    std::vector<StationTimetableCell> cells_;
    std::vector<int> hours_;
    std::vector<CellHitBox> hitBoxes_;
    int hourRowCount_ = 0;
    int maxCellsPerHour_ = 0;
    int minViewportWidth_ = 320;
    int hoverIndex_ = -1;
    int selectedIndex_ = -1;
};

/// 车站时刻表只读查询面板（按站查询并以日式时刻表形式展示全部停站/发车记录，支持双击联动打开时刻表编辑器）。
class StationTimetablePage : public QWidget {
    Q_OBJECT

public:
    explicit StationTimetablePage(QtSessionBridge* bridge, QWidget* parent = nullptr);

    JapaneseStationTimetableWidget* timetableWidget() const { return timetableWidget_; }
    core::StationID selectedStationId() const;

public slots:
    void refresh();
    void selectStation(const core::StationID& stationId);

signals:
    void openTrainTimetableRequested(const QString& trainId, const QString& occurrenceId);

protected:
    void resizeEvent(QResizeEvent* event) override;

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onFilterChanged();
    void onEntryDoubleClicked(const QString& trainId, const QString& occurrenceId);

private:
    void buildUi();
    void populateStationAndFilters(const core::ProjectDocument& doc);
    void populateTable(const core::ProjectDocument& doc);

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;

    QComboBox* stationCombo_ = nullptr;
    QToolButton* stationPickBtn_ = nullptr;
    QComboBox* dirFilterCombo_ = nullptr;
    QComboBox* typeFilterCombo_ = nullptr;
    QCheckBox* showPassCheck_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    JapaneseStationTimetableWidget* timetableWidget_ = nullptr;
};

}  // namespace railweave::gui
