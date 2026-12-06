#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Validation.h"

#include <algorithm>

namespace railweave::app {

using namespace railweave::core;
using namespace railweave::persistence;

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
    pendingBatchEvents_.clear();

    notifyReset();
    notifyStateChanged();
    return loadRes;
}

OperationResult<void> ProjectSession::save() {
    if (filePath_.empty()) {
        return OperationResult<void>::fail("NO_FILE_PATH", "No file path specified; use Save As.");
    }
    return saveAs(filePath_);
}

OperationResult<void> ProjectSession::saveAs(const std::string& filePath) {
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
    if (filePath_.empty()) {
        return OperationResult<void>::ok();
    }
    return ProjectWriter::saveRecoverySnapshot(doc_, filePath_);
}

bool ProjectSession::hasRecoverySnapshot() const {
    return !filePath_.empty() && ProjectWriter::hasRecoverySnapshot(filePath_);
}

OperationResult<void> ProjectSession::removeRecoverySnapshot() const {
    return ProjectWriter::removeRecoverySnapshot(filePath_);
}

OperationResult<void> ProjectSession::execute(std::unique_ptr<EditorCommand> cmd, bool allowMerge) {
    if (!cmd) {
        return OperationResult<void>::fail("NULL_COMMAND", "Command cannot be null.");
    }
    auto res = cmd->execute(doc_);
    if (!res.success) {
        return res;
    }

    const auto emittedEvents = cmd->events();

    // 若之前在撤销位置上执行新命令，丢弃 redo 分支；如果已保存点在 redo 分支，则文档必然永久脏
    if (cursor_ < stack_.size()) {
        if (savedCursor_ > cursor_) {
            dirtyOverride_ = true;
        }
        stack_.erase(stack_.begin() + static_cast<std::ptrdiff_t>(cursor_), stack_.end());
    }

    if (allowMerge && cursor_ > 0 && stack_[cursor_ - 1]->mergeWith(cmd.get())) {
        // 已合并入前一条命令
    } else {
        stack_.push_back(std::move(cmd));
        ++cursor_;
    }

    ensureValidActiveLayout();
    notifyEvents(emittedEvents);
    notifyStateChanged();
    return OperationResult<void>::ok();
}

OperationResult<void> ProjectSession::undo() {
    if (!canUndo()) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Nothing to undo.");
    }
    auto& cmd = stack_[cursor_ - 1];
    auto res = cmd->undo(doc_);
    if (!res.success) {
        return res;
    }
    --cursor_;
    ensureValidActiveLayout();
    notifyEvents(cmd->undoEvents());
    notifyStateChanged();
    return OperationResult<void>::ok();
}

OperationResult<void> ProjectSession::redo() {
    if (!canRedo()) {
        return OperationResult<void>::fail("CANNOT_REDO", "Nothing to redo.");
    }
    auto& cmd = stack_[cursor_];
    auto res = cmd->execute(doc_);
    if (!res.success) {
        return res;
    }
    ++cursor_;
    ensureValidActiveLayout();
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

void ProjectSession::clearUndoStack() {
    stack_.clear();
    cursor_ = 0;
    savedCursor_ = 0;
    dirtyOverride_ = false;
    notifyStateChanged();
}

void ProjectSession::markDirty() {
    dirtyOverride_ = true;
    notifyStateChanged();
}

const NetworkLayout* ProjectSession::activeLayout() const {
    auto it = doc_.networkLayouts.find(activeLayoutId_);
    return it != doc_.networkLayouts.end() ? &it->second : nullptr;
}

OperationResult<void> ProjectSession::setActiveLayout(const LayoutID& layoutId) {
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

void ProjectSession::initEditorDefaultsIfUnset(const ProjectEditorDefaults& defaults) {
    if (doc_.hasSavedEditorDefaults) {
        return;
    }
    doc_.editorDefaults = defaults;
    doc_.editorDefaults.defaultNewStationLevel =
        std::clamp(doc_.editorDefaults.defaultNewStationLevel,
                   StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);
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
    if (resetCallback_) {
        resetCallback_();
    }
}

void ProjectSession::notifyStateChanged() {
    if (stateChangedCallback_) {
        stateChangedCallback_();
    }
}

}  // namespace railweave::app
