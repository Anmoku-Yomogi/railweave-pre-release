#include "app/TrainCommands.h"
#include "app/TrainTemplateBinding.h"
#include <charconv>

#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace topodia::app {

namespace {

using namespace topodia::core;
using namespace topodia::logic;

OperationResult<void> validateTrainTypeCandidate(const ProjectDocument& doc,
                                                 const TrainType& tt) {
    if (tt.id.empty()) {
        return OperationResult<void>::fail("INVALID_TRAIN_TYPE_ID",
                                           "TrainType ID cannot be empty.");
    }
    if (tt.name.empty()) {
        return OperationResult<void>::fail("EMPTY_TRAIN_TYPE_NAME",
                                           "TrainType name cannot be empty.");
    }
    if (!std::isfinite(tt.runTimeFactor) || tt.runTimeFactor <= 0.0) {
        return OperationResult<void>::fail("INVALID_RUNTIME_FACTOR",
                                           "TrainType runTimeFactor must be finite and positive.");
    }
    if (tt.parentTypeId) {
        if (*tt.parentTypeId == tt.id) {
            return OperationResult<void>::fail("SELF_PARENT_TRAIN_TYPE",
                                               "TrainType cannot be its own parent.");
        }
        auto pIt = doc.trainTypes.find(*tt.parentTypeId);
        if (pIt == doc.trainTypes.end()) {
            return OperationResult<void>::fail("MISSING_PARENT_TRAIN_TYPE",
                                               "Parent TrainType does not exist.");
        }
        if (pIt->second.parentTypeId.has_value()) {
            return OperationResult<void>::fail(
                "TRAIN_TYPE_DEPTH_EXCEEDED",
                "TrainType inheritance is limited to 2 levels; parent already has a parent.");
        }
        // 若 tt 本身已经有子种别，则 tt 不能再被设为别人的子种别
        for (const auto& [otherId, other] : doc.trainTypes) {
            if (otherId != tt.id && other.parentTypeId && *other.parentTypeId == tt.id) {
                return OperationResult<void>::fail(
                    "TRAIN_TYPE_DEPTH_EXCEEDED",
                    "Cannot attach parent to a TrainType that already has child types.");
            }
        }
    }
    return OperationResult<void>::ok();
}

bool isAsciiLettersOnly(const std::string& s) {
    for (unsigned char ch : s) {
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))) {
            return false;
        }
    }
    return true;
}

bool equalsAsciiInsensitive(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    auto asciiLower = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : c;
    };
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (asciiLower(static_cast<unsigned char>(a[i])) !=
            asciiLower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string toAsciiUpper(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    return out;
}

OperationResult<void> validateNumberRangeCandidate(const ProjectDocument& doc,
                                                   const TrainNumberRange& r,
                                                   bool isModify) {
    if (r.id.empty()) {
        return OperationResult<void>::fail("INVALID_NUMBER_RANGE_ID",
                                           "TrainNumberRange ID cannot be empty.");
    }
    if (!isAsciiLettersOnly(r.prefix)) {
        return OperationResult<void>::fail(
            "INVALID_NUMBER_RANGE_PREFIX",
            "号段前缀仅允许使用英文字母（或留空表示纯数字）。");
    }
    if (r.startNumber < 0 || r.endNumber < r.startNumber) {
        return OperationResult<void>::fail(
            "INVALID_NUMBER_RANGE_BOUNDS",
            "号段起止编号无效（要求 0 <= 起始 <= 结束）。");
    }
    if (r.step <= 0) {
        return OperationResult<void>::fail("INVALID_NUMBER_RANGE_STEP",
                                           "号段递增步长必须为正整数。");
    }
    if (r.parentRangeId && !r.parentRangeId->empty()) {
        if (*r.parentRangeId == r.id) {
            return OperationResult<void>::fail("SELF_PARENT_NUMBER_RANGE",
                                               "号段不能将自身设为父号段。");
        }
        auto pIt = doc.trainNumberRanges.find(*r.parentRangeId);
        if (pIt == doc.trainNumberRanges.end()) {
            return OperationResult<void>::fail("MISSING_PARENT_NUMBER_RANGE",
                                               "指定的父号段不存在: " + *r.parentRangeId);
        }
        if (isModify && doc.isNumberRangeDescendantOf(*r.parentRangeId, r.id)) {
            return OperationResult<void>::fail(
                "NUMBER_RANGE_CYCLE",
                "不能将当前号段的子孙号段设为父号段（会形成循环继承）。");
        }
        const TrainNumberRange& parent = pIt->second;
        if (!equalsAsciiInsensitive(r.prefix, parent.prefix)) {
            return OperationResult<void>::fail(
                "NUMBER_RANGE_PARENT_PREFIX_MISMATCH",
                "子号段前缀必须与父号段前缀一致（" + parent.prefix + "）。");
        }
        if (r.startNumber < parent.startNumber || r.endNumber > parent.endNumber) {
            return OperationResult<void>::fail(
                "NUMBER_RANGE_OUTSIDE_PARENT_BOUNDS",
                "子号段编号范围必须位于父号段区间 [" + std::to_string(parent.startNumber) + ", " +
                    std::to_string(parent.endNumber) + "] 之内。");
        }
    }
    if (isModify) {
        for (const auto& [cid, child] : doc.trainNumberRanges) {
            if (cid == r.id || !child.parentRangeId || *child.parentRangeId != r.id) {
                continue;
            }
            if (!equalsAsciiInsensitive(child.prefix, r.prefix)) {
                return OperationResult<void>::fail(
                    "NUMBER_RANGE_CHILD_PREFIX_MISMATCH",
                    "无法修改前缀：子号段 \"" + child.label + "\" 的前缀与新前缀冲突。");
            }
            if (child.startNumber < r.startNumber || child.endNumber > r.endNumber) {
                return OperationResult<void>::fail(
                    "NUMBER_RANGE_CHILD_OUTSIDE_BOUNDS",
                    "无法收缩编号范围：子号段 \"" + child.label + "\" (" +
                        std::to_string(child.startNumber) + "-" +
                        std::to_string(child.endNumber) + ") 超出了新的父号段范围。");
            }
        }
    }
    return OperationResult<void>::ok();
}

void buildDerivedScheduleFromBase(const Schedule& baseSched,
                                  const TrainRoute& childRoute,
                                  int64_t offsetSeconds,
                                  Schedule& childSchedOut) {
    const std::size_t n = std::min(baseSched.records.size(), childRoute.occurrences.size());
    if (childSchedOut.id.empty()) {
        childSchedOut.id = "sched_derived";
    }
    childSchedOut.records.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& bRec = baseSched.records[i];
        auto& cRec = childSchedOut.records[i];
        cRec.occurrenceId = childRoute.occurrences[i].occurrenceId;
        cRec.stationId = childRoute.occurrences[i].stationId;
        cRec.stopType = bRec.stopType;
        cRec.platform = bRec.platform;
        cRec.arrivalTime = bRec.arrivalTime
                               ? std::optional<ServiceTime>(ServiceTime{
                                     std::max<int64_t>(0, bRec.arrivalTime->seconds + offsetSeconds)})
                               : std::nullopt;
        cRec.departureTime =
            bRec.departureTime
                ? std::optional<ServiceTime>(ServiceTime{
                      std::max<int64_t>(0, bRec.departureTime->seconds + offsetSeconds)})
                : std::nullopt;
        TimetableService::normalizeRecord(cRec, i == 0, i + 1 == n);
    }
}

void syncDerivedChildrenSchedules(ProjectDocument& doc,
                                  const TrainID& baseTrainId,
                                  std::vector<std::pair<TrainID, Schedule>>& savedOldChildren,
                                  std::vector<DataChangedEvent>& outEvents) {
    savedOldChildren.clear();
    auto baseIt = doc.trains.find(baseTrainId);
    if (baseIt == doc.trains.end()) {
        return;
    }
    const Train& baseTrain = baseIt->second;

    std::vector<TrainID> childIds;
    for (const auto& [cid, tr] : doc.trains) {
        if (cid != baseTrainId && tr.baseTrainId && *tr.baseTrainId == baseTrainId &&
            tr.syncWithBase) {
            childIds.push_back(cid);
        }
    }
    std::sort(childIds.begin(), childIds.end());

    for (const auto& cid : childIds) {
        Train& child = doc.trains.at(cid);
        if (!template_binding::stationsMatch(child.route, baseTrain.schedule)) {
            continue;
        }
        savedOldChildren.emplace_back(cid, child.schedule);
        buildDerivedScheduleFromBase(baseTrain.schedule, child.route,
                                     child.baseTimeOffsetSeconds, child.schedule);
        outEvents.push_back({DataChangedEvent::EntityType::Schedule,
                             DataChangedEvent::ChangeType::Modified, cid});
        outEvents.push_back({DataChangedEvent::EntityType::Train,
                             DataChangedEvent::ChangeType::Modified, cid});
    }
}

void restoreDerivedChildrenSchedules(
    ProjectDocument& doc,
    const std::vector<std::pair<TrainID, Schedule>>& savedOldChildren) {
    for (const auto& [cid, oldSched] : savedOldChildren) {
        auto it = doc.trains.find(cid);
        if (it != doc.trains.end()) {
            it->second.schedule = oldSched;
        }
    }
}

std::optional<int64_t> findTrainAnchorDepartureSeconds(const Train& train) {
    for (const auto& rec : train.schedule.records) {
        if (rec.stopType == StopType::None) {
            continue;
        }
        if (rec.departureTime.has_value()) {
            return rec.departureTime->seconds;
        }
        if (rec.arrivalTime.has_value()) {
            return rec.arrivalTime->seconds;
        }
    }
    return std::nullopt;
}

