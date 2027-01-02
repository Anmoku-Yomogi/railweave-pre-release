#include "app/ProjectSession.h"
#include "app/ImportCommitProbe.h"
#include "app/TrainCommands.h"
#include "core/Validation.h"

#include <algorithm>
#include <stdexcept>

namespace topodia::app {

using namespace topodia::core;
using namespace topodia::persistence;

static OperationResult<void> recoveryError() {
    return OperationResult<void>::fail(EditorCommand::kRecoveryFailed, ProjectSession::kRecoveryMessage);
}

OperationResult<void> ProjectSession::handleCommandFailure(OperationResult<void> failure) {
    if (failure.errorCode == EditorCommand::kRecoveryFailed) {
        recoveryRequired_ = true;
        dirtyOverride_ = true;
        pendingBatchEvents_.clear();
        failure.errorMessage = std::string(kRecoveryMessage) + failure.errorMessage;
        notifyStateChanged();
    }
    return failure;
}

ProjectSession::ProjectSession() {
    newProject();
}

void ProjectSession::newProject() {
    doc_ = ProjectDocument{};

    NetworkLayout defaultLayout;
    defaultLayout.id = kDefaultLayoutId;
    defaultLayout.name = kDefaultLayoutName;
    defaultLayout.newEntityPolicy = NewEntityPolicy::AutoAdd;
    doc_.networkLayouts.emplace(defaultLayout.id, std::move(defaultLayout));

    for (auto& tt : defaultTrainTypePresets()) {
        doc_.trainTypes.emplace(tt.id, std::move(tt));
    }
    for (auto& nr : defaultTrainNumberRanges()) {
        doc_.trainNumberRanges.emplace(nr.id, std::move(nr));
    }

    filePath_.clear();
    activeLayoutId_ = kDefaultLayoutId;
    stack_.clear();
    cursor_ = 0;
    savedCursor_ = 0;
    dirtyOverride_ = false;
    recoveryRequired_ = false;
    nextIdCounter_ = 1;
    pendingBatchEvents_.clear();

    notifyReset();
    notifyStateChanged();
}

void ProjectSession::loadDocument(ProjectDocument doc, bool markAsDirty) {
    doc_ = std::move(doc);
    filePath_.clear();

    if (doc_.networkLayouts.empty()) {
        NetworkLayout defaultLayout;
        defaultLayout.id = kDefaultLayoutId;
        defaultLayout.name = kDefaultLayoutName;
        doc_.networkLayouts.emplace(defaultLayout.id, std::move(defaultLayout));
    }

    if (doc_.networkLayouts.count(kDefaultLayoutId) > 0) {
        activeLayoutId_ = kDefaultLayoutId;
    } else {
        std::vector<LayoutID> ids;
        ids.reserve(doc_.networkLayouts.size());
        for (const auto& [lid, _] : doc_.networkLayouts) {
            ids.push_back(lid);
        }
        std::sort(ids.begin(), ids.end());
        activeLayoutId_ = ids.front();
    }

    stack_.clear();
    cursor_ = 0;
    savedCursor_ = 0;
    dirtyOverride_ = markAsDirty;
    recoveryRequired_ = false;
    nextIdCounter_ = 1;
    pendingBatchEvents_.clear();

    notifyReset();
    notifyStateChanged();
}

OperationResult<LoadResult> ProjectSession::loadFromFile(const std::string& filePath) {
    auto loadRes = ProjectParser::loadFromFile(filePath, true);
    if (!loadRes.success) {
        return loadRes;
    }

    doc_ = std::move(loadRes.value.document);
    filePath_ = filePath;

    if (doc_.networkLayouts.empty()) {
        NetworkLayout defaultLayout;
        defaultLayout.id = kDefaultLayoutId;
        defaultLayout.name = kDefaultLayoutName;
        doc_.networkLayouts.emplace(defaultLayout.id, std::move(defaultLayout));
    }

    // 按字典序优先挑选默认或第一个布局作为活动布局
    if (doc_.networkLayouts.count(kDefaultLayoutId) > 0) {
        activeLayoutId_ = kDefaultLayoutId;
    } else {
        std::vector<LayoutID> ids;
        ids.reserve(doc_.networkLayouts.size());
        for (const auto& [lid, _] : doc_.networkLayouts) {
            ids.push_back(lid);
        }
        std::sort(ids.begin(), ids.end());
        activeLayoutId_ = ids.front();
    }

    stack_.clear();
    cursor_ = 0;
    savedCursor_ = 0;
    dirtyOverride_ = false;
    recoveryRequired_ = false;
    pendingBatchEvents_.clear();

    notifyReset();
    notifyStateChanged();
    return loadRes;
}

OperationResult<void> ProjectSession::save() {
    if (recoveryRequired_) return recoveryError();
    if (filePath_.empty()) {
        return OperationResult<void>::fail("NO_FILE_PATH", "No file path specified; use Save As.");
    }
    return saveAs(filePath_);
}

OperationResult<void> ProjectSession::saveAs(const std::string& filePath) {
    if (recoveryRequired_) return recoveryError();
    auto res = ProjectWriter::saveToFile(doc_, filePath, true);
    if (!res.success) {
        return res;
    }
    filePath_ = filePath;
    savedCursor_ = cursor_;
    dirtyOverride_ = false;
    ProjectWriter::removeRecoverySnapshot(filePath_);
    notifyStateChanged();
    return OperationResult<void>::ok();
}

OperationResult<void> ProjectSession::saveRecoverySnapshot() const {
    if (recoveryRequired_) return recoveryError();
    if (filePath_.empty()) {
        return OperationResult<void>::ok();
    }
    return ProjectWriter::saveRecoverySnapshot(doc_, filePath_);
}

bool ProjectSession::hasRecoverySnapshot() const {
    return !filePath_.empty() && ProjectWriter::hasRecoverySnapshot(filePath_);
}

OperationResult<void> ProjectSession::removeRecoverySnapshot() const {
    if (recoveryRequired_) return recoveryError();
    return ProjectWriter::removeRecoverySnapshot(filePath_);
}

OperationResult<void> ProjectSession::execute(std::unique_ptr<EditorCommand> cmd, bool allowMerge) {
    if (recoveryRequired_) return recoveryError();
    if (!cmd) {
        return OperationResult<void>::fail("NULL_COMMAND", "Command cannot be null.");
    }
    ImportCommitProbe phase("session.execute");
    auto res = cmd->execute(doc_);
    if (!res.success) {
        return handleCommandFailure(std::move(res));
    }

    phase.next("session.copy_events");
    const auto emittedEvents = cmd->events();
    phase.next("session.history");

    // 丢弃含保存点的 redo 分支时，保持脏状态直到重新保存，旧索引不再限制合并。
    if (cursor_ < stack_.size()) {
        if (savedCursor_ > cursor_) {
            dirtyOverride_ = true;
            savedCursor_ = 0;
        }
        stack_.erase(stack_.begin() + static_cast<std::ptrdiff_t>(cursor_), stack_.end());
    }

    // 即使手工标脏，也必须能撤销到保存点对应的内容。
    const bool canMerge = allowMerge && cursor_ > 0 && cursor_ != savedCursor_;
    if (!canMerge || !stack_[cursor_ - 1]->mergeWith(cmd.get())) {
        stack_.push_back(std::move(cmd));
        ++cursor_;
    }

    ensureValidActiveLayout();
    phase.next("session.notify_events");
    notifyEvents(emittedEvents);
    phase.next("session.notify_state");
    notifyStateChanged();
    phase.next(nullptr);
    return OperationResult<void>::ok();
}

OperationResult<void> ProjectSession::undo() {
    if (recoveryRequired_) return recoveryError();
    if (!canUndo()) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Nothing to undo.");
    }
    auto& cmd = stack_[cursor_ - 1];
    ImportCommitProbe phase("session.undo");
    auto res = cmd->undo(doc_);
    if (!res.success) {
        return handleCommandFailure(std::move(res));
    }
    --cursor_;
    ensureValidActiveLayout();
    phase.next("session.undo_notify");
    notifyEvents(cmd->undoEvents());
    notifyStateChanged();
    return OperationResult<void>::ok();
}

