#pragma once

#include "core/Data.h"

#include <QWidget>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>

class QCheckBox;
class QFrame;
class QLabel;
class QLineEdit;
class QMenu;
class QPushButton;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace railweave::gui {

class QtSessionBridge;

/// 列车筛选条件（供车次选择器与列车总览列表共用）。
struct TrainFilterCriteria {
    std::optional<core::LineID> lineId;
    std::optional<int> typeLevel;
    std::optional<core::NumberRangeID> numberRangeId;

    bool isActive() const {
        return lineId.has_value() || typeLevel.has_value() || numberRangeId.has_value();
    }

    void clear() {
        lineId.reset();
        typeLevel.reset();
        numberRangeId.reset();
    }

    bool operator==(const TrainFilterCriteria& o) const {
        return lineId == o.lineId && typeLevel == o.typeLevel && numberRangeId == o.numberRangeId;
    }
    bool operator!=(const TrainFilterCriteria& o) const { return !(*this == o); }
};

/// 预建线路区间/车站集合缓存，避免批量筛选列车时重复线性遍历 Line::sectionIds / Line::stationIds。
struct TrainFilterPrecomputed {
    bool hasLine = false;
    bool lineValid = false;
    std::unordered_set<core::SectionID> lineSectionIds;
    std::unordered_set<core::StationID> lineStationIds;
};

TrainFilterPrecomputed buildTrainFilterPrecomputed(const core::ProjectDocument& doc,
                                                   const TrainFilterCriteria& criteria);

/// 工具函数：获取种别实际生效等级、号段匹配与综合筛选判定。
int effectiveTrainTypeLevel(const core::ProjectDocument& doc, const core::TrainTypeID& typeId);
bool trainMatchesNumberRange(const std::string& trainNumber, const core::TrainNumberRange& range);
bool trainMatchesCriteria(const core::ProjectDocument& doc,
                          const core::Train& tr,
                          const TrainFilterCriteria& criteria,
                          const TrainFilterPrecomputed* precomputed = nullptr);
QString formatTrainFilterSummary(const core::ProjectDocument& doc,
                                 const TrainFilterCriteria& criteria);

/// 构建漏斗筛选菜单（按线路 / 按种别等级 / 按车次号段 / 清除筛选）。
void populateTrainFilterMenu(QMenu* menu,
                             const core::ProjectDocument& doc,
                             const TrainFilterCriteria& current,
                             const std::function<void(TrainFilterCriteria)>& onChanged);

/// 分级折叠与多维筛选车次选择器（父种别 -> 子种别 -> 基底车次 -> 派生车次，受控高度不遮屏）。
class TrainPickerWidget : public QWidget {
    Q_OBJECT

public:
    explicit TrainPickerWidget(QtSessionBridge* bridge, QWidget* parent = nullptr);

    void setRequireValidRoute(bool required);
    bool requireValidRoute() const { return requireValidRoute_; }

    void setEmptyPlaceholder(const QString& text);
    void refresh();

    const core::TrainID& currentTrainId() const { return currentTrainId_; }
    void setCurrentTrainId(const core::TrainID& trainId, bool emitSignal = false);

    const TrainFilterCriteria& filterCriteria() const { return criteria_; }
    void setFilterCriteria(const TrainFilterCriteria& criteria);

    void setFoldDerivedTrains(bool fold);
    bool foldDerivedTrains() const;

    void expandAllGroups();
    void collapseSubTypesOnly();
    void collapseAllGroups();

    // 供交互与冒烟测试使用的控件访问器
    QToolButton* pickerButton() const { return pickerBtn_; }
    QToolButton* filterButton() const { return filterBtn_; }
    QFrame* popupFrame() const { return popup_; }
    QTreeWidget* popupTree() const { return tree_; }
    QLineEdit* popupSearchEdit() const { return searchEdit_; }
    QCheckBox* foldDerivedCheck() const { return foldDerivedCheck_; }

signals:
    void currentTrainChanged(const core::TrainID& trainId);

private:
    void buildUi();
    void updateBarDisplay();
    void repopulateTree();
    void showPopup();
    void focusCurrentInTree();
    QString formatTrainLabel(const core::ProjectDocument& doc, const core::Train& tr) const;

    QtSessionBridge* bridge_ = nullptr;
    bool requireValidRoute_ = false;
    bool populating_ = false;
    core::TrainID currentTrainId_;
    TrainFilterCriteria criteria_;
    QString emptyPlaceholder_;

    QToolButton* pickerBtn_ = nullptr;
    QToolButton* filterBtn_ = nullptr;

    QFrame* popup_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QPushButton* expandAllBtn_ = nullptr;
    QPushButton* collapseSubBtn_ = nullptr;
    QPushButton* collapseAllBtn_ = nullptr;
    QCheckBox* foldDerivedCheck_ = nullptr;
    QWidget* filterBadgeBar_ = nullptr;
    QLabel* filterBadgeLabel_ = nullptr;
    QToolButton* clearFilterBtn_ = nullptr;
    QTreeWidget* tree_ = nullptr;
};

}  // namespace railweave::gui
