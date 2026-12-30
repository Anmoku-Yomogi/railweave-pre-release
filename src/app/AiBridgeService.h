#pragma once

#include "app/Commands.h"
#include "core/Json.h"
#include "logic/ConflictChecker.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>

namespace topodia::app {

enum class AiProposalCategory {
    NetworkStations, StationYards, SectionsAndNets, Lines,
    TrainsAndTimetables, TypesAndRanges, ConflictFixes
};

enum class AiReviewDotState { None, UnreadRed, ReviewedGreen };

struct AiDraftBadgeSummary {
    int totalCount = 0;
    int unreadCount = 0;
    AiReviewDotState overall = AiReviewDotState::None;
    AiReviewDotState networkWorkbench = AiReviewDotState::None;
    AiReviewDotState schedulingWorkbench = AiReviewDotState::None;
    AiReviewDotState stationsEntry = AiReviewDotState::None;
    AiReviewDotState sectionsEntry = AiReviewDotState::None;
    AiReviewDotState linesEntry = AiReviewDotState::None;
    AiReviewDotState trainsEntry = AiReviewDotState::None;
    AiReviewDotState timetableEntry = AiReviewDotState::None;
    AiReviewDotState typesEntry = AiReviewDotState::None;
    AiReviewDotState conflictsEntry = AiReviewDotState::None;
};

struct AiDraftStationOverlay {
    core::StationID stationId;
    std::string name;
    std::string shortName;
    core::StationKind kind = core::StationKind::Station;
    int level = 0;
    core::Point2D pos{};
    std::string proposalId;
    bool isNew = true;          ///< true=新建草稿站；false=既有站被草稿修改站场模板
    bool reviewed = false;
    bool isHighRisk = false;
    bool isFocused = false;
};

struct AiDraftSectionOverlay {
    core::SectionID sectionId;
    std::string name;
    core::StationID startStationId;
    core::StationID endStationId;
    core::Point2D startPos{};
    core::Point2D endPos{};
    core::SectionDirection direction = core::SectionDirection::Bidirectional;
    double parallelOffset = 0.0;
    std::string proposalId;
    bool reviewed = false;
    bool isFocused = false;
};

struct AiDraftLineOverlay {
    core::LineID lineId;
    std::string name;
    std::vector<core::Point2D> polylinePoints;
    std::string proposalId;
    bool reviewed = false;
    bool isFocused = false;
};

struct AiDraftTrainDiffEntry {
    core::TrainID trainId;
    std::string trainNumber;
    bool isNew = false;
    bool isModified = false;
    bool isDeleted = false;
    bool reviewed = false;
    bool isHighRisk = false;
    bool isFocused = false;
    std::string proposalId;
};

struct AiDraftVisualOverlay {
    bool hasAny = false;
    std::vector<AiDraftStationOverlay> stations;
    std::vector<AiDraftSectionOverlay> sections;
    std::vector<AiDraftLineOverlay> lines;
    std::vector<AiDraftTrainDiffEntry> trains;
    std::shared_ptr<const core::ProjectDocument> effectiveDoc;  ///< 供排图工作台按当前轴投影草稿车次运行线
};

struct AiProposalJumpTarget {
    AiProposalCategory category = AiProposalCategory::TrainsAndTimetables;
    bool preferSchedulingWorkbench = false;
    core::StationID stationId;
    core::SectionID sectionId;
    core::LineID lineId;
    core::TrainID trainId;
    core::TrainTypeID trainTypeId;
    std::optional<core::Point2D> focusPoint;
    std::optional<core::ServiceTime> focusTime;
    std::string description;
};

enum class AiProposalKind {
    CreateTrain = 0,
    UpdateTrain = 1,
    CustomMacro = 2,  ///< 预留给阶段 6.4b Support 批量/路网/消解等复杂提案
};

struct AiProposalDiffRow {
    std::string label;
    std::string beforeText;
    std::string afterText;
};

struct AiConflictScope {
    std::unordered_set<core::TrainID> trains;
    std::unordered_set<core::StationID> yards;
};

// The concrete callable, not a tool name or a claimed conflict scope, proves
// that a macro can only add one train type. Its dependency check still runs.
struct AiCreateTypeBuilder {
    core::TrainType type;
    std::function<bool(const core::ProjectDocument&)> matches;
    std::unique_ptr<MacroCommand> operator()(const core::ProjectDocument&, const core::LayoutID&) const;
};

struct AiChangeProposal {
    std::string id;                ///< 如 "ai_prop_1"
    std::string title;             ///< 简明中文标题
    std::string summary;           ///< AI 附带的变更说明或系统摘要
    std::string sourceTool;        ///< 触发工具名
    AiProposalKind kind = AiProposalKind::CreateTrain;
    AiProposalCategory category = AiProposalCategory::TrainsAndTimetables;
    bool reviewed = false;

