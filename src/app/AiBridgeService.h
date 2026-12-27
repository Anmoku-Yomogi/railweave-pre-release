#pragma once

#include "app/Commands.h"
#include "core/Json.h"
#include "logic/ConflictChecker.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>

namespace railweave::app {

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

struct AiChangeProposal {
    std::string id;                ///< 如 "ai_prop_1"
    std::string title;             ///< 简明中文标题
    std::string summary;           ///< AI 附带的变更说明或系统摘要
    std::string sourceTool;        ///< 触发工具名
    AiProposalKind kind = AiProposalKind::CreateTrain;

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
};

class AiBridgeService {
public:
    static std::string exportCompactAiContextText(const core::ProjectDocument& doc,
        logic::ConflictAnalysisLevel level = logic::ConflictAnalysisLevel::Light,
        int64_t safetyHeadwaySeconds = 180);
    json::JsonValue handleJsonRpcRequest(const json::JsonValue& request,
        const core::ProjectDocument& doc, const core::LayoutID& activeLayoutId,
        const AiBridgeAccessPolicy& policy, uint64_t documentRevision = 0);

    void setExternalToolProvider(AiExternalToolProvider provider) { provider_ = std::move(provider); }
    void revalidateProposal(AiChangeProposal& proposal, const core::ProjectDocument& doc,
                            const AiBridgeAccessPolicy& policy) const;
    bool updatePendingProposal(const AiChangeProposal& updated, const core::ProjectDocument& doc,
                               const AiBridgeAccessPolicy& policy, const core::LayoutID& activeLayoutId = {});
    core::ProjectDocument buildEffectiveDocument(const core::ProjectDocument& baseDoc,
        const core::LayoutID& activeLayoutId, std::size_t stopBeforeIndex = static_cast<std::size_t>(-1),
        std::vector<std::string>* replayErrorsOut = nullptr) const;
    void revalidateAllProposals(const core::ProjectDocument& baseDoc, const core::LayoutID& activeLayoutId,
                                const AiBridgeAccessPolicy& policy);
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
    void clearPendingProposals() { pendingProposals_.clear(); }
    const std::vector<AiChangeProposal>& pendingProposals() const { return pendingProposals_; }

private:
    std::vector<AiChangeProposal> pendingProposals_;
    uint64_t nextProposalSeq_ = 1;
    mutable std::deque<AiDiagnosticRecord> diagnostics_;
    mutable uint64_t nextDiagnosticSeq_ = 1;
    AiExternalToolProvider provider_;
};

}  // namespace railweave::app