bool splitTrailingDigitsStd(const std::string& src,
                            std::string& prefixOut,
                            int& numOut,
                            int& widthOut) {
    if (src.empty()) {
        return false;
    }
    std::size_t pos = src.size();
    while (pos > 0 && src[pos - 1] >= '0' && src[pos - 1] <= '9') {
        --pos;
    }
    if (pos == src.size()) {
        return false;
    }
    prefixOut = src.substr(0, pos);
    widthOut = static_cast<int>(src.size() - pos);
    try {
        numOut = std::stoi(src.substr(pos));
    } catch (...) {
        return false;
    }
    return true;
}

}  // namespace

// ============================================================================
// TrainType 命令
// ============================================================================

CreateTrainTypeCommand::CreateTrainTypeCommand(TrainType trainType)
    : trainType_(std::move(trainType)) {}

OperationResult<void> CreateTrainTypeCommand::execute(ProjectDocument& doc) {
    if (doc.trainTypes.count(trainType_.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_TRAIN_TYPE_ID",
                                           "TrainType ID already exists: " + trainType_.id);
    }
    auto v = validateTrainTypeCandidate(doc, trainType_);
    if (!v.success) return v;

    doc.trainTypes.emplace(trainType_.id, trainType_);
    events_ = {{DataChangedEvent::EntityType::TrainType,
                DataChangedEvent::ChangeType::Created, trainType_.id}};
    undoEvents_ = {{DataChangedEvent::EntityType::TrainType,
                    DataChangedEvent::ChangeType::Deleted, trainType_.id}};
    return OperationResult<void>::ok();
}

OperationResult<void> CreateTrainTypeCommand::undo(ProjectDocument& doc) {
    doc.trainTypes.erase(trainType_.id);
    return OperationResult<void>::ok();
}

ModifyTrainTypeCommand::ModifyTrainTypeCommand(TrainType updated)
    : updated_(std::move(updated)) {}

OperationResult<void> ModifyTrainTypeCommand::execute(ProjectDocument& doc) {
    auto it = doc.trainTypes.find(updated_.id);
    if (it == doc.trainTypes.end()) {
        return OperationResult<void>::fail("TRAIN_TYPE_NOT_FOUND",
                                           "TrainType not found: " + updated_.id);
    }
    auto v = validateTrainTypeCandidate(doc, updated_);
    if (!v.success) return v;

    previous_ = it->second;
    it->second = updated_;
    events_ = {{DataChangedEvent::EntityType::TrainType,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyTrainTypeCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing TrainType snapshot.");
    }
    doc.trainTypes[updated_.id] = *previous_;
    return OperationResult<void>::ok();
}

bool ModifyTrainTypeCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const ModifyTrainTypeCommand*>(other);
    if (rhs->updated_.id != updated_.id) return false;
    updated_ = rhs->updated_;
    return true;
}

DeleteTrainTypeCommand::DeleteTrainTypeCommand(TrainTypeID targetId,
                                               std::optional<TrainTypeID> migrateTrainsToId,
                                               bool promoteChildrenToRoot)
    : targetId_(std::move(targetId)),
      migrateTrainsToId_(std::move(migrateTrainsToId)),
      promoteChildrenToRoot_(promoteChildrenToRoot) {}

