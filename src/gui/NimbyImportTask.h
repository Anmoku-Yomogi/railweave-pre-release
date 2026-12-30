#pragma once

#include "import/NimbyImportCommon.h"
#include "import/NimbySaveStationImporter.h"
#include "import/NimbyZstdCodec.h"

#include <QThreadPool>
#include <QTimer>
#include <memory>
#include <stdexcept>

namespace topodia::gui {

// 只有主线程读写 runner。工作线程只持有自己的输入、结果与进度，完全不知道
// QObject 的地址。定时器在主线程接收结果，替换任务时立即解除旧的回调。
class NimbyTaskRunner {
    struct State : import::NimbyImportProgress {
        std::atomic<bool> finished{false};
        std::string error;
    };
    std::shared_ptr<State> state_;
    QTimer timer_;
    std::function<void(const std::string&)> completion_;
public:
    NimbyTaskRunner() {
        QObject::connect(&timer_, &QTimer::timeout, &timer_, [this] {
            if (!state_ || !state_->finished.load(std::memory_order_acquire)) return;
            timer_.stop();
            auto result = std::move(state_);
            auto completed = std::move(completion_);
            completed(result->error);
        });
    }
    ~NimbyTaskRunner() { cancel(); }
    bool running() const { return bool(state_); }
    void cancel() {
        timer_.stop();
        if (state_) state_->cancelled.store(true);
        state_.reset();
        completion_ = {};
    }
    import::NimbyImportProgress::Status status() const {
        if (!state_) return {};
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->status;
    }
    template<class Work, class Completion>
    void start(Work work, Completion completed) {
        cancel();
        state_ = std::make_shared<State>();
        completion_ = std::move(completed);
        timer_.start(20);
        QThreadPool::globalInstance()->start([state = state_, work = std::move(work)] {
            using Progress = import::NimbyImportProgress;
            Progress::Scope scope(*state);
            try {
                Progress::checkpoint();
                work();
            } catch (const Progress::Cancelled&) {
                return;
            } catch (const std::exception& ex) {
                state->error = ex.what();
                if (state->error.empty()) state->error = "导入任务失败";
            } catch (...) {
                state->error = "导入任务发生未知错误";
            }
            state->finished.store(true, std::memory_order_release);
        });
    }
};

inline std::string nimbyFingerprint(const std::string& path) {
    std::string fp, error;
    if (!import::computeSaveFileFingerprint(path, fp, error) || fp.empty())
        throw std::runtime_error(error.empty() ? "无法读取存档指纹" : error);
    return fp;
}

// 只保留当前布局、路网和占号所需信息。差异同步另需来源、基底、旧行程和
// 车次属性用于匹配及区间拆分。各车次的完整时刻记录和其他运行图均不参与。
inline std::shared_ptr<const core::ProjectDocument> nimbySnapshot(
    const core::ProjectDocument& doc, const core::LayoutID& layout, bool sync) {
    auto copy = std::make_shared<core::ProjectDocument>();
    copy->railwayNetwork = doc.railwayNetwork;
    if (auto it = doc.networkLayouts.find(layout); it != doc.networkLayouts.end())
        copy->networkLayouts.insert(*it);
    copy->trainTypes = doc.trainTypes;
    copy->trainNumberRanges = doc.trainNumberRanges;
    copy->nimbySyncBinding = doc.nimbySyncBinding;
    copy->trains.reserve(doc.trains.size());
    for (const auto& [id, train] : doc.trains) {
        auto& dst = copy->trains[id];
        dst.id = train.id;
        dst.trainNumber = train.trainNumber;
        dst.isTemplateOnly = train.isTemplateOnly;
        if (!sync) continue;
        dst.trainName = train.trainName;
        dst.trainTypeId = train.trainTypeId;
        dst.formation = train.formation;
        dst.directionLabel = train.directionLabel;
        dst.route = train.route;
        dst.baseTrainId = train.baseTrainId;
        dst.syncWithBase = train.syncWithBase;
        dst.baseTimeOffsetSeconds = train.baseTimeOffsetSeconds;
        dst.nimbySource = train.nimbySource;
    }
    return copy;
}

struct NimbyImportTask {
    enum class Kind { Load, Rebuild, Sections, Timetables, TimetableSelection, Numbering, Commit };
    Kind kind = Kind::Load;
    std::shared_ptr<const core::ProjectDocument> document;
    core::LayoutID layout;
    std::string path, fingerprint;
    std::shared_ptr<const import::NimbySaveParseResult> cached;
    import::NimbySaveParseResult parsed;
    import::NimbyStationImportOptions options;
    import::NimbyTimetableImportOptions timetableOptions;
    import::NimbyNumberingConfigSet config;
    std::unordered_map<std::string, bool> stations, lines;
    std::unordered_map<std::string, std::string> types;
    import::NimbyImportPlan plan;
    import::NimbyTimetableImportPlan timetable;
    import::NimbyNumberingAssignmentPlan numbering;
    core::RailwayNetwork network;
    bool hasNetwork = false;
    bool watch = false;
    std::unique_ptr<app::MacroCommand> command;
    int createdTypes = 0, createdTemplates = 0, createdRuns = 0;
    std::vector<std::string> issues;

    virtual ~NimbyImportTask() = default;
    void run();
    virtual void calculate();
    virtual void prepareCommand();
};

} // namespace topodia::gui
