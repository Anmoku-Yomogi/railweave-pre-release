#pragma once

#include "core/Data.h"
#include "import/CrossFileTrainLinker.h"
#include "import/MultiOud2Stitcher.h"
#include "import/Oud2TopologyBuilder.h"
#include "import/Oud2TrainExtractor.h"
#include "import/Oud2Types.h"

#include <QColor>
#include <QDialog>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <unordered_map>
#include <unordered_set>
#include <vector>

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QListWidget;
class QPaintEvent;
class QPushButton;
class QTableWidget;
class QTabWidget;

namespace railweave::gui {

class QtSessionBridge;

/// 跨 Phase 6A（路网拼接）与 Phase 6B（车次合并）共享的会话缓存。
struct Oud2SessionCache {
    std::vector<import::Oud2Document> docs;
    import::Oud2StationMapping stationMapping;

    void clear() {
        docs.clear();
        stationMapping = {};
    }

    bool hasDocs() const { return !docs.empty(); }
    bool hasMapping() const { return !stationMapping.ekiToStationId.empty(); }
};

/// 轻量级多文件路网拼接预览画布（高亮显示合并枢纽、共用走廊与平行双通道）。
class Oud2PreviewCanvas : public QWidget {
    Q_OBJECT

public:
    struct PreviewNode {
        core::StationID id;
        QString name;
        QPointF pos;
        bool isMergedHub = false;
        bool isExisting = false;
        int level = 2;
        QColor color;
    };

    struct PreviewEdge {
        QPointF from;
        QPointF to;
        bool isSharedCorridor = false;
        bool isParallel = false;
        bool isManual = false;
        double offset = 0.0;
        QColor color;
    };

    explicit Oud2PreviewCanvas(QWidget* parent = nullptr);

    void setPreviewData(std::vector<PreviewNode> nodes, std::vector<PreviewEdge> edges);
    void clearPreview();

    int nodeCount() const { return static_cast<int>(nodes_.size()); }
    int edgeCount() const { return static_cast<int>(edges_.size()); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    std::vector<PreviewNode> nodes_;
    std::vector<PreviewEdge> edges_;
};

/// Phase 6A: 多 `.oud2` 文件路网拓扑拼接导入向导（单步可撤销）。
class Oud2NetworkStitchDialog : public QDialog {
    Q_OBJECT

public:
    explicit Oud2NetworkStitchDialog(QtSessionBridge* bridge,
                                     Oud2SessionCache* cache,
                                     QWidget* parent = nullptr);

    /// 编程辅助接口：批量载入 .oud2 文件并自动构建单文件拓扑、发现连接点及刷新预览。
    bool setOud2FilePaths(const QStringList& paths);

    int previewStationCount() const { return previewCanvas_->nodeCount(); }
    int previewSectionCount() const { return previewCanvas_->edgeCount(); }
    int proposalCount() const { return static_cast<int>(proposals_.size()); }
    int issueCount() const { return static_cast<int>(allIssues_.size()); }

    /// 执行拼接导入并提交至工程（原子单步撤销），同时写入 Oud2SessionCache。
    bool acceptImport();

private slots:
    void onAddFiles();
    void onRemoveSelectedFile();
    void onClearFiles();
    void onRebuildTopologies();
    void onRediscoverProposals();
    void onCorridorPolicyChanged();
    void onAddManualPair();
    void onRemoveManualPair();
    void onAddManualSectionLink();
    void onRemoveManualSectionLink();
    void onConfirmImport();

private:
    struct LoadedFileEntry {
        QString filePath;
        import::Oud2Document doc;
        import::SingleFileTopology topology;
        std::vector<import::ImportIssue> parseIssues;
    };

    struct CorridorOverlapRow {
        QString stationA;
        QString stationB;
        QStringList fileKeys;
    };

    void buildUi();
    void rebuildAllTopologiesAndProposals();
    void refreshFileListUi();
    void refreshJunctionTable();
    void refreshCorridorTable();
    void refreshManualSelectors();
    void refreshManualTables();
    void refreshIssueTable();
    void refreshPreview();
    import::StitchConfig buildStitchConfig() const;

    QtSessionBridge* bridge_ = nullptr;
    Oud2SessionCache* cache_ = nullptr;

