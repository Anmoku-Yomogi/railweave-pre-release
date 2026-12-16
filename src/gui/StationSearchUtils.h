#pragma once

#include "core/Data.h"

#include <QDialog>
#include <QString>
#include <optional>
#include <unordered_map>

class QComboBox;
class QLineEdit;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace railweave::gui {

/// 生成带站名、副站名与规模等级标签的车站展示文本（便于子串模糊搜索）。
QString formatStationSearchLabel(const core::Station& st,
                                 const core::StationLevelConfig* levelConfig = nullptr);

/// 为车站下拉框配置可编辑模糊搜索补全（保留 Qt::UserRole 中的 StationID 与安全回退）。
void configureSearchableStationCombo(QComboBox* combo,
                                     const QString& placeholder = QStringLiteral("输入站名/副站名搜索..."));

/// 多条件车站筛选与选择对话框（按关键字、所属逻辑线路、车站规模等级与排序筛选）。
class StationPickerDialog : public QDialog {
    Q_OBJECT

public:
    StationPickerDialog(const core::RailwayNetwork& net,
                        const QString& title,
                        const core::StationID& initialStationId = {},
                        QWidget* parent = nullptr,
                        bool includeSignalBoxes = true);

    std::optional<core::StationID> selectedStationId() const;

    void setFilters(const QString& keyword,
                    const core::LineID& lineId = {},
                    int minLevel = 0);
    int visibleStationCount() const;

private slots:
    void repopulateTable();

private:
    void buildUi();

    const core::RailwayNetwork& net_;
    core::StationID initialStationId_;
    bool includeSignalBoxes_ = true;

    QLineEdit* searchEdit_ = nullptr;
    QTimer* searchDebounceTimer_ = nullptr;
    QComboBox* lineFilterCombo_ = nullptr;
    QSpinBox* minLevelSpin_ = nullptr;
    QComboBox* sortCombo_ = nullptr;
    QTableWidget* table_ = nullptr;
    std::unordered_map<core::StationID, QString> cachedStationLineLabels_;
};

/// 弹出车站多条件选择对话框并将所选车站同步回目标 QComboBox（按 Qt::UserRole 数据匹配）。
/// 返回 true 表示用户确认并选中了有效车站，false 表示取消或未选中。
bool pickStationIntoCombo(const core::RailwayNetwork& net,
                          QComboBox* targetCombo,
                          const QString& title,
                          QWidget* parent = nullptr,
                          bool includeSignalBoxes = true);

}  // namespace railweave::gui