OperationResult<void> DeleteTrainTypeCommand::execute(ProjectDocument& doc) {
    auto it = doc.trainTypes.find(targetId_);
    if (it == doc.trainTypes.end()) {
        return OperationResult<void>::fail("TRAIN_TYPE_NOT_FOUND",
                                           "TrainType not found: " + targetId_);
    }

    // 检查引用列车
    std::vector<TrainID> referencingTrains;
    for (const auto& [tid, tr] : doc.trains) {
        if (tr.trainTypeId == targetId_) {
            referencingTrains.push_back(tid);
        }
    }
    if (!referencingTrains.empty()) {
        if (!migrateTrainsToId_ || *migrateTrainsToId_ == targetId_ ||
            doc.trainTypes.count(*migrateTrainsToId_) == 0) {
            return OperationResult<void>::fail(
                "TRAIN_TYPE_IN_USE",
                "TrainType is referenced by trains; a valid migration target must be specified.");
        }
    }

    // 检查子种别
    std::vector<TrainTypeID> childIds;
    for (const auto& [oid, other] : doc.trainTypes) {
        if (other.parentTypeId && *other.parentTypeId == targetId_) {
            childIds.push_back(oid);
        }
    }
    if (!childIds.empty() && !promoteChildrenToRoot_) {
        return OperationResult<void>::fail(
            "TRAIN_TYPE_HAS_CHILDREN",
            "TrainType has child types that must be promoted or handled first.");
    }

    affectedRanges_.clear();
    for (const auto& [rangeId, range] : doc.trainNumberRanges) {
        if (range.defaultTrainTypeId == targetId_) affectedRanges_.push_back(rangeId);
    }
    if (!affectedRanges_.empty() && migrateTrainsToId_ &&
        (*migrateTrainsToId_ == targetId_ || doc.trainTypes.count(*migrateTrainsToId_) == 0)) {
        return OperationResult<void>::fail(
            "TRAIN_TYPE_IN_USE", "Number ranges require a valid migration target or no target.");
    }

    removedType_ = it->second;
    migratedTrains_.clear();
    previousChildren_.clear();
    events_.clear();
    undoEvents_.clear();

    for (const auto& cid : childIds) {
        auto& child = doc.trainTypes.at(cid);
        previousChildren_.push_back(child);
        child.parentTypeId = std::nullopt;
        child.level = removedType_->level;
        events_.push_back({DataChangedEvent::EntityType::TrainType,
                           DataChangedEvent::ChangeType::Modified, cid});
        undoEvents_.push_back({DataChangedEvent::EntityType::TrainType,
                               DataChangedEvent::ChangeType::Modified, cid});
    }

    for (const auto& tid : referencingTrains) {
        auto& tr = doc.trains.at(tid);
        migratedTrains_.emplace_back(tid, tr.trainTypeId);
        tr.trainTypeId = *migrateTrainsToId_;
        events_.push_back({DataChangedEvent::EntityType::Train,
                           DataChangedEvent::ChangeType::Modified, tid});
        undoEvents_.push_back({DataChangedEvent::EntityType::Train,
                               DataChangedEvent::ChangeType::Modified, tid});
    }

    for (const auto& rangeId : affectedRanges_) {
        doc.trainNumberRanges.at(rangeId).defaultTrainTypeId = migrateTrainsToId_;
        events_.push_back({DataChangedEvent::EntityType::TrainNumberRange,
                           DataChangedEvent::ChangeType::Modified, rangeId});
        undoEvents_.push_back(events_.back());
    }

    doc.trainTypes.erase(it);
    events_.push_back({DataChangedEvent::EntityType::TrainType,
                       DataChangedEvent::ChangeType::Deleted, targetId_});
    undoEvents_.push_back({DataChangedEvent::EntityType::TrainType,
                           DataChangedEvent::ChangeType::Created, targetId_});
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteTrainTypeCommand::undo(ProjectDocument& doc) {
    if (!removedType_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing TrainType snapshot.");
    }
    doc.trainTypes[targetId_] = *removedType_;
    for (const auto& rangeId : affectedRanges_) {
        doc.trainNumberRanges.at(rangeId).defaultTrainTypeId = targetId_;
    }
    for (const auto& child : previousChildren_) {
        doc.trainTypes[child.id] = child;
    }
    for (const auto& [tid, oldTypeId] : migratedTrains_) {
        auto it = doc.trains.find(tid);
        if (it != doc.trains.end()) {
            it->second.trainTypeId = oldTypeId;
        }
    }
    return OperationResult<void>::ok();
}

OperationResult<void> ResetDefaultTrainTypesCommand::execute(ProjectDocument& doc) {
    // 若有列车引用了将被移除的种别则拒绝直接重置，确保引用完整
    const auto presets = defaultTrainTypePresets();
    std::unordered_set<TrainTypeID> presetIds;
    for (const auto& p : presets) presetIds.insert(p.id);
    for (const auto& [tid, tr] : doc.trains) {
        if (!tr.trainTypeId.empty() && presetIds.count(tr.trainTypeId) == 0) {
            return OperationResult<void>::fail(
                "TRAIN_TYPE_IN_USE",
                "Train " + tr.trainNumber + " references custom type " + tr.trainTypeId);
        }
    }

    previousTypes_ = doc.trainTypes;
    doc.trainTypes.clear();
    for (const auto& p : presets) {
        doc.trainTypes.emplace(p.id, p);
    }
    events_ = {{DataChangedEvent::EntityType::TrainType,
                DataChangedEvent::ChangeType::Modified, ""}};
    clearedRangeBindings_.clear();
    for (auto& [rangeId, range] : doc.trainNumberRanges) {
        if (!range.defaultTrainTypeId || presetIds.count(*range.defaultTrainTypeId) != 0) continue;
        clearedRangeBindings_.emplace_back(rangeId, *range.defaultTrainTypeId);
        range.defaultTrainTypeId.reset();
        events_.push_back({DataChangedEvent::EntityType::TrainNumberRange,
                           DataChangedEvent::ChangeType::Modified, rangeId});
    }
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ResetDefaultTrainTypesCommand::undo(ProjectDocument& doc) {
    doc.trainTypes = previousTypes_;
    for (const auto& [rangeId, typeId] : clearedRangeBindings_) {
        doc.trainNumberRanges.at(rangeId).defaultTrainTypeId = typeId;
    }
    return OperationResult<void>::ok();
}

// ============================================================================
// Train & TrainRoute 命令
// ============================================================================

namespace {
OperationResult<void> validateNewTrain(const ProjectDocument& doc, const Train& train,
                                       bool duplicateInBatch = false) {
    if (train.id.empty()) {
        return OperationResult<void>::fail("INVALID_TRAIN_ID", "Train ID cannot be empty.");
    }
    if (train.trainNumber.empty()) {
        return OperationResult<void>::fail("EMPTY_TRAIN_NUMBER", "Train number cannot be empty.");
    }
    if (duplicateInBatch || doc.trains.count(train.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_TRAIN_ID",
                                           "Train ID already exists: " + train.id);
    }
    if (!train.trainTypeId.empty() && doc.trainTypes.count(train.trainTypeId) == 0) {
        return OperationResult<void>::fail("TRAIN_MISSING_TYPE",
                                           "TrainType does not exist: " + train.trainTypeId);
    }
    return OperationResult<void>::ok();
}
} // namespace

CreateTrainCommand::CreateTrainCommand(Train train) : train_(std::move(train)) {}

OperationResult<void> CreateTrainCommand::execute(ProjectDocument& doc) {
    auto result = validateNewTrain(doc, train_);
    if (!result.success) return result;
    if (train_.baseTrainId) {
        result = template_binding::validate(doc, train_.id, train_.route, *train_.baseTrainId);
        if (!result.success) return result;
    }
    if (train_.schedule.id.empty()) train_.schedule.id = "sched_" + train_.id;

    doc.trains.emplace(train_.id, train_);
    events_ = {{DataChangedEvent::EntityType::Train,
                DataChangedEvent::ChangeType::Created, train_.id}};
    undoEvents_ = {{DataChangedEvent::EntityType::Train,
                    DataChangedEvent::ChangeType::Deleted, train_.id}};
    return OperationResult<void>::ok();
}

OperationResult<void> CreateTrainCommand::undo(ProjectDocument& doc) {
    doc.trains.erase(train_.id);
    return OperationResult<void>::ok();
}

void ImportTrainsCommand::addTrain(Train&& train) {
    if (applied_) throw std::logic_error("Cannot append to an applied import.");
    if (firstDuplicate_) return;
    if (train.schedule.id.empty()) train.schedule.id = "sched_" + train.id;
    // 先独立取得键；try_emplace 失败时不移动实参。保留首个重复项，
    // 让它之前的缺种别、工程 ID 冲突等错误仍按旧顺序优先返回。
    TrainID id = train.id;
    if (!pending_.try_emplace(id, std::move(train)).second) {
        firstDuplicate_ = std::move(train);
        return;
    }
    ids_.push_back(std::move(id));
}

OperationResult<void> ImportTrainsCommand::execute(ProjectDocument& doc) {
    if (applied_) return OperationResult<void>::fail("CANNOT_REDO", "Import already applied.");
    events_.clear();
    undoEvents_.clear();
    for (const auto& id : ids_) {
        auto result = validateNewTrain(doc, pending_.at(id));
        if (!result.success) return result;
    }
    if (firstDuplicate_) return validateNewTrain(doc, *firstDuplicate_, true);

    events_.reserve(ids_.size());
    undoEvents_.reserve(ids_.size());
    for (const auto& id : ids_)
        events_.push_back({DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Created, id});
    for (auto it = ids_.rbegin(); it != ids_.rend(); ++it)
        undoEvents_.push_back({DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Deleted, *it});

    // 所有可失败的校验先完成。新工程可直接交换整张表，增量导入只转移本批节点。
    if (doc.trains.empty()) {
        doc.trains.swap(pending_);
    } else if (!ids_.empty()) {
        doc.trains.reserve(doc.trains.size() + ids_.size());
        for (const auto& id : ids_) doc.trains.insert(pending_.extract(id));
    }
    applied_ = true;
    return OperationResult<void>::ok();
}

OperationResult<void> ImportTrainsCommand::undo(ProjectDocument& doc) {
    if (!applied_) return OperationResult<void>::fail("CANNOT_UNDO", "Import not applied.");
    for (const auto& id : ids_) {
        auto it = doc.trains.find(id);
        if (it == doc.trains.end() || it->second.id != id)
            return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + id);
    }
    if (doc.trains.size() == ids_.size()) {
        doc.trains.swap(pending_);
    } else if (!ids_.empty()) {
        pending_.reserve(ids_.size());
        for (const auto& id : ids_) pending_.insert(doc.trains.extract(id));
    }
    applied_ = false;
    return OperationResult<void>::ok();
}

ModifyTrainCommand::ModifyTrainCommand(TrainID trainId,
                                       std::string trainNumber,
                                       std::string trainName,
                                       TrainTypeID trainTypeId,
                                       std::string formation,
                                       std::string directionLabel)
    : trainId_(std::move(trainId)),
      trainNumber_(std::move(trainNumber)),
      trainName_(std::move(trainName)),
      trainTypeId_(std::move(trainTypeId)),
      formation_(std::move(formation)),
      directionLabel_(std::move(directionLabel)) {}

OperationResult<void> ModifyTrainCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    if (trainNumber_.empty()) {
        return OperationResult<void>::fail("EMPTY_TRAIN_NUMBER", "Train number cannot be empty.");
    }
    if (!trainTypeId_.empty() && doc.trainTypes.count(trainTypeId_) == 0) {
        return OperationResult<void>::fail("TRAIN_MISSING_TYPE",
                                           "TrainType does not exist: " + trainTypeId_);
    }

    oldNumber_ = it->second.trainNumber;
    oldName_ = it->second.trainName;
    oldTypeId_ = it->second.trainTypeId;
    oldFormation_ = it->second.formation;
    oldDirLabel_ = it->second.directionLabel;

    it->second.trainNumber = trainNumber_;
    it->second.trainName = trainName_;
    it->second.trainTypeId = trainTypeId_;
    it->second.formation = formation_;
    it->second.directionLabel = directionLabel_;

    oldSyncedChildrenTypes_.clear();
    events_ = {{DataChangedEvent::EntityType::Train,
                DataChangedEvent::ChangeType::Modified, trainId_}};

    if (!trainTypeId_.empty()) {
        std::vector<TrainID> childIds;
        for (const auto& [cid, tr] : doc.trains) {
            if (cid != trainId_ && tr.baseTrainId.has_value() && *tr.baseTrainId == trainId_ &&
                tr.syncWithBase) {
                childIds.push_back(cid);
            }
        }
        std::sort(childIds.begin(), childIds.end());
        for (const auto& cid : childIds) {
            Train& child = doc.trains.at(cid);
            if (child.trainTypeId != trainTypeId_) {
                oldSyncedChildrenTypes_.emplace_back(cid, child.trainTypeId);
                child.trainTypeId = trainTypeId_;
                events_.push_back({DataChangedEvent::EntityType::Train,
                                   DataChangedEvent::ChangeType::Modified, cid});
            }
        }
    }

    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyTrainCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.trainNumber = oldNumber_;
    it->second.trainName = oldName_;
    it->second.trainTypeId = oldTypeId_;
    it->second.formation = oldFormation_;
    it->second.directionLabel = oldDirLabel_;
    for (const auto& [cid, oldChildTypeId] : oldSyncedChildrenTypes_) {
        auto cIt = doc.trains.find(cid);
        if (cIt != doc.trains.end()) {
            cIt->second.trainTypeId = oldChildTypeId;
        }
    }
    return OperationResult<void>::ok();
}

bool ModifyTrainCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const ModifyTrainCommand*>(other);
    if (rhs->trainId_ != trainId_) return false;
    trainNumber_ = rhs->trainNumber_;
    trainName_ = rhs->trainName_;
    trainTypeId_ = rhs->trainTypeId_;
    formation_ = rhs->formation_;
    directionLabel_ = rhs->directionLabel_;
    for (const auto& [cid, oldChildTypeId] : rhs->oldSyncedChildrenTypes_) {
        const bool alreadyRecorded = std::any_of(
            oldSyncedChildrenTypes_.begin(), oldSyncedChildrenTypes_.end(),
            [&](const auto& entry) { return entry.first == cid; });
        if (!alreadyRecorded) {
            oldSyncedChildrenTypes_.emplace_back(cid, oldChildTypeId);
            events_.push_back({DataChangedEvent::EntityType::Train,
                               DataChangedEvent::ChangeType::Modified, cid});
        }
    }
    undoEvents_ = events_;
    return true;
}

DeleteTrainCommand::DeleteTrainCommand(TrainID trainId) : trainId_(std::move(trainId)) {}

OperationResult<void> DeleteTrainCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    previous_ = it->second;
    doc.trains.erase(it);

    detachedChildrenSync_.clear();
    events_ = {{DataChangedEvent::EntityType::Train,
                DataChangedEvent::ChangeType::Deleted, trainId_}};
    undoEvents_ = {{DataChangedEvent::EntityType::Train,
                    DataChangedEvent::ChangeType::Created, trainId_}};

    for (auto& [cid, child] : doc.trains) {
        if (child.baseTrainId && *child.baseTrainId == trainId_) {
            detachedChildrenSync_.emplace_back(cid, child.syncWithBase);
            child.baseTrainId.reset();
            child.syncWithBase = false;
            events_.push_back({DataChangedEvent::EntityType::Train,
                               DataChangedEvent::ChangeType::Modified, cid});
            undoEvents_.push_back({DataChangedEvent::EntityType::Train,
                                   DataChangedEvent::ChangeType::Modified, cid});
        }
    }
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteTrainCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing Train snapshot.");
    }
    doc.trains.emplace(trainId_, *previous_);
    for (const auto& [cid, oldSync] : detachedChildrenSync_) {
        if (auto cIt = doc.trains.find(cid); cIt != doc.trains.end()) {
            cIt->second.baseTrainId = trainId_;
            cIt->second.syncWithBase = oldSync;
        }
    }
    return OperationResult<void>::ok();
}

ReplaceTrainCommand::ReplaceTrainCommand(Train newTrain) : newTrain_(std::move(newTrain)) {}

