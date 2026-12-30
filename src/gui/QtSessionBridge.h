#pragma once

#include "app/ProjectSession.h"
#include "core/Data.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>
#include <optional>
#include <vector>

namespace topodia::gui {

/// 将纯 C++ ProjectSession 桥接为 Qt 信号槽接口，并托管周期性自动恢复快照。
class QtSessionBridge : public QObject {
    Q_OBJECT

public:
    explicit QtSessionBridge(QObject* parent = nullptr);

    app::ProjectSession& session() { return session_; }
    const app::ProjectSession& session() const { return session_; }
    const core::ProjectDocument& document() const { return session_.document(); }
    const core::NetworkLayout* activeLayout() const { return session_.activeLayout(); }
    core::LayoutID activeLayoutId() const { return session_.activeLayoutId(); }

    void newProject();
    core::OperationResult<persistence::LoadResult> loadFromFile(const QString& filePath);
    core::OperationResult<void> save();
    core::OperationResult<void> saveAs(const QString& filePath);

    core::OperationResult<void> execute(std::unique_ptr<app::EditorCommand> cmd,
                                        bool allowMerge = true);
    core::OperationResult<void> undo();
    core::OperationResult<void> redo();
    core::OperationResult<void> setActiveLayout(const QString& layoutId);

    static QString toQString(const std::string& s);
    static std::string fromQString(const QString& s);
    static QString formatDuration(core::Duration d);
    static std::optional<core::Duration> parseDuration(const QString& text);

signals:
    void dataChanged(const std::vector<topodia::core::DataChangedEvent>& events);
    void documentReset();
    void projectReplaced();
    void activeLayoutChanged(const QString& layoutId);
    void sessionStateChanged();
    void statusMessage(const QString& message, bool isError);

private slots:
    void onAutoRecoveryTimeout();

private:
    app::ProjectSession session_;
    bool switchingActiveLayout_ = false;
    QTimer recoveryTimer_;
};

}  // namespace topodia::gui