OperationResult<void> ProjectSession::redo() {
    if (recoveryRequired_) return recoveryError();
    if (!canRedo()) {
        return OperationResult<void>::fail("CANNOT_REDO", "Nothing to redo.");
    }
    auto& cmd = stack_[cursor_];
    ImportCommitProbe phase("session.redo");
    auto res = cmd->execute(doc_);
    if (!res.success) {
        return handleCommandFailure(std::move(res));
    }
    ++cursor_;
    ensureValidActiveLayout();
    phase.next("session.redo_notify");
    notifyEvents(cmd->events());
    notifyStateChanged();
    return OperationResult<void>::ok();
}

std::string ProjectSession::undoText() const {
    return canUndo() ? stack_[cursor_ - 1]->description() : std::string{};
}

std::string ProjectSession::redoText() const {
    return canRedo() ? stack_[cursor_]->description() : std::string{};
}

std::vector<std::string> ProjectSession::historyDescriptions() const {
    std::vector<std::string> out;
    out.reserve(stack_.size());
    for (const auto& cmd : stack_) {
        out.push_back(cmd->description());
    }
    return out;
}

void ProjectSession::markDirty() {
    if (recoveryRequired_) return;
    dirtyOverride_ = true;
    notifyStateChanged();
}

void ProjectSession::setFilePath(std::string path) {
    if (recoveryRequired_) return;
    filePath_ = std::move(path);
    notifyStateChanged();
}