OperationResult<void> ReplaceTrainCommand::execute(ProjectDocument& doc) {
    if (newTrain_.id.empty()) {
        return OperationResult<void>::fail("INVALID_TRAIN_ID", "Train ID cannot be empty.");
    }
    auto it = doc.trains.find(newTrain_.id);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + newTrain_.id);
    }
    if (newTrain_.trainNumber.empty()) {
        return OperationResult<void>::fail("EMPTY_TRAIN_NUMBER", "Train number cannot be empty.");
    }
    if (!newTrain_.trainTypeId.empty() && doc.trainTypes.count(newTrain_.trainTypeId) == 0) {
        return OperationResult<void>::fail("TRAIN_MISSING_TYPE",
                                           "TrainType does not exist: " + newTrain_.trainTypeId);
    }
    if (newTrain_.schedule.id.empty()) {
        newTrain_.schedule.id = "sched_" + newTrain_.id;
    }

    oldTrain_ = it->second;
    it->second = newTrain_;
    events_ = {
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, newTrain_.id},
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified,
         newTrain_.id},
    };
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ReplaceTrainCommand::undo(ProjectDocument& doc) {
    if (!oldTrain_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing previous Train snapshot.");
    }
    doc.trains[oldTrain_->id] = *oldTrain_;
    return OperationResult<void>::ok();
}

SetTrainTemplateOptionsCommand::SetTrainTemplateOptionsCommand(TrainID trainId,
                                                               bool isTemplateOnly,
                                                               std::optional<TrainID> baseTrainId,
                                                               bool syncWithBase,
                                                               int64_t baseTimeOffsetSeconds)
    : trainId_(std::move(trainId)),
      isTemplateOnly_(isTemplateOnly),
      baseTrainId_(std::move(baseTrainId)),
      syncWithBase_(syncWithBase),
      baseTimeOffsetSeconds_(baseTimeOffsetSeconds) {}

OperationResult<void> SetTrainTemplateOptionsCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    // A broken legacy link must still be pausable or removable.
    if (baseTrainId_ && (syncWithBase_ || baseTrainId_ != it->second.baseTrainId)) {
        auto result = template_binding::validate(doc, trainId_, it->second.route, *baseTrainId_);
        if (!result.success) return result;
    }

    oldTemplateOnly_ = it->second.isTemplateOnly;
    oldBaseTrainId_ = it->second.baseTrainId;
    oldSyncWithBase_ = it->second.syncWithBase;
    oldBaseTimeOffsetSeconds_ = it->second.baseTimeOffsetSeconds;
    oldScheduleIfResynced_.reset();
    oldTrainTypeIfResynced_.reset();

    it->second.isTemplateOnly = isTemplateOnly_;
    it->second.baseTrainId = baseTrainId_;
    it->second.syncWithBase = baseTrainId_.has_value() && syncWithBase_;
    it->second.baseTimeOffsetSeconds = baseTimeOffsetSeconds_;

    events_ = {{DataChangedEvent::EntityType::Train,
                DataChangedEvent::ChangeType::Modified, trainId_}};

    // 若开启随基底同步，立即根据基底车次更新一次种别与停站偏移时刻
    if (it->second.syncWithBase && baseTrainId_) {
        const auto& base = doc.trains.at(*baseTrainId_);
        if (!base.trainTypeId.empty() && it->second.trainTypeId != base.trainTypeId) {
            oldTrainTypeIfResynced_ = it->second.trainTypeId;
            it->second.trainTypeId = base.trainTypeId;
        }
        oldScheduleIfResynced_ = it->second.schedule;
        buildDerivedScheduleFromBase(base.schedule, it->second.route,
                                     it->second.baseTimeOffsetSeconds, it->second.schedule);
        events_.push_back({DataChangedEvent::EntityType::Schedule,
                           DataChangedEvent::ChangeType::Modified, trainId_});
    }

    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> SetTrainTemplateOptionsCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.isTemplateOnly = oldTemplateOnly_;
    it->second.baseTrainId = oldBaseTrainId_;
    it->second.syncWithBase = oldSyncWithBase_;
    it->second.baseTimeOffsetSeconds = oldBaseTimeOffsetSeconds_;
    if (oldTrainTypeIfResynced_.has_value()) {
        it->second.trainTypeId = *oldTrainTypeIfResynced_;
    }
    if (oldScheduleIfResynced_) {
        it->second.schedule = *oldScheduleIfResynced_;
    }
    return OperationResult<void>::ok();
}

SetTrainRouteCommand::SetTrainRouteCommand(TrainID trainId,
                                           TrainRoute newRoute,
                                           bool reconcileSchedule,
                                           std::string customDesc,
                                           bool initNewRecordsAsStop)
    : trainId_(std::move(trainId)),
      newRoute_(std::move(newRoute)),
      reconcileSchedule_(reconcileSchedule),
      initNewRecordsAsStop_(initNewRecordsAsStop),
      customDesc_(std::move(customDesc)) {}

OperationResult<void> SetTrainRouteCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }

    if (newRoute_.occurrences.size() == 1) {
        return OperationResult<void>::fail(
            "INCOMPLETE_ROUTE",
            "Cannot save a route with only 1 station; select at least 2 stations or clear route.");
    }

    if (!newRoute_.occurrences.empty()) {
        const auto issues = RouteService::validateRoute(doc.railwayNetwork, newRoute_);
        for (const auto& issue : issues) {
            if (issue.severity == ValidationSeverity::Basic ||
                issue.severity == ValidationSeverity::Structural) {
                return OperationResult<void>::fail(issue.errorCode, issue.message);
            }
        }
    }

    oldRoute_ = it->second.route;
    oldSchedule_ = it->second.schedule;

    TrainRoute alignedRoute = newRoute_;
    if (reconcileSchedule_) {
        const RouteDiff diff = RouteService::alignAndDiff(oldRoute_, alignedRoute);
        std::unordered_set<OccurrenceID> keptOldIds;
        for (const auto& [oldId, _] : diff.kept) {
            keptOldIds.insert(oldId);
        }
        it->second.schedule =
            TimetableService::reconcileSchedule(oldSchedule_, alignedRoute, keptOldIds);
        for (std::size_t i = 0; i < it->second.schedule.records.size(); ++i) {
            auto& rec = it->second.schedule.records[i];
            const Station* st = doc.railwayNetwork.getStation(rec.stationId);
            const bool isEndpoint = (i == 0 || i + 1 == it->second.schedule.records.size());
            if (initNewRecordsAsStop_ && !keptOldIds.count(rec.occurrenceId)) {
                rec.stopType =
                    (st && (st->isSignalBox() || (st->isDepot() && !isEndpoint)))
                        ? StopType::Pass
                        : StopType::Stop;
            } else if (st && st->isSignalBox() && rec.stopType == StopType::Stop) {
                rec.stopType = StopType::Pass;
                TimetableService::normalizeRecord(rec, false, false);
            }
        }
    } else {
        it->second.schedule = TimetableService::initializeSchedule(
            doc, alignedRoute, it->second.trainTypeId, ScheduleInitMode::Blank,
            oldSchedule_.id.empty() ? ("sched_" + trainId_) : oldSchedule_.id);
    }
    it->second.route = std::move(alignedRoute);

    events_ = {
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> SetTrainRouteCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.route = oldRoute_;
    it->second.schedule = oldSchedule_;
    return OperationResult<void>::ok();
}

ClearTrainRouteCommand::ClearTrainRouteCommand(TrainID trainId) : trainId_(std::move(trainId)) {}

OperationResult<void> ClearTrainRouteCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    oldRoute_ = it->second.route;
    oldSchedule_ = it->second.schedule;

    it->second.route = TrainRoute{};
    it->second.schedule.records.clear();

    events_ = {
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ClearTrainRouteCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.route = oldRoute_;
    it->second.schedule = oldSchedule_;
    return OperationResult<void>::ok();
}

MigrateTrainForSectionSplitCommand::MigrateTrainForSectionSplitCommand(
    TrainID trainId,
    StationID insertedNodeId,
    std::unordered_map<SectionID, std::pair<SectionID, SectionID>> splitMap,
    StopType insertedStopType)
    : trainId_(std::move(trainId)),
      insertedNodeId_(std::move(insertedNodeId)),
      splitMap_(std::move(splitMap)),
      insertedStopType_(insertedStopType) {}

OperationResult<void> MigrateTrainForSectionSplitCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    const Station* insSt = doc.railwayNetwork.getStation(insertedNodeId_);
    if (!insSt) {
        return OperationResult<void>::fail("STATION_NOT_FOUND",
                                           "Inserted node not found: " + insertedNodeId_);
    }
    if (insSt->isSignalBox() && insertedStopType_ == StopType::Stop) {
        insertedStopType_ = StopType::Pass;
    }

    Train& train = it->second;
    oldRoute_ = train.route;
    oldSchedule_ = train.schedule;

    if (oldRoute_.occurrences.size() < 2 ||
        oldRoute_.sectionIds.size() + 1 != oldRoute_.occurrences.size()) {
        return OperationResult<void>::ok();
    }

    std::unordered_set<OccurrenceID> usedOccIds;
    usedOccIds.reserve(oldRoute_.occurrences.size() * 2);
    for (const auto& occ : oldRoute_.occurrences) {
        if (!occ.occurrenceId.empty()) {
            usedOccIds.insert(occ.occurrenceId);
        }
    }
    std::size_t occCounter = 1;
    auto nextOccId = [&]() -> OccurrenceID {
        while (true) {
            OccurrenceID cand = "occ_split_" + std::to_string(occCounter++);
            if (usedOccIds.insert(cand).second) {
                return cand;
            }
        }
    };

    std::unordered_map<OccurrenceID, ScheduleRecord> recByOcc;
    recByOcc.reserve(oldSchedule_.records.size());
    for (const auto& rec : oldSchedule_.records) {
        recByOcc[rec.occurrenceId] = rec;
    }

    TrainRoute nextRoute;
    nextRoute.anchorOccurrenceIds = oldRoute_.anchorOccurrenceIds;
    Schedule nextSched;
    nextSched.id = oldSchedule_.id.empty() ? ("sched_" + trainId_) : oldSchedule_.id;

    auto pushExistingOcc = [&](const RouteOccurrence& occ) {
        nextRoute.occurrences.push_back(occ);
        auto rIt = recByOcc.find(occ.occurrenceId);
        if (rIt != recByOcc.end()) {
            nextSched.records.push_back(rIt->second);
        } else {
            ScheduleRecord rec;
            rec.occurrenceId = occ.occurrenceId;
            rec.stationId = occ.stationId;
            rec.stopType = StopType::None;
            nextSched.records.push_back(std::move(rec));
        }
    };

    pushExistingOcc(oldRoute_.occurrences.front());
    for (std::size_t h = 0; h < oldRoute_.sectionIds.size(); ++h) {
        const SectionID& secId = oldRoute_.sectionIds[h];
        const TraversalDirection dir =
            (h < oldRoute_.directions.size()) ? oldRoute_.directions[h]
                                              : TraversalDirection::StartToEnd;
        auto spIt = splitMap_.find(secId);
        if (spIt != splitMap_.end()) {
            const SectionID& leftSec = spIt->second.first;
            const SectionID& rightSec = spIt->second.second;
            const OccurrenceID midOccId = nextOccId();
            nextRoute.occurrences.push_back(RouteOccurrence{midOccId, insertedNodeId_});

            ScheduleRecord midRec;
            midRec.occurrenceId = midOccId;
            midRec.stationId = insertedNodeId_;
            midRec.stopType = insertedStopType_;
            nextSched.records.push_back(std::move(midRec));

            if (dir == TraversalDirection::StartToEnd) {
                nextRoute.sectionIds.push_back(leftSec);
                nextRoute.sectionIds.push_back(rightSec);
            } else {
                nextRoute.sectionIds.push_back(rightSec);
                nextRoute.sectionIds.push_back(leftSec);
            }
            nextRoute.directions.push_back(dir);
            nextRoute.directions.push_back(dir);
        } else {
            nextRoute.sectionIds.push_back(secId);
            nextRoute.directions.push_back(dir);
        }
        pushExistingOcc(oldRoute_.occurrences[h + 1]);
    }

    train.route = std::move(nextRoute);
    train.schedule = std::move(nextSched);

    events_ = {
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> MigrateTrainForSectionSplitCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.route = oldRoute_;
    it->second.schedule = oldSchedule_;
    return OperationResult<void>::ok();
}

// ============================================================================
// Schedule 命令
// ============================================================================

ModifyScheduleCommand::ModifyScheduleCommand(TrainID trainId,
                                             Schedule newSchedule,
                                             std::string customDesc)
    : trainId_(std::move(trainId)),
      newSchedule_(std::move(newSchedule)),
      customDesc_(std::move(customDesc)) {}

OperationResult<void> ModifyScheduleCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    if (newSchedule_.records.size() != it->second.route.occurrences.size()) {
        return OperationResult<void>::fail(
            "SCHEDULE_ROUTE_MISMATCH",
            "Schedule records count must match TrainRoute occurrences count.");
    }
    for (std::size_t i = 0; i < newSchedule_.records.size(); ++i) {
        const auto& rec = newSchedule_.records[i];
        const auto& occ = it->second.route.occurrences[i];
        if (rec.occurrenceId != occ.occurrenceId || rec.stationId != occ.stationId) {
            return OperationResult<void>::fail(
                "SCHEDULE_OCCURRENCE_MISMATCH",
                "Schedule record does not match TrainRoute occurrence at index " +
                    std::to_string(i));
        }
        if ((rec.arrivalTime && !rec.arrivalTime->isValid()) ||
            (rec.departureTime && !rec.departureTime->isValid())) {
            return OperationResult<void>::fail("NEGATIVE_SERVICE_TIME",
                                               "Schedule times cannot be negative.");
        }
        const Station* st = doc.railwayNetwork.getStation(rec.stationId);
        if (st && st->isSignalBox()) {
            if (rec.stopType == StopType::Stop) {
                return OperationResult<void>::fail(
                    "SIGNAL_BOX_STOP_FORBIDDEN",
                    "SignalBox cannot be scheduled with StopType::Stop: " + st->name);
            }
            if (rec.stopType == StopType::Pass && rec.arrivalTime.has_value()) {
                return OperationResult<void>::fail(
                    "PASS_HAS_ARRIVAL_TIME",
                    "SignalBox Pass record must not contain arrivalTime.");
            }
        }
    }

    oldSchedule_ = it->second.schedule;
    if (newSchedule_.id.empty()) {
        newSchedule_.id = oldSchedule_.id.empty() ? ("sched_" + trainId_) : oldSchedule_.id;
    }
    it->second.schedule = newSchedule_;

    events_ = {
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    syncDerivedChildrenSchedules(doc, trainId_, oldSyncedChildren_, events_);
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyScheduleCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.schedule = oldSchedule_;
    restoreDerivedChildrenSchedules(doc, oldSyncedChildren_);
    return OperationResult<void>::ok();
}

bool ModifyScheduleCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const ModifyScheduleCommand*>(other);
    if (rhs->trainId_ != trainId_ || rhs->customDesc_ != customDesc_ ||
        customDesc_.empty()) {
        return false;
    }
    newSchedule_ = rhs->newSchedule_;
    return true;
}

InitializeScheduleCommand::InitializeScheduleCommand(TrainID trainId, ScheduleInitMode mode)
    : trainId_(std::move(trainId)), mode_(mode) {}

OperationResult<void> InitializeScheduleCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    oldSchedule_ = it->second.schedule;
    const ScheduleID sid = oldSchedule_.id.empty() ? ("sched_" + trainId_) : oldSchedule_.id;
    it->second.schedule = TimetableService::initializeSchedule(
        doc, it->second.route, it->second.trainTypeId, mode_, sid);

    events_ = {
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    syncDerivedChildrenSchedules(doc, trainId_, oldSyncedChildren_, events_);
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> InitializeScheduleCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.schedule = oldSchedule_;
    restoreDerivedChildrenSchedules(doc, oldSyncedChildren_);
    return OperationResult<void>::ok();
}

ShiftScheduleCommand::ShiftScheduleCommand(TrainID trainId,
                                           int64_t deltaSeconds,
                                           std::size_t startIdx,
                                           std::size_t endIdx)
    : trainId_(std::move(trainId)),
      deltaSeconds_(deltaSeconds),
      startIdx_(startIdx),
      endIdx_(endIdx) {}

OperationResult<void> ShiftScheduleCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    auto shifted = TimetableService::shiftSchedule(it->second.schedule, deltaSeconds_, startIdx_, endIdx_);
    if (!shifted.success) {
        return OperationResult<void>::fail(shifted.errorCode, shifted.errorMessage);
    }
    oldSchedule_ = it->second.schedule;
    it->second.schedule = std::move(shifted.value);

    events_ = {
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    syncDerivedChildrenSchedules(doc, trainId_, oldSyncedChildren_, events_);
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ShiftScheduleCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.schedule = oldSchedule_;
    restoreDerivedChildrenSchedules(doc, oldSyncedChildren_);
    return OperationResult<void>::ok();
}

FillInterpolationCommand::FillInterpolationCommand(TrainID trainId,
                                                   std::size_t startIdx,
                                                   std::size_t endIdx)
    : trainId_(std::move(trainId)), startIdx_(startIdx), endIdx_(endIdx) {}

OperationResult<void> FillInterpolationCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    auto res = TimetableService::interpolateLinear(it->second.schedule, startIdx_, endIdx_);
    if (!res.success) {
        return OperationResult<void>::fail(res.errorCode, res.errorMessage);
    }
    oldSchedule_ = it->second.schedule;
    it->second.schedule = std::move(res.value);

    events_ = {
        {DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, trainId_},
        {DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_},
    };
    syncDerivedChildrenSchedules(doc, trainId_, oldSyncedChildren_, events_);
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> FillInterpolationCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) {
        return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Train not found: " + trainId_);
    }
    it->second.schedule = oldSchedule_;
    restoreDerivedChildrenSchedules(doc, oldSyncedChildren_);
    return OperationResult<void>::ok();
}

// ============================================================================
// 自定义车次号段（TrainNumberRange）命令
// ============================================================================

CreateTrainNumberRangeCommand::CreateTrainNumberRangeCommand(TrainNumberRange range)
    : range_(std::move(range)) {}

OperationResult<void> CreateTrainNumberRangeCommand::execute(ProjectDocument& doc) {
    auto v = validateNumberRangeCandidate(doc, range_, false);
    if (!v.success) return v;
    if (doc.trainNumberRanges.count(range_.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_NUMBER_RANGE_ID",
                                           "TrainNumberRange ID already exists: " + range_.id);
    }
    doc.trainNumberRanges.emplace(range_.id, range_);
    events_ = {{DataChangedEvent::EntityType::TrainNumberRange,
                DataChangedEvent::ChangeType::Created, range_.id}};
    undoEvents_ = {{DataChangedEvent::EntityType::TrainNumberRange,
                    DataChangedEvent::ChangeType::Deleted, range_.id}};
    return OperationResult<void>::ok();
}

OperationResult<void> CreateTrainNumberRangeCommand::undo(ProjectDocument& doc) {
    doc.trainNumberRanges.erase(range_.id);
    return OperationResult<void>::ok();
}

ModifyTrainNumberRangeCommand::ModifyTrainNumberRangeCommand(TrainNumberRange updated)
    : updated_(std::move(updated)) {}

