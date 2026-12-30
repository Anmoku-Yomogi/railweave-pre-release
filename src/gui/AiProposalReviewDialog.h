#pragma once
#include "app/AiBridgeService.h"
#include <QDialog>

class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;
class QTableWidget;
class QComboBox;
class QLabel;
class QTextEdit;

namespace topodia::gui {
class QtSessionBridge;
class AiMcpServer;
QIcon aiReviewIcon(app::AiReviewDotState state);
void setAiDraftDot(QWidget* host, app::AiReviewDotState state);

class AiProposalReviewDialog : public QDialog {
    Q_OBJECT
public:
    AiProposalReviewDialog(AiMcpServer* server, QtSessionBridge* bridge, QWidget* parent = nullptr);
signals:
    void jumpToProposalRequested(const QString& proposalId);
private:
    void refreshList();
    void refreshIndicators();
    void publishLocalChange();
    void reviewItem(QTreeWidgetItem* item);
    void jumpToCurrent();
    void selectProposal(int row);
    void applyEdits();
    void showSummary();
    void merge(bool all);
    AiMcpServer* server_;
    QtSessionBridge* bridge_;
    QTreeWidget* tree_;
    QLabel* counts_;
    QSize expandedSize_;
    QLabel* title_;
    QTextEdit* summary_;
    QWidget* fields_;
    QLineEdit *number_, *name_, *formation_;
    QComboBox* type_;
    QTableWidget* table_;
    app::AiChangeProposal current_;
    bool loading_ = false;
    bool publishingEdit_ = false;
    bool invalidTime_ = false;
};
}  // namespace topodia::gui
