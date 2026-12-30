#include "gui/AiAssistantDialog.h"

#include "gui/AiMcpServer.h"
#include "gui/AppSettings.h"
#include "gui/SupportExtension.h"
#include <QTabWidget>
#include <QApplication>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QClipboard>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

namespace topodia::gui {
AiAssistantDialog::AiAssistantDialog(AiMcpServer* server, QWidget* parent) : QDialog(parent) {
    setObjectName("dlgAiAssistant");
    setWindowTitle(tr("AI 服务设置与连接指南"));
    resize(740,680);
    auto* layout = new QVBoxLayout(this);
    auto* service = new QGroupBox(tr("本地 MCP 服务 · 仅限本机 127.0.0.1 · 首次默认关闭，开启后自动记住状态"));
    layout->addWidget(service);
    auto* form = new QFormLayout(service);
    const auto initial = server->isListening() ? server->config() : AiServerConfig::fromSettings();
    auto* status = new QLabel;
    auto* toggle = new QPushButton;
    toggle->setObjectName("btnAiToggleServer");
    form->addRow(status,toggle);
    auto* ports = new QHBoxLayout;
    auto* port = new QSpinBox;
    port->setRange(1024,65535);
    port->setValue(initial.port ? initial.port : 17890);
    auto* automatic = new QCheckBox(tr("自动分配空闲端口"));
    automatic->setChecked(!initial.port);
    ports->addWidget(port);
    ports->addWidget(automatic);
    form->addRow(tr("端口"),ports);
    auto* mode = new QComboBox;
    const bool support = isSupportEditionEnabled();
    mode->addItems({tr("仅只读查询"),support
        ? tr("允许提交修改提案（Support 含路网/站场/批量排图与消解，需人工审阅合并）")
        : tr("允许提交修改提案（Free 限单车次，需人工审阅合并）")});
    mode->setCurrentIndex(initial.allowWriteProposals ? 1 : 0);
    form->addRow(tr("权限"),mode);
    auto* dangerous = new QCheckBox(tr("允许高危操作（解绑模板车次 / 批量删车等，合并需二次确认）"));
    dangerous->setObjectName("chkAiAllowDangerous");
    form->addRow(dangerous);
    dangerous->setVisible(support);
    dangerous->setEnabled(support && initial.allowWriteProposals);
    dangerous->setChecked(support && initial.allowDangerousOperations);
    auto* tokens = new QHBoxLayout;
    auto* token = new QLineEdit(initial.authToken);
    token->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    token->setMaxLength(256);
    auto* copyToken = new QPushButton(tr("复制令牌"));
    auto* refresh = new QPushButton(tr("刷新令牌"));
    tokens->addWidget(token);
    tokens->addWidget(copyToken);
    tokens->addWidget(refresh);
    form->addRow(tr("令牌"),tokens);
    auto* skip = new QCheckBox(tr("本机免令牌（兼容旧客户端，允许本机其他程序访问工程）"));
    skip->setObjectName("chkAiNoAuth");
    skip->setChecked(!initial.requireAuth);
    form->addRow(skip);

    auto* tabs = new QTabWidget;
    tabs->setObjectName("aiConnectTabs");
    layout->addWidget(tabs,1);
    auto* recommended = new QWidget;
    tabs->addTab(recommended,tr("一键让 AI 自动接入（推荐）"));
    auto* guide = new QVBoxLayout(recommended);
    guide->addWidget(new QLabel(tr("复制下方提示词并粘贴到支持 MCP 的 AI 对话窗口，让 AI 自行配置连接并验证连通性。")));
    auto* shortcuts = new QHBoxLayout;
    auto* copyPrompt = new QPushButton(tr("一键复制给 AI 自动接入"));
    copyPrompt->setObjectName("btnCopyAiAutoPrompt");
    copyPrompt->setDefault(true);
    shortcuts->addWidget(copyPrompt,1);
    auto* context = new QPushButton(tr("复制精简工程上下文"));
    shortcuts->addWidget(context);
    guide->addLayout(shortcuts);
    auto* prompt = new QPlainTextEdit;
    prompt->setObjectName("aiAutoInstallPrompt");
    prompt->setReadOnly(true);
    guide->addWidget(prompt,1);
    auto* clients = new QWidget;
    tabs->addTab(clients,tr("手动配置（JSON / YAML）"));
    auto* box = new QVBoxLayout(clients);
    auto* actions = new QHBoxLayout;
    auto* kind = new QComboBox;
    kind->addItems({tr("通用 MCP (Streamable HTTP)"),"Claude Desktop / Cursor","Antigravity","Streamable HTTP (YAML)"});
    auto* copy = new QPushButton(tr("一键复制手动配置"));
    copy->setObjectName("btnCopyAiConfig");
    actions->addWidget(kind,1);
    actions->addWidget(copy);
    box->addLayout(actions);
    auto* snippet = new QPlainTextEdit;
    snippet->setObjectName("aiClientConfig");
    snippet->setReadOnly(true);
    box->addWidget(snippet,1);
    box->addWidget(new QLabel(tr("将配置加入客户端的 MCP 设置。配置可能包含令牌，请勿公开分享。")));

    auto* logs = new QTableWidget(0,5);
    logs->setHorizontalHeaderLabels({tr("时间"),tr("工具或方法"),tr("状态"),tr("耗时"),tr("摘要")});
    logs->setEditTriggers(QAbstractItemView::NoEditTriggers);
    logs->verticalHeader()->hide();
    logs->horizontalHeader()->setStretchLastSection(true);
    logs->setColumnWidth(1,230);
    logs->setColumnWidth(2,65);
    layout->addWidget(new QLabel(tr("最近调用日志（最多 100 条）")));
    layout->addWidget(logs,1);
    auto* bottom = new QHBoxLayout;
    auto* clear = new QPushButton(tr("清空日志"));
    auto* close = new QPushButton(tr("关闭"));
    bottom->addWidget(clear);
    bottom->addStretch();
    bottom->addWidget(close);
    layout->addLayout(bottom);

    auto config = [=] {
        return AiServerConfig{quint16(automatic->isChecked() ? 0 : port->value()),!skip->isChecked(),
                              token->text().trimmed(),mode->currentIndex() == 1,
                              support && mode->currentIndex() == 1 && dangerous->isChecked(),
                              AppSettings::instance().aiServerEnabled()};
    };
    auto update = [=] {
        bool running = server->isListening();
        toggle->setText(running ? tr("停止服务") : tr("启动服务"));
        status->setText(running ? tr("运行中 · %1").arg(server->serverPort()) : tr("已关闭"));
        automatic->setEnabled(!running);
        port->setEnabled(!running && !automatic->isChecked());
        token->setEnabled(!skip->isChecked());
        copyToken->setEnabled(!skip->isChecked());
        const bool ready = running || !automatic->isChecked();
        copyPrompt->setEnabled(ready);
        prompt->setPlainText(!ready ? tr("启动服务后生成带实际端口的自动接入提示词") :
            running ? server->buildAutoInstallPrompt() : AiMcpServer::autoInstallPrompt(config(),support));
        copy->setEnabled(ready);
        snippet->setPlainText(!ready ? tr("启动服务后显示自动分配的端口。") :
            running ? server->buildClientConfigSnippet(kind->currentText()) :
                      AiMcpServer::clientConfigSnippet(kind->currentText(),config()));
    };
    auto apply = [=] {
        if (token->text().trimmed().isEmpty()) token->setText(AppSettings::generateAiToken());
        auto settings = config();
        settings.save();
        if (server->isListening()) {
            QString error;
            if (!server->start(settings,&error)) QMessageBox::warning(this,tr("无法更新服务"),error);
        }
        update();
    };
    connect(toggle,&QPushButton::clicked,this,[=] {
        if (server->isListening()) {
            AppSettings::instance().setAiServerEnabled(false);
            return server->stop();
        }
        apply();
        QString error;
        auto cfg = config();
        cfg.enabled = true;
        if (server->start(cfg,&error)) AppSettings::instance().setAiServerEnabled(true);
        else QMessageBox::warning(this,tr("无法启动服务"),error);
    });
    connect(server,&AiMcpServer::listeningChanged,this,[=] {
        QSignalBlocker blockMode(mode), blockDanger(dangerous);
        const auto& cfg = server->config();
        mode->setCurrentIndex(cfg.allowWriteProposals ? 1 : 0);
        dangerous->setEnabled(support && cfg.allowWriteProposals);
        dangerous->setChecked(support && cfg.allowDangerousOperations);
        update();
    });
    connect(kind,&QComboBox::currentIndexChanged,this,update);
    connect(port,&QSpinBox::valueChanged,this,apply);
    connect(automatic,&QCheckBox::toggled,this,apply);
    connect(skip,&QCheckBox::toggled,this,apply);
    auto applyPermissions = [=] {
        server->applyPermissionConfig(mode->currentIndex() == 1,support && dangerous->isChecked());
    };
    connect(mode,&QComboBox::currentIndexChanged,this,applyPermissions);
    connect(dangerous,&QCheckBox::toggled,this,applyPermissions);
    connect(token,&QLineEdit::editingFinished,this,apply);
    connect(refresh,&QPushButton::clicked,this,[=] { token->setText(AppSettings::generateAiToken()); apply(); });
    connect(copyToken,&QPushButton::clicked,this,[=] { QApplication::clipboard()->setText(token->text()); });
    connect(copyPrompt,&QPushButton::clicked,this,[=] { QApplication::clipboard()->setText(prompt->toPlainText()); });
    connect(copy,&QPushButton::clicked,this,[=] { QApplication::clipboard()->setText(snippet->toPlainText()); });
    connect(context,&QPushButton::clicked,this,[=] { QApplication::clipboard()->setText(server->compactContext()); });
    connect(clear,&QPushButton::clicked,server,&AiMcpServer::clearLogs);
    connect(close,&QPushButton::clicked,this,&QDialog::accept);
    auto showLogs = [=] {
        logs->setRowCount(0);
        for (const auto& log : server->logs()) {
            const int row = logs->rowCount();
            logs->insertRow(row);
            int col = 0;
            for (auto& text : QStringList{log.time,log.method,QString::number(log.status),
                                          QString::number(log.elapsedMs) + " ms",log.summary})
                logs->setItem(row,col++,new QTableWidgetItem(text));
        }
        logs->scrollToBottom();
    };
    connect(server,&AiMcpServer::logAppended,this,showLogs);
    showLogs();
    update();
}
}  // namespace topodia::gui