OperationResult<void> ModifyTrainNumberRangeCommand::execute(ProjectDocument& doc) {
    auto it = doc.trainNumberRanges.find(updated_.id);
    if (it == doc.trainNumberRanges.end()) {
        return OperationResult<void>::fail("NUMBER_RANGE_NOT_FOUND",
                                           "TrainNumberRange not found: " + updated_.id);
    }
    auto v = validateNumberRangeCandidate(doc, updated_, true);
    if (!v.success) return v;

    previous_ = it->second;
    it->second = updated_;
    events_ = {{DataChangedEvent::EntityType::TrainNumberRange,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyTrainNumberRangeCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing TrainNumberRange snapshot.");
    }
    doc.trainNumberRanges[updated_.id] = *previous_;
    return OperationResult<void>::ok();
}

DeleteTrainNumberRangeCommand::DeleteTrainNumberRangeCommand(NumberRangeID rangeId)
    : rangeId_(std::move(rangeId)) {}

OperationResult<void> DeleteTrainNumberRangeCommand::execute(ProjectDocument& doc) {
    auto it = doc.trainNumberRanges.find(rangeId_);
    if (it == doc.trainNumberRanges.end()) {
        return OperationResult<void>::fail("NUMBER_RANGE_NOT_FOUND",
                                           "TrainNumberRange not found: " + rangeId_);
    }
    previous_ = it->second;
    const std::optional<NumberRangeID> promotedParent = previous_->parentRangeId;
    reparentedChildIds_.clear();

    events_.clear();
    undoEvents_.clear();
    for (auto& [cid, child] : doc.trainNumberRanges) {
        if (cid != rangeId_ && child.parentRangeId && *child.parentRangeId == rangeId_) {
            reparentedChildIds_.push_back(cid);
            child.parentRangeId = promotedParent;
            events_.push_back({DataChangedEvent::EntityType::TrainNumberRange,
                               DataChangedEvent::ChangeType::Modified, cid});
        }
    }
    std::sort(reparentedChildIds_.begin(), reparentedChildIds_.end());

    doc.trainNumberRanges.erase(it);
    events_.push_back({DataChangedEvent::EntityType::TrainNumberRange,
                       DataChangedEvent::ChangeType::Deleted, rangeId_});
    undoEvents_.push_back({DataChangedEvent::EntityType::TrainNumberRange,
                           DataChangedEvent::ChangeType::Created, rangeId_});
    for (const auto& cid : reparentedChildIds_) {
        undoEvents_.push_back({DataChangedEvent::EntityType::TrainNumberRange,
                               DataChangedEvent::ChangeType::Modified, cid});
    }
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteTrainNumberRangeCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing TrainNumberRange snapshot.");
    }
    doc.trainNumberRanges.emplace(rangeId_, *previous_);
    for (const auto& cid : reparentedChildIds_) {
        auto cIt = doc.trainNumberRanges.find(cid);
        if (cIt != doc.trainNumberRanges.end()) {
            cIt->second.parentRangeId = rangeId_;
        }
    }
    return OperationResult<void>::ok();
}

// ============================================================================
// 便利构建器
// ============================================================================

std::vector<TrainType> defaultTrainTypePresets() {
    TrainType local;
    local.id = "tt_local";
    local.name = "各停";
    local.diaName = "各";
    local.level = 0;
    local.defaultStopLevel = 0;
    local.runTimeFactor = 1.0;
    local.color = "#475569";
    local.lineStyle = LineStyleEnum::Solid;

    TrainType rapid;
    rapid.id = "tt_rapid";
    rapid.name = "快速";
    rapid.diaName = "快";
    rapid.level = 3;
    rapid.defaultStopLevel = 3;
    rapid.runTimeFactor = 0.85;
    rapid.color = "#0284C7";
    rapid.lineStyle = LineStyleEnum::Solid;

    TrainType express;
    express.id = "tt_express";
    express.name = "特急";
    express.diaName = "特";
    express.level = 6;
    express.defaultStopLevel = 6;
    express.runTimeFactor = 0.7;
    express.color = "#E60033";
    express.lineStyle = LineStyleEnum::Solid;

    return {local, rapid, express};
}

std::vector<TrainNumberRange> defaultTrainNumberRanges() {
    TrainNumberRange g;
    g.id = "nr_g";
    g.label = "高铁";
    g.prefix = "G";
    g.startNumber = 1;
    g.endNumber = 999;
    g.step = 1;
    g.zeroPadWidth = 0;
    g.defaultTrainTypeId = std::string("tt_express");

    TrainNumberRange d;
    d.id = "nr_d";
    d.label = "动车";
    d.prefix = "D";
    d.startNumber = 1;
    d.endNumber = 999;
    d.step = 1;
    d.zeroPadWidth = 0;
    d.defaultTrainTypeId = std::string("tt_rapid");

    TrainNumberRange c;
    c.id = "nr_c";
    c.label = "城际";
    c.prefix = "C";
    c.startNumber = 1;
    c.endNumber = 999;
    c.step = 1;
    c.zeroPadWidth = 0;
    c.defaultTrainTypeId = std::string("tt_local");

    return {g, d, c};
}

std::string formatTrainNumberInRange(const TrainNumberRange& range, int num) {
    std::string numStr = std::to_string(std::max(0, num));
    if (range.zeroPadWidth > 0 &&
        static_cast<int>(numStr.size()) < range.zeroPadWidth) {
        numStr = std::string(static_cast<std::size_t>(range.zeroPadWidth - numStr.size()), '0') +
                 numStr;
    }
    return range.prefix + numStr;
}