    // 单车次提案完整状态（支持用户在总览弹窗里就地手动微调后合并）
    std::optional<core::Train> candidateTrain;
    std::optional<core::Train> originalTrain;

    // 预留给 6.4b Support 复杂提案的通用摘要与延迟命令构造器
    std::vector<AiProposalDiffRow> diffRows;
    std::function<std::unique_ptr<MacroCommand>(const core::ProjectDocument&, const core::LayoutID&)> customCommandBuilder;

    // 沙箱预演校验与冲突变化摘要
    bool isHighRisk = false;
    std::string highRiskReason;
    bool hasBlockingErrors = false;
    std::vector<std::string> validationIssues;
    int resolvedConflictCount = 0;
    int introducedConflictCount = 0;
    std::vector<std::string> conflictSummaryLines;
    uint64_t baseDocumentRevision = 0;
    mutable std::string lastMergeError;  ///< 构造合并命令只更新诊断，不改提案内容
    bool dependsOnEarlierPending = false;
    json::JsonObject createdEntities;
    std::optional<logic::ConflictCheckOptions> conflictOptions;
    std::optional<AiConflictScope> conflictScope;
};

struct AiDiagnosticRecord {
    uint64_t seq = 0;
    std::string time;
    std::string category;
    std::string title;
    std::string message;
};

struct AiBridgeAccessPolicy {
    bool allowWriteProposals = false;  ///< false=严格只读；true=允许 AI 提交待审修改提案
    logic::ConflictAnalysisLevel conflictLevel = logic::ConflictAnalysisLevel::Light;
    int64_t safetyHeadwaySeconds = 180;
    bool allowDangerousOperations = false;
};

/// Read callbacks are created per query cache generation. They may retain IDs,
/// never references to the caller's document or to the per-request lookup.
using AiConflictLookup = std::function<std::shared_ptr<const std::vector<logic::GlobalConflict>>(
    const logic::ConflictCheckOptions&, const json::JsonObject&)>;
struct AiReadTools {
    std::function<void(const core::ProjectDocument&, const core::Train&, json::JsonObject&)> decorateTrainJson;
    std::function<std::optional<json::JsonValue>(
        const std::string&, const json::JsonObject&, const core::ProjectDocument&,
        const AiBridgeAccessPolicy&, const AiConflictLookup&)> call;
};

struct AiQueryCache;

/// 预留给 6.4b Support 扩展注册额外只读/写入工具的纯 C++ 回调结构
struct AiExternalToolProvider {
    std::function<std::vector<json::JsonValue>(const AiBridgeAccessPolicy&)> listExtraTools;
    std::function<std::optional<json::JsonValue>(
        const std::string& toolName,
        const json::JsonObject& args,
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const AiBridgeAccessPolicy& policy,
        std::function<std::string(AiChangeProposal)> stageProposal)> callExtraTool;
    std::function<void(const core::ProjectDocument&, const core::Train&, json::JsonObject&)> decorateTrainJson;
    std::function<AiReadTools()> createReader;
};

class AiBridgeService {
public:
    static std::string exportCompactAiContextText(const core::ProjectDocument& doc,
        logic::ConflictAnalysisLevel level = logic::ConflictAnalysisLevel::Light,
        int64_t safetyHeadwaySeconds = 180);
    json::JsonValue handleJsonRpcRequest(const json::JsonValue& request,
        const core::ProjectDocument& doc, const core::LayoutID& activeLayoutId,
        const AiBridgeAccessPolicy& policy, uint64_t documentRevision = 0);

