#pragma once

#include "core/Data.h"

#include <QDialog>
#include <array>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QRadioButton;

namespace railweave::gui {

/// 车站 0–10 级规模名称配置对话框。
class StationLevelConfigDialog : public QDialog {
    Q_OBJECT

public:
    explicit StationLevelConfigDialog(const core::StationLevelConfig& current,
                                      QWidget* parent = nullptr);

    core::StationLevelConfig resultConfig() const;

private slots:
    void restoreDefaults();

private:
    std::array<QLineEdit*, 11> edits_{};
};

/// 新建区间选项对话框。
class CreateSectionDialog : public QDialog {
    Q_OBJECT

public:
    enum class Mode {
        Bidirectional,
        DoubleTrack,
        ForwardOnly,
        BackwardOnly
    };

    CreateSectionDialog(const core::RailwayNetwork& net,
                        const core::StationID& fromId,
                        const core::StationID& toId,
                        const core::SectionNetID& defaultNetId,
                        QWidget* parent = nullptr);

    Mode selectedMode() const;
    core::SectionNetID selectedNetId() const;
    std::string sectionName() const;
    std::optional<core::Duration> baseRunTime() const;

private:
    QRadioButton* radioBi_ = nullptr;
    QRadioButton* radioDouble_ = nullptr;
    QRadioButton* radioFwd_ = nullptr;
    QRadioButton* radioBwd_ = nullptr;
    QComboBox* netCombo_ = nullptr;
    QLineEdit* nameEdit_ = nullptr;
    QLineEdit* runTimeEdit_ = nullptr;
};

/// 删除确认对话框：清晰区分“从当前布局隐藏”与“彻底删除实体”。
class DeleteConfirmDialog : public QDialog {
    Q_OBJECT

public:
    enum class Action {
        Cancel,
        HideFromLayout,
        DeleteEntity
    };

    DeleteConfirmDialog(const QString& title,
                        const QString& targetSummary,
                        const QString& impactDetails,
                        bool allowDeleteLinesOption,
                        QWidget* parent = nullptr);

    Action chosenAction() const { return action_; }
    bool deleteAffectedLines() const;

private:
    Action action_ = Action::Cancel;
    QCheckBox* deleteLinesCheck_ = nullptr;
};

}  // namespace railweave::gui