    std::vector<LoadedFileEntry> files_;
    std::vector<import::StitchJunctionProposal> proposals_;
    std::unordered_map<std::string, import::JunctionAction> junctionDecisions_;
    import::CorridorOverlapPolicy corridorPolicy_ = import::CorridorOverlapPolicy::SharedTrack;
    std::vector<CorridorOverlapRow> corridorRows_;
    std::vector<import::ManualStationPair> manualPairs_;
    std::vector<import::ManualSectionLink> manualLinks_;
    std::vector<import::ImportIssue> allIssues_;

    QListWidget* fileListWidget_ = nullptr;
    QCheckBox* doubleLineCheck_ = nullptr;
    QPushButton* addFileBtn_ = nullptr;
    QPushButton* removeFileBtn_ = nullptr;
    QPushButton* clearFilesBtn_ = nullptr;
    QPushButton* rediscoverBtn_ = nullptr;

    QTabWidget* tabs_ = nullptr;
    QTableWidget* junctionTable_ = nullptr;
    QComboBox* globalCorridorCombo_ = nullptr;
    QTableWidget* corridorTable_ = nullptr;

    QComboBox* pairFileACombo_ = nullptr;
    QComboBox* pairStationACombo_ = nullptr;
    QComboBox* pairFileBCombo_ = nullptr;
    QComboBox* pairStationBCombo_ = nullptr;
    QTableWidget* manualPairTable_ = nullptr;

    QComboBox* linkFileACombo_ = nullptr;
    QComboBox* linkStationACombo_ = nullptr;
    QComboBox* linkFileBCombo_ = nullptr;
    QComboBox* linkStationBCombo_ = nullptr;
    QCheckBox* linkDoubleLineCheck_ = nullptr;
    QTableWidget* manualLinkTable_ = nullptr;

    QTableWidget* issueTable_ = nullptr;
    Oud2PreviewCanvas* previewCanvas_ = nullptr;
    QLabel* previewSummaryLabel_ = nullptr;
    QPushButton* confirmBtn_ = nullptr;

    bool updatingUi_ = false;
};

/// Phase 6B: 多 `.oud2` 车次提取与跨文件同种别直通合并向导（单步可撤销）。
class Oud2TrainMergeWizard : public QDialog {
    Q_OBJECT

public:
    explicit Oud2TrainMergeWizard(QtSessionBridge* bridge,
                                  Oud2SessionCache* cache,
                                  QWidget* parent = nullptr);

    /// 编程辅助接口：载入 .oud2 文件（若无既有映射则自动按站名匹配当前路网）并执行提取与候选发现。
    bool setOud2FilePaths(const QStringList& paths);

    bool hasExtraDiaWarning() const { return hasExtraDiaWarning_; }
    int extractedFragmentCount() const {
        return static_cast<int>(extractResult_.fragments.size());
    }
    int candidateLinkCount() const { return static_cast<int>(candidates_.size()); }

    /// 按当前勾选的候选合并项构建并执行车次导入命令（原子单步撤销）。
    bool acceptImport();

private slots:
    void onAddFiles();
    void onRemoveSelectedFile();
    void onReextractClicked();
    void onSelectAllHighScore();
    void onDeselectAllCandidates();
    void onConfirmImport();

private:
    void buildUi();
    void initFromCache();
    void runExtractionAndDiscovery();
    void buildEffectiveStationMapping();
    void refreshFileListUi();
    void refreshWarningBanner();
    void refreshCandidateTable();
    void refreshIssueTable();
    void refreshSummaryLabel();
    std::unordered_set<std::string> selectedCandidateIds() const;

    QtSessionBridge* bridge_ = nullptr;
    Oud2SessionCache* cache_ = nullptr;

    std::vector<import::Oud2Document> docs_;
    std::vector<import::ImportIssue> parseIssues_;
    import::Oud2StationMapping effectiveMapping_;
    import::Oud2TrainExtractResult extractResult_;
    std::vector<import::TrainLinkCandidate> candidates_;
    bool hasExtraDiaWarning_ = false;

    QListWidget* fileListWidget_ = nullptr;
    QCheckBox* combineNumberCheck_ = nullptr;
    QFrame* extraDiaBanner_ = nullptr;
    QLabel* extraDiaBannerLabel_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QTableWidget* candidateTable_ = nullptr;
    QTableWidget* issueTable_ = nullptr;
    QPushButton* confirmBtn_ = nullptr;

    bool updatingUi_ = false;
};

}  // namespace railweave::gui
