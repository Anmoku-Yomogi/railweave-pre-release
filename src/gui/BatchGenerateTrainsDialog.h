#pragma once

#include "core/Data.h"

#include <QDialog>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;

namespace railweave::gui {

class QtSessionBridge;

/// 按时段与发车间隔批量生成子车次对话框（支持顺延车次号/按号段分配/自定义前缀、模板模式与同步选项）。
class BatchGenerateTrainsDialog : public QDialog {
    Q_OBJECT

public:
    explicit BatchGenerateTrainsDialog(QtSessionBridge* bridge,
                                       const core::TrainID& initialBaseTrainId = {},
                                       QWidget* parent = nullptr);

    const std::vector<core::TrainID>& generatedTrainIds() const { return generatedTrainIds_; }
    QPushButton* suggestSlotButton() const { return suggestSlotBtn_; }
    QCheckBox* markBaseTemplateCheckBox() const { return markBaseTemplateCheck_; }

private slots:
    void onBaseTrainChanged();
    void onManageRanges();
    void onSuggestConflictFreeSlot();
    void updatePreview();
    void onAcceptClicked();

private:
    void buildUi();
    void populateBaseTrains(const core::TrainID& preferredId);
    void populateNumberRanges();

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    bool timeManuallyEdited_ = false;
    std::vector<core::TrainID> generatedTrainIds_;

    QComboBox* baseTrainCombo_ = nullptr;
    QLineEdit* startTimeEdit_ = nullptr;
    QPushButton* suggestSlotBtn_ = nullptr;
    QLineEdit* endTimeEdit_ = nullptr;
    QSpinBox* intervalMinSpin_ = nullptr;
    QSpinBox* intervalSecSpin_ = nullptr;

    QButtonGroup* modeGroup_ = nullptr;
    QRadioButton* modeSeqRadio_ = nullptr;
    QRadioButton* modeRangeRadio_ = nullptr;
    QRadioButton* modeCustomRadio_ = nullptr;
    QComboBox* rangeCombo_ = nullptr;
    QPushButton* manageRangesBtn_ = nullptr;
    QLineEdit* customPrefixEdit_ = nullptr;
    QSpinBox* customStartSeqSpin_ = nullptr;
    QSpinBox* seqStepSpin_ = nullptr;

    QCheckBox* markBaseTemplateCheck_ = nullptr;
    QCheckBox* syncChildrenCheck_ = nullptr;

    QLabel* previewSummaryLabel_ = nullptr;
    QLabel* previewSamplesLabel_ = nullptr;
};

}  // namespace railweave::gui
