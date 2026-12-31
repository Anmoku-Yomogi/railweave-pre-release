#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "core/Persistence.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace topodia::app {

/// 纯 C++ 编辑器会话管理：持有工程文档、撤销重做栈、脏状态、活动布局及事件分发。
class ProjectSession {
public:
    static constexpr const char* kDefaultLayoutId = "layout_default";
    static constexpr const char* kDefaultLayoutName = "默认布局";

    using EventCallback = std::function<void(const std::vector<core::DataChangedEvent>&)>;
    using ResetCallback = std::function<void()>;
    using StateChangedCallback = std::function<void()>;

    ProjectSession();

    /// RAII 嵌套批量更新守卫：在作用域内缓存 DataChangedEvent，最外层析构时去重合并为单次通知。
    class BatchUpdateGuard {
    public:
        explicit BatchUpdateGuard(ProjectSession& session) : session_(session) {
            session_.beginBatchUpdate();
        }
        ~BatchUpdateGuard() { session_.endBatchUpdate(); }

        BatchUpdateGuard(const BatchUpdateGuard&) = delete;
        BatchUpdateGuard& operator=(const BatchUpdateGuard&) = delete;
        BatchUpdateGuard(BatchUpdateGuard&&) = delete;
        BatchUpdateGuard& operator=(BatchUpdateGuard&&) = delete;

    private:
        ProjectSession& session_;
    };

    bool inBatchUpdate() const { return batchDepth_ > 0; }

    // --- 工程生命周期 ---
    void newProject();
    void loadDocument(core::ProjectDocument doc, bool markAsDirty = true);
    core::OperationResult<persistence::LoadResult> loadFromFile(const std::string& filePath);
    core::OperationResult<void> save();
    core::OperationResult<void> saveAs(const std::string& filePath);

    core::OperationResult<void> saveRecoverySnapshot() const;
    bool hasRecoverySnapshot() const;
    core::OperationResult<void> removeRecoverySnapshot() const;

    // --- 命令执行与撤销重做 ---
    core::OperationResult<void> execute(std::unique_ptr<EditorCommand> cmd,
                                        bool allowMerge = true);
    core::OperationResult<void> undo();
    core::OperationResult<void> redo();

    bool canUndo() const { return !recoveryRequired_ && cursor_ > 0; }
    bool canRedo() const { return !recoveryRequired_ && cursor_ < stack_.size(); }
    std::string undoText() const;
    std::string redoText() const;
    std::vector<std::string> historyDescriptions() const;
    std::size_t currentHistoryIndex() const { return cursor_; }

    // --- 状态与访问 ---
    /// 补偿失败后文档可能不完整。只允许通过新建或成功替换文档解除保护。
    bool recoveryRequired() const { return recoveryRequired_; }
    static constexpr const char* kRecoveryMessage =
        "操作未能完整回滚，已停止编辑和保存。请重新打开工程或新建工程，已有自动恢复快照将保留。";
    bool isDirty() const { return dirtyOverride_ || (cursor_ != savedCursor_); }
    void markDirty();

    const std::string& filePath() const { return filePath_; }
    void setFilePath(std::string path);
    const core::ProjectDocument& document() const { return doc_; }
    core::ProjectDocument& mutableDocumentUnchecked();

    const core::LayoutID& activeLayoutId() const { return activeLayoutId_; }
    const core::NetworkLayout* activeLayout() const;
    core::OperationResult<void> setActiveLayout(const core::LayoutID& layoutId);

    /// 生成在当前工程中不冲突的稳定唯一 ID。
    std::string generateId(const std::string& prefix);

    /// 分级校验快捷入口。
    std::vector<core::ValidationResult> validateAll(bool includeBusinessWarnings = false) const;

    // --- 观察者回调 ---
    void setEventCallback(EventCallback cb) { eventCallback_ = std::move(cb); }
    void setResetCallback(ResetCallback cb) { resetCallback_ = std::move(cb); }
    void setStateChangedCallback(StateChangedCallback cb) { stateChangedCallback_ = std::move(cb); }

private:
    friend class BatchUpdateGuard;

    void beginBatchUpdate();
    void endBatchUpdate();
    void ensureValidActiveLayout();
    core::OperationResult<void> handleCommandFailure(core::OperationResult<void> failure);
    void notifyEvents(const std::vector<core::DataChangedEvent>& events);
    void notifyReset();
    void notifyStateChanged();

    core::ProjectDocument doc_;
    std::string filePath_;
    core::LayoutID activeLayoutId_;

    std::vector<std::unique_ptr<EditorCommand>> stack_;
    std::size_t cursor_ = 0;
    std::size_t savedCursor_ = 0;
    bool dirtyOverride_ = false;
    bool recoveryRequired_ = false;
    uint64_t nextIdCounter_ = 1;
    std::size_t batchDepth_ = 0;
    std::vector<core::DataChangedEvent> pendingBatchEvents_;

    EventCallback eventCallback_;
    ResetCallback resetCallback_;
    StateChangedCallback stateChangedCallback_;
};

using BatchUpdateGuard = ProjectSession::BatchUpdateGuard;

}  // namespace topodia::app
