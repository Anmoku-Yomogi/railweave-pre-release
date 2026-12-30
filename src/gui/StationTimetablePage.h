#pragma once

#include "gui/PanelRefresh.h"

#include "core/Data.h"

#include <QColor>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <map>
#include <set>
#include <QWidget>
#include <cstdint>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QVBoxLayout;
class QMenu;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QPushButton;
class QScrollArea;
class QToolButton;

namespace topodia::gui {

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
    QString corridorLabel;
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
    explicit StationTimetablePage(QtSessionBridge* bridge, QWidget* parent = nullptr,
        PanelMode mode = PanelMode::Standalone);
    void ensureCurrent() const { refreshState_.ensure(); }

    JapaneseStationTimetableWidget* timetableWidget() const { refreshState_.ensure(); return timetableWidget_; }
    core::StationID selectedStationId() const;
    struct StationViewState {
        core::StationID stationId;
        QString lineData{};
        QStringList selectedCorridors;
        QString typeData;
        bool showPass = false;
        bool hideTerminal = false;
        int scrollX = 0;
        int scrollY = 0;
    };
    StationViewState viewState() const;
    void restoreViewState(const StationViewState&);
    void setFullscreenMode(bool fullscreen);
    bool isFullscreenMode() const { return fullscreenMode_; }
    QComboBox* lineFilterCombo() const { refreshState_.ensure(); return lineFilterCombo_; }
    QToolButton* corridorFilterButton() const { return corridorFilterBtn_; }
    QMenu* corridorFilterMenu() const { refreshState_.ensure(); return corridorFilterMenu_; }
    QCheckBox* hideTerminalCheck() const { return hideTerminalCheck_; }
    QStringList availableCorridorKeys() const;
    QStringList selectedCorridorKeys() const;
    void setSelectedCorridorKeys(const QStringList& keys);
    QComboBox* typeFilterCombo() const { refreshState_.ensure(); return typeFilterCombo_; }
    QCheckBox* showPassCheck() const { return showPassCheck_; }
    QScrollArea* scrollArea() const { return scrollArea_; }
    QPushButton* fullscreenButton() const { return fullscreenBtn_; }

public slots:
    void refresh();
    void selectStation(const core::StationID& stationId);

signals:
    void fullscreenToggleRequested(bool fullscreen);
    void openTrainTimetableRequested(const QString& trainId, const QString& occurrenceId);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private slots:
    void onDataChanged(const std::vector<topodia::core::DataChangedEvent>& events);
    void onFilterChanged();
    void onEntryDoubleClicked(const QString& trainId, const QString& occurrenceId);

private:
    void buildUi();
    void updateFilterLayout();
    void updateLineFilterOptions(const core::ProjectDocument& doc, const QString& selection);
    void populateStationAndFilters(const core::ProjectDocument& doc);
    void populateTable(const core::ProjectDocument& doc);

    PanelRefresh refreshState_;
    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;

    QVBoxLayout* filterLayout_ = nullptr;
    bool wideFilterLayout_ = false;
    QLabel* stationLabel_ = nullptr;
    QComboBox* stationCombo_ = nullptr;
    QComboBox* lineFilterCombo_ = nullptr;
    struct LineNeighbors {
        std::set<core::StationID> next;
        std::set<core::StationID> prev;
    };
    std::map<QString, LineNeighbors> lineNeighbors_;
    QToolButton* stationPickBtn_ = nullptr;
    QToolButton* corridorFilterBtn_ = nullptr;
    QMenu* corridorFilterMenu_ = nullptr;
    QCheckBox* hideTerminalCheck_ = nullptr;
    core::StationID lastCorridorStationId_;
    std::set<QString> selectedCorridorKeys_;
    void updateCorridorMenu(const QList<QPair<QString, QString>>& options);
    QComboBox* typeFilterCombo_ = nullptr;
    bool fullscreenMode_ = false;
    QPushButton* fullscreenBtn_ = nullptr;
    QCheckBox* showPassCheck_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    JapaneseStationTimetableWidget* timetableWidget_ = nullptr;
};

}  // namespace topodia::gui