OperationResult<void> RenumberTrainCommand::execute(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) return OperationResult<void>::fail("TRAIN_NOT_FOUND", trainId_);
    if (newTrainNumber_.empty())
        return OperationResult<void>::fail("EMPTY_TRAIN_NUMBER", "车次号不能为空");
    previousTrainNumber_ = it->second.trainNumber;
    it->second.trainNumber = newTrainNumber_;
    events_ = {{DataChangedEvent::EntityType::Train, DataChangedEvent::ChangeType::Modified, trainId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> RenumberTrainCommand::undo(ProjectDocument& doc) {
    auto it = doc.trains.find(trainId_);
    if (it == doc.trains.end()) return OperationResult<void>::fail("TRAIN_NOT_FOUND", trainId_);
    it->second.trainNumber = previousTrainNumber_;
    return OperationResult<void>::ok();
}

BatchRenumberPlan buildBatchRenumberPlan(const ProjectDocument& doc,
    const BatchRenumberFilter& filter, const BatchRenumberOptions& options) {
    BatchRenumberPlan plan;
    const auto* line = filter.lineId ? doc.railwayNetwork.getLine(*filter.lineId) : nullptr;
    if (filter.lineId && !line) {
        plan.issues.push_back("筛选线路已不存在");
        return plan;
    }
    std::unordered_set<StationID> stations;
    if (line) stations.insert(line->stationIds.begin(), line->stationIds.end());
    auto matches = [&](const Train& tr) {
        if (filter.trainTypeId && tr.trainTypeId != *filter.trainTypeId) return false;
        if (!filter.directionLabel.empty() && tr.directionLabel != filter.directionLabel) return false;
        if (!filter.nimbyScheduleId.empty() &&
            (!tr.nimbySource || tr.nimbySource->scheduleId != filter.nimbyScheduleId)) return false;
        if (!line) return true;
        for (const auto& id : tr.route.sectionIds) if (line->containsSection(id)) return true;
        for (const auto& occ : tr.route.occurrences) if (stations.count(occ.stationId)) return true;
        return false;
    };
    // 从未参与的车次直接建立预留池，兼容旧工程里多人共用同一号码。
    std::unordered_set<std::string> reserved;
    for (const auto& [id, tr] : doc.trains) {
        if (tr.isTemplateOnly) continue;
        const bool inScope = matches(tr);
        const bool excluded = filter.excludedTrainIds.count(id);
        if (!inScope || excluded) reserved.insert(tr.trainNumber);
        if (!inScope) continue;
        auto& row = plan.items.emplace_back();
        row.trainId = id;
        row.trainName = tr.trainName;
        if (auto it = doc.trainTypes.find(tr.trainTypeId); it != doc.trainTypes.end())
            row.trainTypeName = it->second.name;
        row.directionLabel = tr.directionLabel;
        if (!tr.schedule.records.empty()) row.firstDeparture = tr.schedule.records.front().departureTime;
        row.oldTrainNumber = tr.trainNumber;
        row.excluded = excluded;
        if (excluded) {
            row.newTrainNumber = tr.trainNumber;
            ++plan.excludedCount;
        } else ++plan.eligibleCount;
    }
    auto time = [&](const BatchRenumberItem& row) {
        return row.firstDeparture ? row.firstDeparture->seconds : doc.trains.at(row.trainId).baseTimeOffsetSeconds;
    };
    std::sort(plan.items.begin(), plan.items.end(), [&](const auto& a, const auto& b) {
        return time(a) == time(b) ? a.trainId < b.trainId : time(a) < time(b);
    });
    auto range = doc.trainNumberRanges.find(options.numberRangeId);
    if (range == doc.trainNumberRanges.end() || options.stepOverride.value_or(1) <= 0) {
        plan.issues.push_back("请选择有效号段和步长");
        return plan;
    }
    const auto allocation = scanTrainNumbers(range->second, reserved, plan.eligibleCount,
                                             options.parity, options.stepOverride);
    plan.remainingCapacity = allocation.remainingCapacity;
    plan.shortageCount = allocation.shortageCount;
    if (plan.shortageCount) plan.issues.push_back("号段容量不足，缺 " + std::to_string(plan.shortageCount) + " 个号码");
    std::size_t index = 0;
    for (auto& row : plan.items) {
        if (row.excluded) continue;
        if (index == allocation.numbers.size()) {
            row.issue = "缺号";
            continue;
        }
        row.newTrainNumber = allocation.numbers[index++];
        row.changed = row.oldTrainNumber != row.newTrainNumber;
        if (row.changed) ++plan.changedCount;
    }
    return plan;
}

OperationResult<std::unique_ptr<MacroCommand>> buildBatchRenumberCommand(
    const ProjectDocument& doc, const BatchRenumberPlan& plan) {
    using Result = OperationResult<std::unique_ptr<MacroCommand>>;
    if (plan.hasBlockingIssues())
        return Result::fail("INVALID_PLAN", plan.issues.empty() ? "号段容量不足" : plan.issues.front());
    std::unordered_set<TrainID> seen, participating;
    std::unordered_set<std::string> numbers;
    auto macro = std::make_unique<MacroCommand>("批量重新分配号段");
    for (const auto& row : plan.items) {
        auto it = doc.trains.find(row.trainId);
        if (!seen.insert(row.trainId).second || it == doc.trains.end() || it->second.isTemplateOnly ||
            it->second.trainNumber != row.oldTrainNumber || !row.issue.empty() ||
            row.changed != (row.oldTrainNumber != row.newTrainNumber) || (row.excluded && row.changed))
            return Result::fail("STALE_PLAN", "改号预览已失效，请重新预览");
        if (row.excluded) continue;
        participating.insert(row.trainId);
        if (row.newTrainNumber.empty() || !numbers.insert(row.newTrainNumber).second)
            return Result::fail("INVALID_NUMBER", "车次号为空或重复 " + row.newTrainNumber);
        if (row.changed)
            macro->addCommand(std::make_unique<RenumberTrainCommand>(row.trainId, row.newTrainNumber));
    }
    for (const auto& [id, tr] : doc.trains)
        if (!tr.isTemplateOnly && !participating.count(id) && numbers.count(tr.trainNumber))
            return Result::fail("NUMBER_OCCUPIED", "车次号已占用 " + tr.trainNumber);
    return Result::ok(std::move(macro));
}

TrainNumberAllocation scanTrainNumbers(
    const TrainNumberRange& range, const std::unordered_set<std::string>& reserved,
    std::size_t count, TrainNumberParity parity, std::optional<int> stepOverride) {
    TrainNumberAllocation result;
    result.shortageCount = count;
    int64_t first = range.startNumber;
    int64_t stride = std::max(1, stepOverride.value_or(range.step));
    if (parity != TrainNumberParity::Any) {
        if ((first % 2 == 1) != (parity == TrainNumberParity::Odd)) {
            if (stride % 2 == 0) return result;
            first += stride;
        }
        if (stride % 2) stride *= 2;
    }
    if (first > range.endNumber) return result;

    // Count the progression analytically, including only canonical padded reservations.
    result.remainingCapacity = 1 + (range.endNumber - first) / stride;
    for (const auto& text : reserved) {
        if (text.compare(0, range.prefix.size(), range.prefix) != 0) continue;
        int n;
        const auto end = text.data() + text.size();
        auto parsed = std::from_chars(text.data() + range.prefix.size(), end, n);
        if (parsed.ec == std::errc{} && parsed.ptr == end && n >= first &&
            n <= range.endNumber && (n - first) % stride == 0 &&
            formatTrainNumberInRange(range, n) == text) --result.remainingCapacity;
    }
    for (int64_t n = first; n <= range.endNumber && result.shortageCount; n += stride) {
        auto number = formatTrainNumberInRange(range, static_cast<int>(n));
        if (reserved.count(number)) continue;
        result.numbers.push_back(std::move(number));
        --result.remainingCapacity;
        --result.shortageCount;
    }
    return result;
}

std::string formatTrainNumberRangeDisplay(const TrainNumberRange& range) {
    const std::string span = formatTrainNumberInRange(range, range.startNumber) + "-" +
                             formatTrainNumberInRange(range, range.endNumber);
    if (range.label.empty()) {
        return span;
    }
    return span + " / " + range.label;
}

std::vector<const core::TrainNumberRange*> sortedNumberRangesHierarchical(
    const core::ProjectDocument& doc) {
    auto lessRange = [](const TrainNumberRange* a, const TrainNumberRange* b) {
        const std::string pa = toAsciiUpper(a->prefix);
        const std::string pb = toAsciiUpper(b->prefix);
        if (pa != pb) return pa < pb;
        if (a->startNumber != b->startNumber) return a->startNumber < b->startNumber;
        if (a->endNumber != b->endNumber) return a->endNumber < b->endNumber;
        if (a->label != b->label) return a->label < b->label;
        return a->id < b->id;
    };

    std::vector<const TrainNumberRange*> roots;
    std::unordered_map<NumberRangeID, std::vector<const TrainNumberRange*>> children;
    for (const auto& [rid, r] : doc.trainNumberRanges) {
        (void)rid;
        const bool hasValidParent = r.parentRangeId && !r.parentRangeId->empty() &&
                                    *r.parentRangeId != r.id &&
                                    doc.trainNumberRanges.count(*r.parentRangeId) > 0;
        if (hasValidParent) {
            children[*r.parentRangeId].push_back(&r);
        } else {
            roots.push_back(&r);
        }
    }
    std::sort(roots.begin(), roots.end(), lessRange);
    for (auto& [pid, vec] : children) {
        (void)pid;
        std::sort(vec.begin(), vec.end(), lessRange);
    }

    std::vector<const TrainNumberRange*> ordered;
    ordered.reserve(doc.trainNumberRanges.size());
    std::unordered_set<NumberRangeID> visited;

    std::function<void(const TrainNumberRange*)> dfs = [&](const TrainNumberRange* node) {
        if (!node || !visited.insert(node->id).second) {
            return;
        }
        ordered.push_back(node);
        auto cIt = children.find(node->id);
        if (cIt != children.end()) {
            for (const TrainNumberRange* ch : cIt->second) {
                dfs(ch);
            }
        }
    };
    for (const TrainNumberRange* r : roots) {
        dfs(r);
    }
    if (ordered.size() < doc.trainNumberRanges.size()) {
        std::vector<const TrainNumberRange*> remaining;
        for (const auto& [rid, r] : doc.trainNumberRanges) {
            if (visited.count(rid) == 0) {
                remaining.push_back(&r);
            }
        }
        std::sort(remaining.begin(), remaining.end(), lessRange);
        for (const TrainNumberRange* r : remaining) {
            dfs(r);
        }
    }
    return ordered;
}

std::string formatTrainNumberRangeTreeLabel(const core::ProjectDocument& doc,
                                            const core::TrainNumberRange& range) {
    const int depth = doc.getNumberRangeDepth(range.id);
    if (depth <= 0) {
        return formatTrainNumberRangeDisplay(range);
    }
    return std::string(static_cast<std::size_t>((depth - 1) * 2), ' ') + "└ " +
           formatTrainNumberRangeDisplay(range);
}

OperationResult<std::vector<std::string>> allocateUnusedTrainNumbers(
    const ProjectDocument& doc,
    const NumberRangeID& rangeId,
    std::size_t count,
    std::optional<int> stepOverride) {
    if (count == 0) {
        return OperationResult<std::vector<std::string>>::ok({});
    }
    auto it = doc.trainNumberRanges.find(rangeId);
    if (it == doc.trainNumberRanges.end()) {
        return OperationResult<std::vector<std::string>>::fail(
            "NUMBER_RANGE_NOT_FOUND", "指定的号段不存在: " + rangeId);
    }
    const TrainNumberRange& range = it->second;
    const int step = std::max(1, stepOverride.value_or(range.step));

    std::unordered_set<std::string> usedNumbers;
    usedNumbers.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.trainNumber.empty()) {
            usedNumbers.insert(tr.trainNumber);
        }
    }

    std::vector<std::string> allocated;
    allocated.reserve(count);
    for (int num = range.startNumber; num <= range.endNumber && allocated.size() < count;
         num += step) {
        const std::string cand = formatTrainNumberInRange(range, num);
        if (usedNumbers.count(cand) == 0) {
            allocated.push_back(cand);
            usedNumbers.insert(cand);
        }
    }

    if (allocated.size() < count) {
        return OperationResult<std::vector<std::string>>::fail(
            "NUMBER_RANGE_EXHAUSTED",
            "号段 \"" + formatTrainNumberRangeDisplay(range) + "\" 可用未占用车次号不足（需要 " +
                std::to_string(count) + " 个，仅找到 " + std::to_string(allocated.size()) +
                " 个）。");
    }
    return OperationResult<std::vector<std::string>>::ok(std::move(allocated));
}