ProjectDocument& ProjectSession::mutableDocumentUnchecked() {
    if (recoveryRequired_) throw std::logic_error(kRecoveryMessage);
    return doc_;
}

const NetworkLayout* ProjectSession::activeLayout() const {
    auto it = doc_.networkLayouts.find(activeLayoutId_);
    return it != doc_.networkLayouts.end() ? &it->second : nullptr;
}

OperationResult<void> ProjectSession::setActiveLayout(const LayoutID& layoutId) {
    if (recoveryRequired_) return recoveryError();
    if (doc_.networkLayouts.find(layoutId) == doc_.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND",
                                           "NetworkLayout not found: " + layoutId);
    }
    if (activeLayoutId_ == layoutId) {
        return OperationResult<void>::ok();
    }
    activeLayoutId_ = layoutId;
    notifyReset();
    notifyStateChanged();
    return OperationResult<void>::ok();
}

std::string ProjectSession::generateId(const std::string& prefix) {
    auto exists = [&](const std::string& candidate) {
        if (doc_.railwayNetwork.getStation(candidate) != nullptr) return true;
        if (doc_.railwayNetwork.getSection(candidate) != nullptr) return true;
        if (doc_.railwayNetwork.getSectionNet(candidate) != nullptr) return true;
        if (doc_.railwayNetwork.getLine(candidate) != nullptr) return true;
        if (doc_.networkLayouts.count(candidate) > 0) return true;
        if (doc_.diagramConfigs.count(candidate) > 0) return true;
        if (doc_.trainTypes.count(candidate) > 0) return true;
        if (doc_.trainNumberRanges.count(candidate) > 0) return true;
        if (doc_.trains.count(candidate) > 0) return true;
        return false;
    };

    while (true) {
        const std::string candidate = prefix + "_" + std::to_string(nextIdCounter_++);
        if (!exists(candidate)) {
            return candidate;
        }
    }
}

std::vector<ValidationResult> ProjectSession::validateAll(bool includeBusinessWarnings) const {
    return validation::ProjectValidator::validateAll(doc_, includeBusinessWarnings);
}

void ProjectSession::ensureValidActiveLayout() {
    if (doc_.networkLayouts.find(activeLayoutId_) != doc_.networkLayouts.end()) {
        return;
    }
    if (!doc_.networkLayouts.empty()) {
        activeLayoutId_ = doc_.networkLayouts.begin()->first;
    }
}

void ProjectSession::beginBatchUpdate() {
    ++batchDepth_;
}

void ProjectSession::endBatchUpdate() {
    if (batchDepth_ == 0) {
        return;
    }
    --batchDepth_;
    if (batchDepth_ == 0 && !pendingBatchEvents_.empty()) {
        std::vector<DataChangedEvent> flushed;
        flushed.swap(pendingBatchEvents_);
        notifyEvents(flushed);
    }
}

void ProjectSession::notifyEvents(const std::vector<DataChangedEvent>& events) {
    if (events.empty()) {
        return;
    }
    if (batchDepth_ > 0) {
        for (const auto& ev : events) {
            const bool exists = std::any_of(
                pendingBatchEvents_.begin(), pendingBatchEvents_.end(),
                [&ev](const DataChangedEvent& cur) {
                    return cur.entity == ev.entity &&
                           cur.change == ev.change &&
                           cur.entityId == ev.entityId;
                });
            if (!exists) {
                pendingBatchEvents_.push_back(ev);
            }
        }
        return;
    }
    if (eventCallback_) {
        eventCallback_(events);
    }
}

void ProjectSession::notifyReset() {
    doc_.railwayNetwork.setAllowSignalBoxTurnback(doc_.editorDefaults.allowSignalBoxTurnback);
    if (resetCallback_) {
        resetCallback_();
    }
}

void ProjectSession::notifyStateChanged() {
    if (stateChangedCallback_) {
        stateChangedCallback_();
    }
}

}  // namespace topodia::app
