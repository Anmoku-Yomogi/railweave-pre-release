#pragma once

#include "app/Commands.h"
#include "core/Json.h"
#include "logic/ConflictChecker.h"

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
    bool hasBlockingErrors = false;
    std::vector<std::string> validationIssues;
    int resolvedConflictCount = 0;
    int introducedConflictCount = 0;
    std::vector<std::string> conflictSummaryLines;
    uint64_t baseDocumentRevision = 0;
};

struct AiBridgeAccessPolicy {
    bool allowWriteProposals = false;  ///< false=严格只读；true=允许 AI 提交待审修改提案
    logic::ConflictAnalysisLevel conflictLevel = logic::ConflictAnalysisLevel::Light;
    int64_t safetyHeadwaySeconds = 180;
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
                               const AiBridgeAccessPolicy& policy);
    std::unique_ptr<MacroCommand> buildMergeProposalCommand(const std::string& proposalId,
        const core::ProjectDocument& doc, const core::LayoutID& activeLayoutId,
        std::string* errorOut = nullptr) const;
    bool removePendingProposal(const std::string& proposalId);
    void clearPendingProposals() { pendingProposals_.clear(); }
    const std::vector<AiChangeProposal>& pendingProposals() const { return pendingProposals_; }

private:
    std::vector<AiChangeProposal> pendingProposals_;
    uint64_t nextProposalSeq_ = 1;
    AiExternalToolProvider provider_;
};

}  // namespace railweave::app