OperationResult<std::unique_ptr<MacroCommand>> buildBatchGenerateByTimeRangeCommand(
    const ProjectDocument& doc,
    const TrainID& baseTrainId,
    ServiceTime startTime,
    ServiceTime endTime,
    int64_t intervalSeconds,
    BatchNumberingMode numberingMode,
    const std::vector<TrainID>& generatedTrainIds,
    const NumberRangeID& numberRangeId,
    const std::string& customPrefix,
    int customStartSeq,
    int seqStep,
    bool markBaseAsTemplateOnly,
    bool syncChildrenWithBase,
    bool linkToBase) {
    auto baseIt = doc.trains.find(baseTrainId);
    if (baseIt == doc.trains.end()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "BASE_TRAIN_NOT_FOUND", "未找到基底列车: " + baseTrainId);
    }
    if (!startTime.isValid() || !endTime.isValid() || endTime < startTime) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "INVALID_TIME_RANGE", "起止时间无效（结束时间不能早于起始时间）。");
    }
    if (intervalSeconds <= 0) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "INVALID_INTERVAL", "发车间隔必须大于 0。");
    }

    const Train& baseTrain = baseIt->second;
    const auto baseAnchorOpt = findTrainAnchorDepartureSeconds(baseTrain);
    const int64_t baseAnchorSec = baseAnchorOpt.value_or(startTime.seconds);

    std::vector<int64_t> slots;
    for (int64_t t = startTime.seconds; t <= endTime.seconds; t += intervalSeconds) {
        slots.push_back(t);
    }
    if (slots.empty()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "EMPTY_SLOTS", "在指定起止时间与间隔下没有可生成的班次。");
    }
    if (generatedTrainIds.size() < slots.size()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "INSUFFICIENT_GENERATED_IDS", "提供的列车 ID 数量不足以覆盖全部生成班次。");
    }

    std::unordered_set<std::string> usedNumbers;
    usedNumbers.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.trainNumber.empty()) {
            usedNumbers.insert(tr.trainNumber);
        }
    }

    std::vector<std::string> numbers;
    numbers.reserve(slots.size());
    const int safeStep = std::max(1, seqStep);

    if (numberingMode == BatchNumberingMode::FromNumberRange) {
        auto allocRes = allocateUnusedTrainNumbers(doc, numberRangeId, slots.size());
        if (!allocRes.success) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                allocRes.errorCode, allocRes.errorMessage);
        }
        numbers = std::move(allocRes.value);
    } else if (numberingMode == BatchNumberingMode::SequentialFromBase) {
        std::string seqPrefix;
        int seqStart = 0;
        int seqWidth = 1;
        if (splitTrailingDigitsStd(baseTrain.trainNumber, seqPrefix, seqStart, seqWidth)) {
            int curNum = seqStart + safeStep;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                std::string cand;
                for (int guard = 0; guard < 100000; ++guard) {
                    std::string numStr = std::to_string(curNum);
                    if (static_cast<int>(numStr.size()) < seqWidth) {
                        numStr = std::string(static_cast<std::size_t>(seqWidth - numStr.size()),
                                             '0') +
                                 numStr;
                    }
                    cand = seqPrefix + numStr;
                    curNum += safeStep;
                    if (usedNumbers.count(cand) == 0) {
                        break;
                    }
                }
                usedNumbers.insert(cand);
                numbers.push_back(std::move(cand));
            }
        } else {
            // 基底车次号不以数字结尾时，保持有序后缀避免撞号
            for (std::size_t i = 0; i < slots.size(); ++i) {
                std::string cand = baseTrain.trainNumber + "-" + std::to_string(i + 1);
                usedNumbers.insert(cand);
                numbers.push_back(std::move(cand));
            }
        }
    } else {
        int curNum = customStartSeq;
        for (std::size_t i = 0; i < slots.size(); ++i) {
            std::string cand = customPrefix + std::to_string(curNum);
            curNum += safeStep;
            numbers.push_back(std::move(cand));
        }
    }

    auto macro = std::make_unique<MacroCommand>(
        "按时段批量生成 " + std::to_string(slots.size()) + " 趟车次");

    if (linkToBase && markBaseAsTemplateOnly && !baseTrain.isTemplateOnly) {
        macro->addCommand(std::make_unique<SetTrainTemplateOptionsCommand>(
            baseTrainId, true, baseTrain.baseTrainId, baseTrain.syncWithBase,
            baseTrain.baseTimeOffsetSeconds));
    }

    for (std::size_t i = 0; i < slots.size(); ++i) {
        const int64_t offsetSec = slots[i] - baseAnchorSec;
        auto dupRes = buildDuplicatedTrain(baseTrain, generatedTrainIds[i], numbers[i], offsetSec);
        if (!dupRes.success) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                dupRes.errorCode, dupRes.errorMessage);
        }
        Train child = std::move(dupRes.value);
        child.isTemplateOnly = false;
        child.baseTrainId = linkToBase ? std::optional<TrainID>(baseTrainId) : std::nullopt;
        child.syncWithBase = linkToBase && syncChildrenWithBase;
        child.baseTimeOffsetSeconds = linkToBase ? offsetSec : 0;
        macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(child)));
    }

    return OperationResult<std::unique_ptr<MacroCommand>>::ok(std::move(macro));
}

OperationResult<Train> buildDuplicatedTrain(const Train& source,
                                            const TrainID& newTrainId,
                                            const std::string& newTrainNumber,
                                            int64_t deltaSeconds) {
    Train copy = source;
    copy.id = newTrainId;
    copy.trainNumber = newTrainNumber;
    copy.schedule.id = "sched_" + newTrainId;

    std::unordered_map<OccurrenceID, OccurrenceID> occRemap;
    for (std::size_t i = 0; i < copy.route.occurrences.size(); ++i) {
        const OccurrenceID oldId = copy.route.occurrences[i].occurrenceId;
        const OccurrenceID freshId = newTrainId + "_occ_" + std::to_string(i + 1);
        occRemap[oldId] = freshId;
        copy.route.occurrences[i].occurrenceId = freshId;
    }

    std::vector<OccurrenceID> newAnchors;
    for (const auto& anc : copy.route.anchorOccurrenceIds) {
        auto it = occRemap.find(anc);
        if (it != occRemap.end()) {
            newAnchors.push_back(it->second);
        }
    }
    copy.route.anchorOccurrenceIds = std::move(newAnchors);

    for (auto& rec : copy.schedule.records) {
        auto it = occRemap.find(rec.occurrenceId);
        if (it != occRemap.end()) {
            rec.occurrenceId = it->second;
        }
    }

    if (deltaSeconds != 0 && !copy.schedule.records.empty()) {
        auto shifted = TimetableService::shiftSchedule(copy.schedule, deltaSeconds, 0,
                                                       copy.schedule.records.size() - 1);
        if (!shifted.success) {
            return OperationResult<Train>::fail(shifted.errorCode, shifted.errorMessage);
        }
        copy.schedule = std::move(shifted.value);
    }

    return OperationResult<Train>::ok(std::move(copy));
}

std::unique_ptr<MacroCommand> buildBatchDuplicateTrainsCommand(
    const Train& source,
    const std::vector<TrainID>& newTrainIds,
    const std::vector<std::string>& newTrainNumbers,
    int64_t intervalSeconds) {
    auto macro = std::make_unique<MacroCommand>("批量生成列车");
    const std::size_t count = std::min(newTrainIds.size(), newTrainNumbers.size());
    for (std::size_t i = 0; i < count; ++i) {
        const int64_t delta = intervalSeconds * static_cast<int64_t>(i + 1);
        auto dup = buildDuplicatedTrain(source, newTrainIds[i], newTrainNumbers[i], delta);
        if (dup.success) {
            macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(dup.value)));
        }
    }
    return macro;
}

OperationResult<std::unique_ptr<EditorCommand>> buildReverseDuplicateTrainCommand(
    const ProjectDocument& doc,
    const Train& source,
    const TrainID& newTrainId,
    const std::string& newTrainNumber,
    bool mirrorClearedSchedule) {
    auto revRoute = RouteService::reverseRoute(doc.railwayNetwork, source.route);
    if (!revRoute.success) {
        return OperationResult<std::unique_ptr<EditorCommand>>::fail(revRoute.errorCode,
                                                                     revRoute.errorMessage);
    }

    Train copy;
    copy.id = newTrainId;
    copy.trainNumber = newTrainNumber;
    copy.trainName = source.trainName;
    copy.trainTypeId = source.trainTypeId;
    copy.formation = source.formation;
    if (source.directionLabel == "上行") {
        copy.directionLabel = "下行";
    } else if (source.directionLabel == "下行") {
        copy.directionLabel = "上行";
    } else if (source.directionLabel == "顺向") {
        copy.directionLabel = "逆向";
    } else if (source.directionLabel == "逆向") {
        copy.directionLabel = "顺向";
    }

    std::unordered_map<OccurrenceID, OccurrenceID> occRemap;
    occRemap.reserve(revRoute.value.occurrences.size());
    for (std::size_t i = 0; i < revRoute.value.occurrences.size(); ++i) {
        const OccurrenceID oldId = revRoute.value.occurrences[i].occurrenceId;
        const OccurrenceID freshId = newTrainId + "_occ_" + std::to_string(i + 1);
        occRemap[oldId] = freshId;
        revRoute.value.occurrences[i].occurrenceId = freshId;
    }
    if (!revRoute.value.anchorOccurrenceIds.empty()) {
        std::vector<OccurrenceID> remappedAnchors;
        remappedAnchors.reserve(revRoute.value.anchorOccurrenceIds.size());
        for (const auto& anc : revRoute.value.anchorOccurrenceIds) {
            if (auto it = occRemap.find(anc); it != occRemap.end()) {
                remappedAnchors.push_back(it->second);
            }
        }
        revRoute.value.anchorOccurrenceIds = std::move(remappedAnchors);
    }
    copy.route = std::move(revRoute.value);
    copy.schedule = TimetableService::initializeSchedule(
        doc, copy.route, copy.trainTypeId,
        mirrorClearedSchedule ? ScheduleInitMode::Blank : ScheduleInitMode::AllStop,
        "sched_" + newTrainId);

    // 若选择镜像，保留原各站的 StopType / platform 语义（时刻留空供填报）
    if (!mirrorClearedSchedule && source.schedule.records.size() == copy.schedule.records.size()) {
        const std::size_t n = source.schedule.records.size();
        for (std::size_t i = 0; i < n; ++i) {
            const auto& srcRec = source.schedule.records[n - 1 - i];
            auto& dstRec = copy.schedule.records[i];
            const Station* st = doc.railwayNetwork.getStation(dstRec.stationId);
            if (st && st->isSignalBox()) {
                dstRec.stopType =
                    (srcRec.stopType == StopType::None) ? StopType::None : StopType::Pass;
                dstRec.platform.clear();
            } else {
                dstRec.stopType = srcRec.stopType;
                dstRec.platform = srcRec.platform;
            }
            TimetableService::normalizeRecord(dstRec, i == 0, i + 1 == n);
        }
    }

    std::unique_ptr<EditorCommand> cmd = std::make_unique<CreateTrainCommand>(std::move(copy));
    return OperationResult<std::unique_ptr<EditorCommand>>::ok(std::move(cmd));
}

}  // namespace topodia::app
