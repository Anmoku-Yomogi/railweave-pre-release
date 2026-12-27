#pragma once
#include "app/AiBridgeService.h"
#include <QDialog>

class QLineEdit;
class QListWidget;
class QTableWidget;
class QComboBox;
class QLabel;
class QTextEdit;

namespace railweave::gui {
class QtSessionBridge;
class AiMcpServer;
class AiProposalReviewDialog : public QDialog {
    Q_OBJECT
public:
    AiProposalReviewDialog(AiMcpServer* server, QtSessionBridge* bridge, QWidget* parent = nullptr);
private:
    void refreshList();
    void selectProposal(int row);
    void applyEdits();
    void showSummary();
    void merge(bool all);
    AiMcpServer* server_;
    QtSessionBridge* bridge_;
    QListWidget* list_;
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
}  // namespace railweave::gui
