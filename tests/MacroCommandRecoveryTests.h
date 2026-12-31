#pragma once

#include "app/ProjectSession.h"
#include "core/Persistence.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace topodia::test_support::macro {

using namespace app;
using namespace core;

struct FailurePlan {
    int executeAt = 0;
    int undoAt = 0;
    std::vector<int> calls;
};

// 记录正向/逆向调用，并检查重放时每个子命令的内部状态和文档是否匹配。
class AppendDigit final : public EditorCommand {
public:
    AppendDigit(int digit, FailurePlan& plan) : digit_(digit), plan_(plan) {}
    std::string description() const override { return std::to_string(digit_); }

    OperationResult<void> execute(ProjectDocument& doc) override {
        plan_.calls.push_back(digit_);
        assert(!applied_);
        if (plan_.executeAt == digit_) return OperationResult<void>::fail("APPEND", "追加失败");
        auto& name = doc.networkLayouts.at(ProjectSession::kDefaultLayoutId).name;
        before_ = name;
        name += description();
        applied_ = true;
        events_ = {{DataChangedEvent::EntityType::Layout, DataChangedEvent::ChangeType::Modified,
                    ProjectSession::kDefaultLayoutId}};
        undoEvents_ = events_;
        return OperationResult<void>::ok();
    }

    OperationResult<void> undo(ProjectDocument& doc) override {
        plan_.calls.push_back(-digit_);
        auto& name = doc.networkLayouts.at(ProjectSession::kDefaultLayoutId).name;
        assert(applied_ && name == before_ + description());
        if (plan_.undoAt == digit_) return OperationResult<void>::fail("ERASE", "撤回失败");
        name = before_;
        applied_ = false;
        return OperationResult<void>::ok();
    }

private:
    int digit_;
    FailurePlan& plan_;
    bool applied_ = false;
    std::string before_;
};

inline std::unique_ptr<MacroCommand> threeSteps(FailurePlan& plan) {
    auto command = std::make_unique<MacroCommand>("三步操作");
    for (int digit : {1, 2, 3}) command->addCommand(std::make_unique<AppendDigit>(digit, plan));
    return command;
}

inline std::string snapshot(const ProjectDocument& doc) {
    auto result = persistence::ProjectWriter::serializeToString(doc, -1);
    assert(result.success);
    return std::move(result.value);
}

// 用真实业务批次作为内层命令。外层末项执行失败、首项撤销失败时，整个批次都需要补偿。
inline void checkBatch(ProjectDocument doc, std::unique_ptr<EditorCommand> batch) {
    assert(batch);
    FailurePlan plan;
    MacroCommand outer("业务批次");
    outer.addCommand(std::make_unique<AppendDigit>(1, plan));
    outer.addCommand(std::move(batch));
    outer.addCommand(std::make_unique<AppendDigit>(3, plan));
    const auto before = snapshot(doc);
    plan.executeAt = 3;
    auto result = outer.execute(doc);
    assert(!result.success && result.errorCode == "APPEND" && outer.events().empty());
    assert(snapshot(doc) == before);
    plan.executeAt = 0;
    result = outer.execute(doc);
    assert(result.success && outer.events().size() > 2);
    const auto after = snapshot(doc);
    plan.undoAt = 1;
    result = outer.undo(doc);
    assert(!result.success && result.errorCode == "ERASE" && snapshot(doc) == after);
    plan.undoAt = 0;
    result = outer.undo(doc);
    assert(result.success && snapshot(doc) == before);
    result = outer.execute(doc);
    assert(result.success && snapshot(doc) == after);
}