    void setExternalToolProvider(AiExternalToolProvider provider) {
        queryCache_.reset();
        provider_ = std::move(provider);
    }
    void invalidateQueryCache() { queryCache_.reset(); }
    static void appendTrainValidation(const core::ProjectDocument&, const core::Train&, json::JsonObject&);
    static void compareConflicts(AiChangeProposal& proposal, const core::ProjectDocument& before,
                                 const core::ProjectDocument& after, const logic::ConflictCheckOptions& options);
    void revalidateProposal(AiChangeProposal& proposal, const core::ProjectDocument& doc,
                            const AiBridgeAccessPolicy& policy) const;
    bool updatePendingProposal(const AiChangeProposal& updated, const core::ProjectDocument& doc,
                               const AiBridgeAccessPolicy& policy, const core::LayoutID& activeLayoutId = {},
                               uint64_t documentRevision = UINT64_MAX);
    core::ProjectDocument buildEffectiveDocument(const core::ProjectDocument& baseDoc,
        const core::LayoutID& activeLayoutId, std::size_t stopBeforeIndex = static_cast<std::size_t>(-1),
        std::vector<std::string>* replayErrorsOut = nullptr, uint64_t documentRevision = UINT64_MAX) const;
    std::shared_ptr<const core::ProjectDocument> effectiveDocumentSnapshot(const core::ProjectDocument& base,
        const core::LayoutID& layout, uint64_t documentRevision) const;
    void revalidateAllProposals(const core::ProjectDocument& baseDoc, const core::LayoutID& activeLayoutId,
                                const AiBridgeAccessPolicy& policy, uint64_t documentRevision = UINT64_MAX);
    std::unique_ptr<MacroCommand> buildMergeAllProposalsCommand(const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId, std::string* errorOut = nullptr);
    std::unique_ptr<MacroCommand> buildMergeProposalCommand(const std::string& proposalId,
        const core::ProjectDocument& doc, const core::LayoutID& activeLayoutId,
        std::string* errorOut = nullptr) const;
    void recordMergeFailure(const std::string& proposalId, const std::string& message) const;
    void recordDiagnostic(std::string time, std::string category, std::string title, std::string message) const;
    void clearDiagnostics() { diagnostics_.clear(); }
    const std::deque<AiDiagnosticRecord>& diagnostics() const { return diagnostics_; }
    bool removePendingProposal(const std::string& proposalId);
    bool markProposalReviewed(const std::string& proposalId, bool reviewed = true);
    int markAllProposalsReviewed(bool reviewed = true);
    AiDraftBadgeSummary computeDraftBadges() const;
    bool hasOnlyMetadataProposals() const;
    AiDraftVisualOverlay buildDraftVisualOverlay(const core::ProjectDocument& baseDoc,
        const core::LayoutID& activeLayoutId, const std::string& focusedProposalId = {},
        uint64_t documentRevision = UINT64_MAX) const;
    std::optional<AiProposalJumpTarget> resolveProposalJumpTarget(const std::string& proposalId,
        const core::ProjectDocument& baseDoc, const core::LayoutID& activeLayoutId,
        uint64_t documentRevision = UINT64_MAX) const;
    void clearPendingProposals() { pendingProposals_.clear(); pendingChanged(); }
    const std::vector<AiChangeProposal>& pendingProposals() const { return pendingProposals_; }
    uint64_t pendingVersion() const { return pendingVersion_; }

private:
    std::vector<AiChangeProposal> pendingProposals_;
    void pendingChanged(bool reviewOnly = false, size_t retainedPrefix = 0);
    void cacheEffective(const core::ProjectDocument& base, std::shared_ptr<core::ProjectDocument> doc,
                        const core::LayoutID& layout,
                        uint64_t revision) const;
    using Issues = std::vector<core::ValidationResult>;
    std::shared_ptr<const Issues> cleanBaseline(const core::ProjectDocument&, uint64_t revision);
    const core::ProjectDocument* baselineBase_ = nullptr;
    uint64_t baselineRevision_ = UINT64_MAX;
    std::shared_ptr<const Issues> baselineIssues_;
    bool validationCurrent(const core::ProjectDocument&, const core::LayoutID&, const AiBridgeAccessPolicy&, uint64_t) const;
    void rememberValidation(const core::ProjectDocument&, const core::LayoutID&, const AiBridgeAccessPolicy&, uint64_t);
    mutable std::shared_ptr<AiQueryCache> queryCache_;
    mutable const core::ProjectDocument* cachedEffectiveBase_ = nullptr;
    const core::ProjectDocument* lastValidatedBase_ = nullptr;
    uint64_t pendingVersion_ = 0;
    mutable std::shared_ptr<core::ProjectDocument> cachedEffectiveDoc_;
    mutable size_t cachedEffectiveCount_ = 0;
    mutable std::shared_ptr<core::ProjectDocument> previousEffectiveDoc_;
    mutable uint64_t cachedEffectiveDocRev_ = UINT64_MAX;
    mutable uint64_t cachedEffectivePendingVer_ = UINT64_MAX;
    mutable core::LayoutID cachedEffectiveLayout_;
    mutable AiDraftVisualOverlay cachedGeometry_;
    uint64_t lastValidatedDocRev_ = UINT64_MAX;
    uint64_t lastValidatedPendingVer_ = UINT64_MAX;
    size_t validatedCount_ = 0;
    core::LayoutID lastValidatedLayout_;
    logic::ConflictAnalysisLevel lastValidatedPolicyLevel_ = logic::ConflictAnalysisLevel::Light;
    int64_t lastValidatedHeadway_ = 0;
    uint64_t nextProposalSeq_ = 1;
    mutable std::deque<AiDiagnosticRecord> diagnostics_;
    mutable uint64_t nextDiagnosticSeq_ = 1;
    AiExternalToolProvider provider_;
};

}  // namespace topodia::app
