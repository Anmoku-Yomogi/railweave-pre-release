#pragma once

#include "gui/PanelRefresh.h"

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
class QTableWidget;

namespace topodia::gui {

class QtSessionBridge;

class BatchGeneratePanel : public QWidget {
    Q_OBJECT

public:
    explicit BatchGeneratePanel(QtSessionBridge* bridge,
                                const core::TrainID& initialBaseTrainId = {},
                                bool embeddedMode = false, QWidget* parent = nullptr,
                                PanelMode mode = PanelMode::Standalone);
    void ensureCurrent() const { refreshState_.ensure(); }
    void syncBaseTrain(const core::TrainID& trainId);
    void setBaseTrainId(const core::TrainID& trainId);
    core::TrainID currentBaseTrainId() const;
    void refreshFromDocument();
    bool executeGeneration();
    QTableWidget* previewTable() const { refreshState_.ensure(); return previewTable_; }
    QLabel* previewSummaryLabel() const { refreshState_.ensure(); return previewSummaryLabel_; }
    QLabel* previewRiskLabel() const { refreshState_.ensure(); return previewRiskLabel_; }
    QComboBox* rangeModeCombo() const { return rangeModeCombo_; }
    QSpinBox* countSpinBox() const { return countSpin_; }
    QPushButton* generateButton() const { refreshState_.ensure(); return generateBtn_; }
    QPushButton* renumberButton() const { return renumberBtn_; }

    const std::vector<core::TrainID>& generatedTrainIds() const { return generatedTrainIds_; }
    QPushButton* suggestSlotButton() const { return suggestSlotBtn_; }
    QCheckBox* markBaseTemplateCheckBox() const { return markBaseTemplateCheck_; }

signals:
    void trainsGenerated(const std::vector<topodia::core::TrainID>& ids);
    void reverseReturnRequested();
    void batchRenumberRequested();
    void baseTrainSelected(const topodia::core::TrainID& id);
    void validityChanged(bool valid);

private slots:
    void onBaseTrainChanged();
    void onManageRanges();
    void onSuggestConflictFreeSlot();
    void updatePreview();


private:
    void buildUi(bool embeddedMode);
    QComboBox* rangeModeCombo_ = nullptr;
    QSpinBox* countSpin_ = nullptr;
    QTableWidget* previewTable_ = nullptr;
    QLabel* previewRiskLabel_ = nullptr;
    QPushButton* generateBtn_ = nullptr;
    QPushButton* renumberBtn_ = nullptr;
    core::ServiceTime start_, end_;
    int64_t interval_ = 0;
    int slotCount_ = 0;
    void populateBaseTrains(const core::TrainID& preferredId);
    void populateNumberRanges();

    PanelRefresh refreshState_;
    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    core::TrainID preferredBaseId_;
    bool resetBase_ = true;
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

class BatchGenerateTrainsDialog : public QDialog {
    Q_OBJECT
public:
    explicit BatchGenerateTrainsDialog(QtSessionBridge* bridge,
                                       const core::TrainID& initialBaseTrainId = {},
                                       QWidget* parent = nullptr);
    const std::vector<core::TrainID>& generatedTrainIds() const { return generatedTrainIds_; }
    QPushButton* suggestSlotButton() const { return panel_->suggestSlotButton(); }
    QCheckBox* markBaseTemplateCheckBox() const { return panel_->markBaseTemplateCheckBox(); }

private slots:
    void onAcceptClicked();

private:
    BatchGeneratePanel* panel_;
    std::vector<core::TrainID> generatedTrainIds_;
};

}  // namespace topodia::gui