inline void checkFailurePositions(const std::string& path) {
    const std::vector<std::vector<int>> executeOrder{{1}, {1, 2, -1}, {1, 2, 3, -2, -1}};
    const std::vector<std::vector<int>> undoOrder{{-3, -2, -1, 2, 3}, {-3, -2, 3}, {-3}};
    for (int position : {1, 2, 3}) {
        FailurePlan plan;
        ProjectSession session;
        const auto empty = snapshot(session.document());
        auto result = session.execute(threeSteps(plan));
        assert(result.success);
        result = session.saveAs(path);
        assert(result.success);
        const auto saved = snapshot(session.document());
        const auto history = session.historyDescriptions();
        int states = 0, events = 0, resets = 0;
        session.setStateChangedCallback([&] { ++states; });
        session.setResetCallback([&] { ++resets; });
        session.setEventCallback([&](const auto& changes) {
            ++events;
            assert(changes.size() == 3);
        });
        plan.calls.clear();
        plan.undoAt = position;
        result = session.undo();
        assert(!result.success && result.errorCode == "ERASE" && plan.calls == undoOrder[position - 1]);
        assert(session.currentHistoryIndex() == 1 && !session.isDirty() && session.canUndo());
        assert(snapshot(session.document()) == saved && !session.canRedo());
        assert(states == 0 && events == 0 && resets == 0 && !session.recoveryRequired());

        plan.undoAt = 0;
        result = session.undo();
        assert(result.success && snapshot(session.document()) == empty);
        // 保存点仍在重做分支上。新操作失败不能丢弃这条分支。
        for (bool redo : {false, true}) {
            plan.calls.clear();
            plan.executeAt = position;
            result = redo ? session.redo() : session.execute(threeSteps(plan));
            assert(!result.success && result.errorCode == "APPEND" && plan.calls == executeOrder[position - 1]);
            assert(snapshot(session.document()) == empty && session.historyDescriptions() == history);
            assert(session.currentHistoryIndex() == 0 && session.isDirty() && session.canRedo());
            assert(states == 1 && events == 1 && resets == 0 && !session.recoveryRequired());
        }
        plan.executeAt = 0;
        result = session.redo();
        assert(result.success && snapshot(session.document()) == saved && !session.isDirty());
        assert(states == 2 && events == 2 && resets == 0);
    }
}

