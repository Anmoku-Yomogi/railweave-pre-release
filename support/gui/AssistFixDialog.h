#pragma once

#include "core/Data.h"
#include "gui/SupportExtension.h"
#include "support/logic/AssistScheduler.h"
#include "logic/ConflictChecker.h"

#include <QDialog>
#include <QString>
#include <vector>

class QCheckBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTableWidget;
class QTextEdit;

namespace railweave::gui {

class QtSessionBridge;

/// 智能冲突消解方案选择与一步撤销应用对话框。
class AssistFixDialog : public QDialog {
    Q_OBJECT

public:
    AssistFixDialog(QtSessionBridge* bridge,
                    const logic::GlobalConflict& conflict,
                    const logic::ConflictCheckOptions& checkOpts = {},
                    QWidget* parent = nullptr);

    AssistFixDialog(const SupportAssistFixHost& host,
                    const logic::GlobalConflict& conflict,
                    const logic::ConflictCheckOptions& checkOpts = {});
    ~AssistFixDialog() override;
    void setTargetConflict(const logic::GlobalConflict& conflict,
                           const logic::ConflictCheckOptions& checkOpts = {});
    void setHost(const SupportAssistFixHost& host);
    bool isProposalsStale() const { return proposalsStale_; }
    void done(int result) override;
    int proposalCount() const;
    bool applyProposalAt(int index);
    void setTrainLocked(const core::TrainID& trainId, bool locked);
    void recomputeProposals();
    QTableWidget* proposalTable() const { return proposalTable_; }
    QCheckBox* nimbyCompatCheckBox() const { return nimbyCompatCheck_; }

private slots:
    void onLockChanged();
    void onProposalSelectionChanged();
    void onApplyClicked();

private:
    void buildUi();
    void resetConstraints();
    void clearPreview();
    void showDiff(const logic::ScheduleConflictDiff& diff);
    std::vector<logic::SchedulePreviewOverride> buildPreviewOverrides(
        const logic::FixProposal& prop) const;
    SupportAssistFixHost host_;
    bool proposalsStale_ = false;
    bool applyingProposal_ = false;
    bool previewActive_ = false;
    QLabel* staleBannerLabel_ = nullptr;
    QPushButton* recomputeBtn_ = nullptr;
    QLabel* conflictDiffSummaryLabel_ = nullptr;
    QListWidget* conflictDiffList_ = nullptr;
    std::vector<logic::GlobalConflict> displayedConflicts_;
    QString formatTrainTitle(const core::TrainID& trainId) const;
    QString formatConflictBanner() const;

    QtSessionBridge* bridge_ = nullptr;
    logic::GlobalConflict conflict_;
    logic::ConflictCheckOptions checkOpts_;
    std::vector<logic::FixProposal> proposals_;

    QLabel* bannerLabel_ = nullptr;
    QCheckBox* lockTrainACheck_ = nullptr;
    QCheckBox* lockTrainBCheck_ = nullptr;
    QCheckBox* nimbyCompatCheck_ = nullptr;
    QTableWidget* proposalTable_ = nullptr;
    QTextEdit* detailPreview_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
};

}  // namespace railweave::gui
