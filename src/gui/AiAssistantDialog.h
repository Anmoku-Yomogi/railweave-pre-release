#pragma once
#include <QDialog>

namespace railweave::gui {
class AiMcpServer;
class AiAssistantDialog : public QDialog {
    Q_OBJECT
public:
    explicit AiAssistantDialog(AiMcpServer* server, QWidget* parent = nullptr);
};
}  // namespace railweave::gui