inline std::string bytes(const std::string& path) {
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    assert(file);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

inline void checkProtection(const std::string& path) {
    FailurePlan plan;
    ProjectSession session;
    auto result = session.saveAs(path);
    assert(result.success);
    const auto original = bytes(path);
    const auto recovery = persistence::ProjectWriter::recoveryFilePath(path);
    result = session.execute(std::make_unique<AppendDigit>(4, plan));
    assert(result.success);
    result = session.saveRecoverySnapshot();
    assert(result.success);
    const auto recoverable = bytes(recovery);
    int states = 0, events = 0;
    session.setStateChangedCallback([&] { ++states; });
    session.setEventCallback([&](const auto&) { ++events; });
    plan = {3, 2, {}};
    auto outer = std::make_unique<MacroCommand>("外层");
    outer->addCommand(std::make_unique<AppendDigit>(5, plan));
    outer->addCommand(threeSteps(plan));
    result = session.execute(std::move(outer));
    assert(!result.success && result.errorCode == EditorCommand::kRecoveryFailed);
    assert(result.errorMessage.find("重新打开") != std::string::npos);
    assert(result.errorMessage.find("APPEND") != std::string::npos);
    assert(result.errorMessage.find("ERASE") != std::string::npos);
    assert(plan.calls == std::vector<int>({5, 1, 2, 3, -2}));
    assert(session.recoveryRequired() && session.isDirty() && session.currentHistoryIndex() == 1);
    assert(!session.canUndo() && !session.canRedo());
    const auto frozen = snapshot(session.document());
    const auto blocked = [](const auto& failure) {
        assert(!failure.success && failure.errorCode == EditorCommand::kRecoveryFailed);
    };
    const auto other = path + ".other";
    blocked(session.execute(threeSteps(plan)));
    blocked(session.undo());
    blocked(session.redo());
    blocked(session.setActiveLayout(session.activeLayoutId()));
    blocked(session.save());
    blocked(session.saveAs(other));
    blocked(session.saveRecoverySnapshot());
    blocked(session.removeRecoverySnapshot());
    session.setFilePath(other);
    bool refused = false;
    try { (void)session.mutableDocumentUnchecked(); }
    catch (const std::logic_error&) { refused = true; }
    assert(refused && session.filePath() == path && session.hasRecoverySnapshot());
    const auto failedLoad = session.loadFromFile(other);
    assert(!failedLoad.success && session.recoveryRequired() && !std::filesystem::exists(std::filesystem::u8path(other)));
    assert(snapshot(session.document()) == frozen && states == 1 && events == 0);
    assert(bytes(path) == original && bytes(recovery) == recoverable);
    const auto loaded = session.loadFromFile(path);
    assert(loaded.success && !session.recoveryRequired() && !session.isDirty());

    for (bool redo : {false, true}) {
        plan = {};
        result = session.execute(threeSteps(plan));
        assert(result.success);
        if (redo) {
            result = session.undo();
            assert(result.success);
        }
        const auto cursor = session.currentHistoryIndex();
        plan = redo ? FailurePlan{3, 2, {}} : FailurePlan{2, 1, {}};
        states = events = 0;
        result = redo ? session.redo() : session.undo();
        blocked(result);
        assert(session.recoveryRequired() && !session.canUndo() && !session.canRedo());
        assert(states == 1 && !events && session.currentHistoryIndex() == cursor);
        if (redo) session.loadDocument(ProjectDocument{}, false);
        else session.newProject();
        assert(!session.recoveryRequired() && !session.isDirty() && !session.currentHistoryIndex());
    }
}

inline void checkLayoutRollback() {
    ProjectSession session;
    auto& doc = session.mutableDocumentUnchecked();
    const auto layoutId = session.activeLayoutId();
    CreateStationCommand first(Station{"A", "A站", "", 0, ""}, layoutId, {15.0, 20.0});
    CreateStationCommand second(Station{"B", "B站", "", 0, ""}, layoutId, {60.0, 20.0});
    auto result = first.execute(doc);
    assert(result.success);
    result = second.execute(doc);
    assert(result.success);
    Section section{"AB", "AB", "A", "B", std::nullopt, SectionDirection::Bidirectional,
                    RailwayNetwork::kDefaultNetId, std::nullopt};
    CreateSectionCommand connect(section, layoutId);
    result = connect.execute(doc);
    assert(result.success);
    const auto before = snapshot(doc);
    result = first.undo(doc);
    assert(!result.success && result.errorCode == "STATION_IN_USE" && snapshot(doc) == before);

    // 既有布局项被重复添加后，后续步骤失败仍须保留原坐标和样式。
    auto add = std::make_unique<MacroCommand>("重复添加布局元素");
    add->addCommand(std::make_unique<AddStationToLayoutCommand>(layoutId, StationLayout{"A", {}, {}}));
    add->addCommand(std::make_unique<AddSectionToLayoutCommand>(layoutId, SectionLayout{"AB"}));
    checkBatch(doc, std::move(add));

    Line line{"L", "L", {"A", "B"}, {"AB"}, std::nullopt, {}};
    line.parentLineId = line.id;
    result = doc.railwayNetwork.addLine(line);
    assert(result.success);
    const auto referenced = snapshot(doc);
    result = connect.undo(doc);
    assert(!result.success && result.errorCode == "SECTION_REFERENCED_BY_LINE");
    assert(snapshot(doc) == referenced);
    DeleteLineCommand remove("L");
    result = remove.execute(doc);
    assert(result.success && snapshot(doc) == before);
    result = remove.undo(doc);
    assert(result.success && snapshot(doc) == referenced);
}

inline void run() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("topodia_macro_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) throw std::runtime_error("Could not create macro test directory");
    checkFailurePositions((dir / "saved.tdproj").u8string());
    checkProtection((dir / "protected.tdproj").u8string());
    checkLayoutRollback();
    fs::remove_all(dir);
}

}  // namespace topodia::test_support::macro
