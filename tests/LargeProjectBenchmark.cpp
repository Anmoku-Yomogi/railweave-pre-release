// Run each mode in a fresh process from the repository root.
// large_project_benchmark <save.nimbyrails5> <split|gui|diagnose> [proposal count, default 3]
// TOPODIA_BENCHMARK_AI_EDIT=1 adds middle withdrawal, a live edit, redo and a second undo.
// TOPODIA_BENCHMARK_HISTORY_MEMORY=1 (gui mode only, mutually exclusive with TOPODIA_BENCHMARK_HISTORY=1)
// measures process memory across import, undo and redo without serialization or AI/conflict phases.
#include "app/Commands.h"
#include "app/AiProposalProbe.h"
#include "app/ImportCommitProbe.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "gui/AiMcpServer.h"
#include "gui/MainWindow.h"
#include "gui/BatchGenerateTrainsDialog.h"
#include "gui/GlobalConflictPanel.h"
#include "gui/RoutePanel.h"
#include "gui/TrainPickerWidget.h"
#include "gui/TrainsPage.h"
#include "gui/NimbySaveImportDialog.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/SupportExtension.h"
#include "import/NimbySaveStationImporter.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QFrame>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <unordered_set>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QTableWidget>
#include <QTabWidget>
#include <QFile>
#include <QFileInfo>
#include <QMessageBox>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <map>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif
#include "HistoryMemoryBenchmark.h"

namespace {
using namespace topodia;
using namespace topodia::gui;
using namespace topodia::json;
using Importer = import::NimbySaveStationImporter;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void memory() {
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS counters{};
    check(GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)), "process memory");
    std::cout << " peak_working_set_bytes=" << counters.PeakWorkingSetSize;
#else
    std::cout << " peak_working_set_bytes=unavailable";
#endif
}

void reportCommitPhase(const char* label, double ms) {
    std::cout << "commit_phase=" << label << " ms=" << ms;
    memory();
    std::cout << std::endl;
}

// Only timer deliveries reset the gap. Adjacent synchronous calls without a
// return to Qt therefore count as one uninterrupted stall, including teardown.
class Probe {
    QTimer timer_;
    QElapsedTimer clock_;
    qint64 last_ = 0, longest_ = 0;
    qint64 phaseLast_ = 0, phaseLongest_ = 0;
    void sample(bool delivered) {
        const auto now = clock_.nsecsElapsed();
        longest_ = std::max(longest_, now - last_);
        phaseLongest_ = std::max(phaseLongest_, now - phaseLast_);
        if (delivered) last_ = phaseLast_ = now;
    }

public:
    Probe() {
        clock_.start();
        timer_.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer_, &QTimer::timeout, [&] {
            sample(true);
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                std::cerr << "unexpected modal: " << box->text().toStdString() << std::endl;
                std::exit(2);
            }
        });
        timer_.start(10);
    }

    void report() {
        sample(false);
        memory();
        std::cout << " max_heartbeat_gap_ms=" << longest_ / 1e6 << std::endl;
    }

    template<class F>
    void run(const std::string& label, F operation) {
        std::cout << "begin=" << label << std::endl;
        const auto start = clock_.nsecsElapsed();
        phaseLast_ = start;
        phaseLongest_ = 0;
        operation();
        sample(false);
        const auto elapsed = clock_.nsecsElapsed() - start;
        std::cout << "end=" << label << " ms=" << elapsed / 1e6
                  << " phase_max_heartbeat_gap_ms=" << phaseLongest_ / 1e6;
        report();
    }
};

void refresh(QWidget& widget) {
    QApplication::processEvents();
    widget.repaint();
    QApplication::processEvents();
}

void split(Probe& probe, const QString& path) {
    QtSessionBridge bridge;
    const auto& doc = bridge.document();
    const auto layout = bridge.activeLayoutId();
    import::NimbySaveParseResult data;
    {
        QByteArray bytes;
        probe.run("read", [&] {
            QFile file(path);
            check(file.open(QIODevice::ReadOnly), "open failed");
            bytes = file.readAll();
            check(bytes.size() == file.size() && bytes.size() >= 16, "short read");
        });
        std::vector<uint8_t> payload;
        std::string release;
        probe.run("locate_and_decompress", [&] {
            // Match NimbySaveRawParser::parseSaveBytes, but time its two public primitives separately.
            constexpr uint8_t magic[] = {0x28, 0xb5, 0x2f, 0xfd};
            const auto* start = reinterpret_cast<const uint8_t*>(bytes.constData());
            const auto* end = start + bytes.size();
            const auto* frame = std::search(start, end, std::begin(magic), std::end(magic));
            check(frame != end, "missing Zstd frame");
            if (frame - start >= 12 && bytes.startsWith("NMBY")) {
                auto version = [&](int i) { return std::to_string(start[i] | (start[i+1] << 8)); };
                release = version(6) + "." + version(8) + "." + version(10);
            }
            auto result = Importer::decompressZstdFrame(frame, end - frame);
            check(result.success, result.errorMessage);
            payload = std::move(result.value);
        });
        std::cout << "payload_bytes=" << payload.size() << " release=" << release << std::endl;
        probe.run("parse", [&] {
            auto result = Importer::parseDecompressedPayload(payload.data(), payload.size(), release);
            check(result.success, result.errorMessage);
            data = std::move(result.value);
        });
    }
    std::cout << "raw_stations=" << data.stations.size() << " track_nodes=" << data.trackNodes.size()
              << " raw_lines=" << data.timetables.lineTimetables.size() << std::endl;
    check(!data.stations.empty() && !data.trackNodes.empty() && !data.timetables.lineTimetables.empty(),
          "empty parsed data");
    import::NimbyStationImportOptions options;
    options.includePlannedTracks = true;
    options.defaultStationLevel = 2;
    import::NimbyImportPlan plan;
    probe.run("network_plan", [&] { plan = Importer::buildImportPlan(doc, layout, data, options); });
    core::RailwayNetwork net;
    probe.run("network_yard_preview", [&] {
        net = Importer::buildEffectiveNetworkPreview(doc, layout, plan, options);
    });
    check(!net.stations().empty() && !net.sections().empty(), "empty preview");
    import::NimbyTimetableImportOptions tt;
    tt.createTemplateTrains = isSupportEditionEnabled();
    import::NimbyTimetableImportPlan runs;
    probe.run("timetable_plan", [&] {
        runs = import::NimbySaveTimetableImporter::buildTimetablePlan(
            doc, net, data.timetables, tt, {}, {}, &plan.corridorIndex);
    });
    std::cout << "preview_stations=" << net.stations().size() << " preview_sections=" << net.sections().size()
              << " selected_lines=" << runs.selectedLineCount << " templates=" << runs.plannedTemplateTrainCount
              << " dispatched=" << runs.plannedDispatchedTrainCount << std::endl;
    check(runs.selectedLineCount > 0, "empty timetable plan");
}

// TOPODIA_BENCHMARK_QUERIES=1 exercises the original API. Set it to 2 to
// additionally require the lightweight summary introduced in P2-1.
template<class Rpc>
void measureQueries(Rpc rpc, const core::ProjectDocument& doc, app::AiBridgeAccessPolicy& policy, int mode) {
    const auto saved = policy;
    policy.conflictLevel = logic::ConflictAnalysisLevel::Heavy;
    const auto opts = logic::ConflictChecker::optionsForLevel(policy.conflictLevel, policy.safetyHeadwaySeconds);
    const auto reference = logic::ConflictChecker::checkAll(doc, opts);
    std::cout << "queries_level=heavy headway=" << policy.safetyHeadwaySeconds
              << " conflicts=" << reference.size() << std::endl;
    auto repeated = [&](const std::string& label, const std::string& tool, JsonObject args) {
        auto data = rpc(label, tool, args);
        const auto bytes = data.dump(0);
        check(bytes == rpc(label + "_repeat", tool, args).dump(0), "unstable query " + label);
        const auto hash = QCryptographicHash::hash(QByteArray::fromStdString(bytes), QCryptographicHash::Sha256);
        std::cout << "query=" << label << " sha256=" << hash.toHex().toStdString();
        for (const auto* key : {"total", "totalMatchedIssues", "blockingErrorCount", "warningCount"})
            if (auto* value = data.find(key)) std::cout << " " << key << "=" << value->asInt();
        std::cout << std::endl;
        return data;
    };
    JsonValue light;
    if (mode == 2) {
        light = repeated("summary_light", "get_project_summary", {{"includeConflicts",false}});
        check(!light.find("conflicts") && !light.find("healthOverview"), "unexpected detailed summary");
    }
    auto first = repeated("trains_first", "list_trains", {{"limit",50}});
    auto next = repeated("trains_next", "list_trains", {{"limit",50},{"offset",50}});
    check(first.asObject().at("total").asInt() == next.asObject().at("total").asInt(), "train total changed");
    if (isSupportEditionEnabled()) repeated("templates", "list_template_trains", {{"limit",50}});
    std::string station, section, train;
    for (const auto& c : reference) {
        if (station.empty()) station = c.stationId;
        if (section.empty()) section = c.sectionId;
        if (train.empty()) train = c.trainA;
    }
    auto conflicts = [&](const std::string& key, const std::string& id, int offset) {
        JsonObject args{{"limit",50},{"offset",offset}};
        if (!key.empty()) args[key] = id;
        const auto data = repeated("conflicts_" + (key.empty() ? std::to_string(offset) : key), "list_conflicts", args);
        const auto& rows = data.asObject().at("conflicts").asArray();
        int total = 0, returned = 0;
        for (const auto& c : reference) {
            if ((key == "stationId" && c.stationId != id) || (key == "sectionId" && c.sectionId != id)
                || (key == "trainId" && c.trainA != id && c.trainB != id)) continue;
            if (total++ < offset || returned == 50) continue;
            const auto& row = rows.at(returned++).asObject();
            check(row.at("conflictKey").asString() == c.conflictKey && row.at("description").asString() == c.description
                  && row.at("start").asInt() == c.startSeconds && row.at("end").asInt() == c.endSeconds,
                  "conflict page differs from full scan");
        }
        check(total == data.asObject().at("total").asInt() && size_t(returned) == rows.size(), "conflict counts");
    };
    if (!station.empty()) conflicts("stationId", station, 0);
    if (!section.empty()) conflicts("sectionId", section, 0);
    if (!train.empty()) conflicts("trainId", train, 0);
    conflicts("", "", 0);
    conflicts("", "", 50);
    repeated("trains_in_conflict", "list_trains", {{"hasConflict",true}});
    if (isSupportEditionEnabled()) repeated("advanced", "analyze_conflicts_advanced", {{"level","heavy"}});
    repeated("diagnostics_blocking", "get_diagnostics_and_recent_errors", {{"includeWarnings",false}});
    const auto diagnostics = repeated("diagnostics_all", "get_diagnostics_and_recent_errors", {});
    const auto summary = repeated("summary", "get_project_summary", {});
    check(summary.asObject().at("conflicts").asInt() == int64_t(reference.size()), "summary conflicts");
    if (mode == 2)
        for (const auto& [key,value] : summary.asObject())
            if (key != "conflicts") check(light.asObject().at(key).dump(0) == value.dump(0), "light summary " + key);
    const auto detailed = repeated("summary_health", "get_project_summary", {{"includeHealthOverview",true}});
    if (mode == 2) {
        const auto& health = detailed.asObject().at("healthOverview").asObject();
        for (const auto* key : {"blockingErrorCount","blockingCountsByErrorCode","warningCount"})
            check(health.at(key).dump(0) == diagnostics.asObject().at(key).dump(0), "diagnostic totals differ");
        const auto& blocking = health.at("blockingCountsByErrorCode").asObject();
        const auto& warnings = health.at("warningCountsByCode").asObject();
        for (const auto& [code,value] : diagnostics.asObject().at("countsByErrorCode").asObject()) {
            const auto count = [&](const JsonObject& values) { return values.count(code) ? values.at(code).asInt() : 0; };
            check(count(blocking)+count(warnings) == value.asInt(), "health count " + code);
        }
        std::cout << "health_blocking=" << health.at("blockingCountsByErrorCode").dump(0)
                  << " health_warnings=" << health.at("warningCountsByCode").dump(0) << std::endl;
        const std::string direction = "ROUTE_INVALID_SECTION_TRAVERSAL";
        if (blocking.count(direction)) {
            const auto errors = rpc("diagnostics_direction", "get_diagnostics_and_recent_errors",
                                    {{"errorCode",direction},{"limit",200}});
            bool verified = false;
            for (const auto& issue : errors.asObject().at("validationIssues").asArray()) {
                const auto& id = issue.asObject().at("relatedEntityIds").asArray().at(0).asString();
                if (doc.trains.at(id).isTemplateOnly) continue;
                const auto train = rpc("timetable_direction", "get_train_timetable", {{"trainId",id}});
                for (const auto& detail : train.asObject().at("validationDetails").asArray())
                    if (detail.asObject().at("errorCode").asString() == direction &&
                        detail.asObject().at("isBlocking").asBool()) verified = true;
                break;
            }
            check(verified, "single train failed to identify route direction issue");
        }
    }
    policy = saved;
}

template<class VerifyConflicts>
void ai(Probe& probe, MainWindow& window, int count, bool diagnose, VerifyConflicts verifyConflicts) {
    auto& server = *window.aiMcpServer();
    auto& service = server.service();
    auto& bridge = *window.bridge();
    const auto& doc = bridge.document();
    const auto& pending = service.pendingProposals();
    auto policy = server.policy();
    policy.allowWriteProposals = !diagnose;
    if (diagnose) policy.allowDangerousOperations = false;
    auto notify = [&] {
        emit server.proposalsChanged();
        refresh(window);
    };
    auto rpc = [&](const std::string& label, const std::string& tool, JsonObject args) {
        JsonValue request = JsonObject{{"jsonrpc","2.0"},{"id",1},{"method","tools/call"},
            {"params",JsonObject{{"name",tool},{"arguments",args}}}};
        JsonValue reply;
        probe.run(label + ".service", [&] {
            reply = service.handleJsonRpcRequest(request, doc, bridge.activeLayoutId(), policy,
                                                 server.documentRevision());
        });
        const auto* result = reply.find("result");
        if (!result || !result->find("isError") || result->find("isError")->asBool())
            throw std::runtime_error(reply.dump(0));
        JsonValue data;
        std::string error;
        const auto& content = result->find("content")->asArray().at(0);
        check(JsonValue::parse(content.find("text")->asString(), data, error), "invalid tool result");
        if (!diagnose && tool != "list_trains") probe.run(label + ".gui", notify);
        return data;
    };
    auto query = [&](const std::string& label) {
        auto result = rpc(label, "list_trains", {{"limit",10}});
        check(result.find("trains") && !result.find("trains")->asArray().empty(), "empty query");
    };
    if (diagnose) {
        std::cout << "scenario=read_only" << std::endl;
        check(pending.empty(), "unexpected drafts before diagnosis");
        const auto revision = server.documentRevision();
        if (const int mode = qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_QUERIES"))
            measureQueries(rpc, doc, policy, mode);
        query("list_trains");
        refresh(window);
        const auto summary = rpc("get_project_summary", "get_project_summary", {});
        check(summary.find("mode") && summary.find("mode")->asString() == "read_only" &&
              summary.find("trains") && summary.find("trains")->asInt() > 0, "invalid read-only summary");
        check(pending.empty() && server.documentRevision() == revision, "read-only query changed project");
        return;
    }
    const bool createTypes = isSupportEditionEnabled();
    const bool edit = qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_AI_EDIT") == 1;
    check(!edit || count >= 3, "AI edit benchmark requires at least 3 proposals");
    if (qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_AI_PHASES") == 1)
        app::AiProposalProbe::sink = [](const char* label, double ms) {
            std::cout << "ai_phase=" << label << " ms=" << ms << '\n';
        };
    std::cout << "scenario=" << (createTypes ? "support_create_train_type" : "free_rename_train") << std::endl;
    query("list_trains");
    const auto originalTypeCount = doc.trainTypes.size();
    std::vector<std::string> ids, names;
    std::vector<std::string> original;
    if (createTypes) {
        // Imported Support runs may all be synchronized with their templates.
        ids.resize(count);
        for (int i = 0; i < count; ++i) {
            auto name = "P0_type_" + std::to_string(i + 1);
            while (std::any_of(doc.trainTypes.begin(), doc.trainTypes.end(),
                               [&](const auto& entry) { return entry.second.name == name; }))
                name += "_";
            names.push_back(name);
        }
    } else {
        for (const auto& [id, train] : doc.trains)
            if (!train.isTemplateOnly) ids.push_back(id);
        std::sort(ids.begin(), ids.end());
        check(ids.size() >= static_cast<size_t>(count), "not enough distinct trains");
        ids.resize(count);
        for (const auto& id : ids) original.push_back(doc.trains.at(id).trainName);
    }
    auto checkOriginal = [&] {
        check(doc.trainTypes.size() == originalTypeCount, "type count changed");
        for (size_t i = 0; i < ids.size(); ++i) {
            if (createTypes) {
                check(ids[i].empty() || !doc.trainTypes.count(ids[i]), "unexpected committed type");
            } else {
                check(doc.trains.at(ids[i]).trainName == original[i], "original train name mismatch");
            }
        }
    };
    auto propose = [&](int i, const std::string& label, bool replaceMiddle = false) {
        const auto before = pending.size();
        check(before == (replaceMiddle ? ids.size() - 1 : static_cast<size_t>(i)), "unexpected draft count");
        if (createTypes) {
            auto data = rpc(label, "propose_create_train_type_or_range",
                            {{"entity","train_type"}, {"name",names[i]}});
            const auto* created = data.find("createdTrainTypeId");
            check(created && !created->asString().empty(), "missing created type ID");
            ids[i] = created->asString();
            check(std::find(ids.begin(), ids.begin() + i, ids[i]) == ids.begin() + i, "duplicate type ID");
            if (replaceMiddle) check(std::count(ids.begin(), ids.end(), ids[i]) == 1, "duplicate replacement ID");
        } else {
            rpc(label, "propose_update_train_schedule",
                {{"trainId",ids[i]}, {"trainName",original[i] + "_P0"}});
        }
        check(pending.size() == before + 1 && !pending.back().hasBlockingErrors, "invalid proposal");
        if (createTypes)
            check(pending.back().createdEntities.at("createdTrainTypeId").asString() == ids[i],
                  "draft type ID mismatch");
        checkOriginal();
        std::cout << "pending=" << pending.size() << " depends=" << pending.back().dependsOnEarlierPending
                  << std::endl;
    };
    auto merge = [&](bool all) {
        const std::string label = all ? "merge_all" : "merge_single";
        const auto size = pending.size();
        check(size && size == (all ? ids.size() : 1), "unexpected merge size");
        checkOriginal();
        const auto id = pending.front().id;
        std::unique_ptr<app::MacroCommand> command;
        std::string error;
        probe.run(label + ".build", [&] {
            command = all ? service.buildMergeAllProposalsCommand(doc, bridge.activeLayoutId(), &error)
                          : service.buildMergeProposalCommand(id, doc, bridge.activeLayoutId(), &error);
        });
        check(command && error.empty(), "merge build: " + error);
        int notifications = 0;
        const auto connection = QObject::connect(&server,&AiMcpServer::proposalsChanged,[&] { ++notifications; });
        probe.run(label + ".execute_and_gui", [&] {
            auto result = server.executeProposalMerge(std::move(command), all ? std::string{} : id);
            check(result.success, result.errorMessage);
            refresh(window);
        });
        QObject::disconnect(connection);
        check(notifications == 1, "unexpected proposal merge notifications");
        auto checkMerged = [&] {
            check(pending.empty(), "proposals remain");
            check(doc.trainTypes.size() == originalTypeCount + (createTypes ? size : 0), "merged type count");
            for (size_t i = 0; i < size; ++i) {
                if (createTypes)
                    check(doc.trainTypes.at(ids[i]).name == names[i], "merged type mismatch");
                else
                    check(doc.trains.at(ids[i]).trainName == original[i] + "_P0", "merge mismatch");
            }
        };
        checkMerged();
        if (all && edit) probe.run("verify_conflicts_after_merge", verifyConflicts);
        probe.run(label + ".undo_and_gui", [&] {
            check(bridge.undo().success, "undo failed");
            refresh(window);
        });
        checkOriginal();
        if (all && edit) {
            probe.run("verify_conflicts_first_undo", verifyConflicts);
            probe.run(label + ".redo_and_gui", [&] {
                check(bridge.redo().success, "redo failed");
                refresh(window);
            });
            checkMerged();
            probe.run("verify_conflicts_after_redo", verifyConflicts);
            probe.run(label + ".second_undo_and_gui", [&] {
                check(bridge.undo().success, "second undo failed");
                refresh(window);
            });
            checkOriginal();
        }
    };
    propose(0, "single");
    merge(false);
    for (int i = 0; i < count; ++i) propose(i, "proposal_" + std::to_string(i + 1));
    query("list_trains_with_drafts");
    const auto last = pending.back().id;
    rpc("withdraw_last", "discard_pending_proposal", {{"proposalId",last}});
    check(pending.size() == ids.size() - 1 && (pending.empty() || pending.back().id != last), "withdraw failed");
    checkOriginal();
    propose(count - 1, "replace_last");
    std::string layoutName;
    if (edit) {
        const int middle = count / 2;
        std::vector<std::string> remaining;
        for (const auto& p : pending) remaining.push_back(p.id);
        const auto removed = remaining[middle];
        remaining.erase(remaining.begin() + middle);
        rpc("withdraw_middle", "discard_pending_proposal", {{"proposalId",removed}});
        check(pending.size() == remaining.size(), "wrong middle withdrawal count");
        for (size_t i = 0; i < remaining.size(); ++i)
            check(pending[i].id == remaining[i] && !pending[i].hasBlockingErrors, "invalid retained proposal");
        checkOriginal();
        propose(middle, "replace_middle", true);
        check(bridge.activeLayout() != nullptr, "missing active layout");
        const auto revision = server.documentRevision();
        probe.run("edit_project_before_merge", [&] {
            const auto& layout = *bridge.activeLayout();
            layoutName = layout.name + "_P2";
            const auto result = bridge.execute(std::make_unique<app::ModifyLayoutCommand>(
                layout.id, layoutName, layout.newEntityPolicy, layout.layoutConfig), false);
            check(result.success, result.errorMessage);
            refresh(window);
        });
        check(server.documentRevision() != revision && bridge.activeLayout()->name == layoutName,
              "layout edit did not update live revision");
    }
    merge(true);
    if (edit) check(bridge.activeLayout()->name == layoutName, "undo lost live edit");
    app::AiProposalProbe::sink = nullptr;
}

bool reportValidation(const std::vector<core::ValidationResult>& issues) {
    struct Group {
        size_t total = 0, blocking = 0;
        const core::ValidationResult* example = nullptr;
    };
    std::map<std::string, Group> groups;
    size_t blocking = 0;
    for (const auto& issue : issues) {
        auto& group = groups[issue.errorCode];
        ++group.total;
        if (validation::ProjectValidator::hasBlockingErrors({issue})) {
            ++blocking;
            ++group.blocking;
            if (!group.example) group.example = &issue;
        }
    }
    const bool blocked = validation::ProjectValidator::hasBlockingErrors(issues);
    check(blocked == (blocking != 0), "inconsistent validation classification");
    std::cout << "issues=" << issues.size() << " blocking=" << blocking
              << " validation=" << (blocked ? "failed" : "passed") << std::endl;
    int examples = 0;
    for (const auto& [code, group] : groups) {
        std::cout << "errorCode=" << code << " total=" << group.total
                  << " blocking=" << group.blocking << std::endl;
        if (group.example && examples < 5) {
            ++examples;
            const auto& ids = group.example->relatedEntityIds;
            std::cout << "blocking_example=" << code << " message=" << group.example->message
                      << " relatedEntityIds=";
            for (size_t i = 0; i < ids.size() && i < 3; ++i)
                std::cout << (i ? "," : "") << ids[i];
            std::cout << std::endl;
        }
    }
    return blocked;
}

// TOPODIA_BENCHMARK_PANELS=1 adds read-only measurements after the original diagnosis.
void measurePanels(MainWindow& window) {
    Probe probe;
    auto* workbench = window.schedulingWorkbench();
    const auto& doc = window.bridge()->document();
    const auto& stations = doc.railwayNetwork.stations();
    auto verifyTree = [&](QTreeWidget* tree, int column, int role) {
        std::unordered_set<core::TrainID> seen;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            const auto id = QtSessionBridge::fromQString((*it)->data(column, role).toString());
            if (!id.empty()) check(doc.trains.count(id) && seen.insert(id).second, "invalid train row");
        }
        check(seen.size() == doc.trains.size(), "incomplete train tree");
    };
    auto open = [&](const char* name, auto action) {
        probe.run(name, [&] {
            action();
            refresh(window);
        });
    };
    check(workbench->customOriginCombo()->count() == int(stations.size()) &&
          workbench->customDestCombo()->count() == int(stations.size()), "missing custom stations");
    open("panel_schedule_trains_first", [&] { workbench->showEditorPage(1); });
    auto* trains = workbench->findChild<TrainsPage*>();
    check(trains && trains->isVisible(), "train editor hidden");
    verifyTree(trains->trainTree(), 1, Qt::UserRole);
    open("panel_station_first", [&] { workbench->showEditorPage(4); });
    auto* station = workbench->stationTimetablePage();
    check(station->isVisible() && stations.count(station->selectedStationId()), "missing station");
    open("panel_schedule_trains_repeat", [&] { workbench->showEditorPage(1); });
    open("panel_route_first", [&] { workbench->showRouteConfigPage(); });
    auto* route = workbench->routePanel();
    check(route->isVisible() && route->viaStationCombo()->count() == int(stations.size()) + 1,
          "missing route stations");
    open("panel_batch_first", [&] { workbench->showBatchGeneratePage(); });
    auto* batch = workbench->batchGeneratePanel();
    check(batch->isVisible() && doc.trains.count(batch->currentBaseTrainId()), "missing base train");
    open("panel_plan_first", [&] { workbench->showSchedulePlanPage(); });
    auto* picker = workbench->schedTrainPicker();
    open("panel_picker_first", [&] { picker->pickerButton()->click(); });
    check(picker->popupFrame()->isVisible(), "train picker hidden");
    verifyTree(picker->popupTree(), 0, Qt::UserRole + 1);
    picker->popupFrame()->hide();
    open("panel_network_return", [&] { window.setWorkspaceMode(WorkspaceMode::Network); });
    open("panel_network_trains_first", [&] { window.openSecondaryDrawer(DrawerPage::Trains); });
    auto* drawer = window.secondaryDrawer()->trainsPage();
    check(drawer->isVisible() && drawer != trains, "train drawer hidden");
    verifyTree(drawer->trainTree(), 1, Qt::UserRole);
    window.closeSecondaryDrawer();
    open("panel_network_trains_repeat", [&] { window.openSecondaryDrawer(DrawerPage::Trains); });
    open("panel_schedule_return", [&] { window.setWorkspaceMode(WorkspaceMode::Scheduling); });
    open("panel_conflicts_first", [&] { workbench->showGlobalConflictTab(); });
    auto* conflicts = workbench->globalConflictPanel();
    check(conflicts->isVisible() && conflicts->conflictCount() == int(conflicts->canvasConflicts().size()),
          "conflict table and canvas diverged");
    std::cout << "panel_conflicts_at_edition_level=" << conflicts->conflictCount() << std::endl;
    open("panel_conflicts_leave", [&] { window.setWorkspaceMode(WorkspaceMode::Network); });
    open("panel_conflicts_return", [&] { window.setWorkspaceMode(WorkspaceMode::Scheduling); });
}

void runWizardTask(NimbySaveImportDialog& dialog, const QString& path,
                   bool commit, bool cancel = false) {
    QEventLoop loop;
    bool finished = false, success = false, cancelled = false;
    int updates = 0;
    QString lastStage;
    QObject::connect(&dialog, &NimbySaveImportDialog::importTaskFinished, &loop, [&](bool ok) {
        finished = true;
        success = ok;
        loop.quit();
    });
    QObject::connect(&dialog, &NimbySaveImportDialog::importTaskProgress, &loop,
        [&](const QString& stage, quint64 completed, quint64 total, qint64 elapsed) {
            ++updates;
            if (stage != lastStage) {
                std::cout << "wizard_stage=" << stage.toStdString() << " elapsed_ms=" << elapsed
                          << " completed=" << completed << " total=" << total << std::endl;
                lastStage = stage;
            }
            if (cancel && updates > 1 && !cancelled) {
                cancelled = true;
                QTimer::singleShot(0, &loop, [&] { dialog.cancelImportTask(); });
            }
        });
    QTimer::singleShot(300000, &loop, &QEventLoop::quit);
    if (commit) dialog.acceptImportAsync();
    else dialog.loadSaveFileAsync(path);
    check(dialog.importTaskRunning(), "wizard did not start asynchronously");
    loop.exec();
    std::cout << "wizard_progress_events=" << updates << " finished=" << finished
              << " success=" << success << " cancelled=" << cancelled << std::endl;
    check(finished && !dialog.importTaskRunning(), "wizard task timed out");
    check(cancel ? cancelled && !success : success,
          "wizard task failed: " + dialog.loadErrorLabel()->text().toStdString());
}

// TOPODIA_BENCHMARK_SELECT=1 exercises the actual visible controls before committing.
void measureWizardSelection(Probe& probe, NimbySaveImportDialog& dialog) {
    auto* tabs = dialog.tabWidget();
    auto* table = dialog.previewTable();
    auto* lines = dialog.timetablePreviewTable();
    auto summary = [&](const char* when) {
        const auto& plan = dialog.currentTimetablePlan();
        std::cout << "selection_summary=" << when
                  << " selected_stations=" << dialog.currentPlan().selectedImportCount
                  << " selected_lines=" << plan.selectedLineCount
                  << " new_types=" << plan.plannedNewTrainTypeCount
                  << " templates=" << plan.plannedTemplateTrainCount
                  << " dispatched=" << plan.plannedDispatchedTrainCount << std::endl;
    };
    summary("initial");
    auto button = [&](const QString& text) -> QPushButton* {
        for (auto* b : tabs->currentWidget()->findChildren<QPushButton*>())
            if (b->text() == text && b->isVisible() && b->isEnabled()) return b;
        throw std::runtime_error("missing selection button " + text.toStdString());
    };
    auto measure = [&](const char* name, auto action) {
        refresh(dialog);
        probe.run(name, [&] {
            QEventLoop loop;
            QElapsedTimer timer;
            bool done = false, success = false;
            double first = -1, rows = -1, finish = -1;
            int updates = 0;
            auto ms = [&] { return timer.nsecsElapsed() / 1e6; };
            QObject::connect(&dialog, &NimbySaveImportDialog::importTaskProgress, &loop,
                [&](const QString& stage, quint64, quint64, qint64) {
                    if (!updates++) first = ms();
                    if (rows < 0 && stage.startsWith(QStringLiteral("显示"))) rows = ms();
                });
            QObject::connect(&dialog, &NimbySaveImportDialog::importTaskFinished, &loop,
                [&](bool ok) {
                    done = true;
                    success = ok;
                    finish = ms();
                    loop.quit();
                });
            QTimer::singleShot(300000, &loop, &QEventLoop::quit);
            timer.start();
            action();
            const double returned = ms();
            const bool busy = dialog.importTaskRunning();
            if (busy) loop.exec();
            check(!dialog.importTaskRunning() && (!busy || done) && (!done || success)
                      && tabs->isEnabled() && dialog.currentStepIndex() == NimbySaveImportDialog::StepSelect,
                  std::string(name) + " failed to restore selection page");
            refresh(dialog);
            std::cout << "selection=" << name << " returned_ms=" << returned
                      << " feedback_ms=" << first << " busy_on_return=" << busy
                      << " first_row_progress_ms=" << rows << " finished_ms=" << finish
                      << " interactive_ms=" << ms() << " updates=" << updates
                      << " visible_stations=" << table->rowCount()
                      << " selected_stations=" << dialog.currentPlan().selectedImportCount
                      << " selected_lines=" << dialog.currentTimetablePlan().selectedLineCount << std::endl;
        });
    };
    auto click = [&](const char* name, bool timetable, bool select) {
        auto* view = timetable ? lines : table;
        auto* b = button(!select ? QStringLiteral("取消全选") :
                         timetable ? QStringLiteral("全选可见可导入") : QStringLiteral("全选可见新增"));
        auto snapshot = [&] {
            std::vector<bool> states;
            if (timetable) {
                for (const auto& item : dialog.currentTimetablePlan().items)
                    states.push_back(item.selectedForImport);
            } else {
                for (const auto& item : dialog.currentPlan().items)
                    states.push_back(item.selectedForImport);
            }
            return states;
        };
        auto expected = snapshot();
        for (int row = 0; row < view->rowCount(); ++row) {
            const auto idx = view->item(row, 0)->data(Qt::UserRole).toULongLong();
            if (timetable) {
                const auto& line = dialog.currentTimetablePlan().items.at(idx);
                if (!line.routeValid || (select && !line.hasSimulatedTimings)) continue;
            } else if (dialog.currentPlan().items.at(idx).alreadyExists) continue;
            expected.at(idx) = select;
        }
        measure(name, [&] { b->click(); });
        check(snapshot() == expected, std::string(name) + " changed hidden or ineligible selections");
        for (int row = 0; row < view->rowCount(); ++row) {
            auto* box = view->item(row, 0);
            check((box->checkState() == Qt::Checked) == expected.at(box->data(Qt::UserRole).toULongLong()),
                  std::string(name) + " stale checkbox");
        }
    };
    tabs->setCurrentIndex(0);
    refresh(dialog);
    click("stations_select_default", false, true);
    click("stations_select_repeat", false, true);
    click("stations_clear", false, false);
    click("stations_clear_repeat", false, false);
    const int allRows = table->rowCount();
    check(allRows > 1, "filter benchmark requires multiple stations");
    QLineEdit* search = nullptr;
    for (auto* edit : tabs->currentWidget()->findChildren<QLineEdit*>())
        if (edit->placeholderText().contains(QStringLiteral("NIMBY ID"))) search = edit;
    check(search, "missing station filter");
    const auto firstId = QtSessionBridge::toQString(dialog.currentPlan().items.front().nimbyId);
    measure("stations_manual", [&] { table->item(allRows - 1, 0)->setCheckState(Qt::Checked); });
    measure("stations_filter", [&] { search->setText(firstId); });
    check(table->rowCount() > 0 && table->rowCount() < allRows, "station filter did not narrow results");
    click("stations_select_filtered", false, true);
    measure("stations_filter_clear", [&] { search->clear(); });
    check(table->rowCount() == allRows && table->item(allRows - 1, 0)->checkState() == Qt::Checked,
          "clearing filter lost manual selection");
    click("stations_reselect", false, true);
    if (dialog.stationTagFilterButton()->isEnabled()) {
        auto* menu = dialog.stationTagFilterMenu();
        auto* all = menu->findChild<QAction*>(QStringLiteral("tagAction_selectAll"));
        auto* clear = menu->findChild<QAction*>(QStringLiteral("tagAction_clearAll"));
        check(all && clear, "missing tag actions");
        measure("tags_select", [&] { all->trigger(); });
        measure("tags_clear", [&] { clear->trigger(); });
        check(table->rowCount() == allRows, "tag clear did not restore all rows");
    } else std::cout << "tags=unavailable" << std::endl;
    tabs->setCurrentIndex(1);
    refresh(dialog);
    click("lines_select_default", true, true);
    click("lines_select_repeat", true, true);
    click("lines_clear", true, false);
    click("lines_clear_repeat", true, false);
    click("lines_reselect", true, true);
    summary("final");
}

// Use the real writer to cover all persisted route, source and template fields.
// Serializing bounded batches avoids constructing a second full train set or
// a multi-GB JSON tree. Only the optional history run pays for this audit.
QByteArray projectDigest(const core::ProjectDocument& doc) {
    QCryptographicHash digest(QCryptographicHash::Sha256);
    auto append = [&](const core::ProjectDocument& part) {
        const auto data = persistence::ProjectWriter::serializeToString(part, -1);
        check(data.success, "history serialization failed");
        digest.addData(QByteArrayView(data.value.data(), static_cast<qsizetype>(data.value.size())));
    };
    {
        core::ProjectDocument network;
        network.schemaVersion = doc.schemaVersion;
        network.railwayNetwork = doc.railwayNetwork;
        network.trainTypes = doc.trainTypes;
        network.networkLayouts = doc.networkLayouts;
        network.diagramConfigs = doc.diagramConfigs;
        network.trainNumberRanges = doc.trainNumberRanges;
        network.editorDefaults = doc.editorDefaults;
        network.nimbySyncBinding = doc.nimbySyncBinding;
        append(network);
    }
    std::vector<const core::Train*> ordered;
    ordered.reserve(doc.trains.size());
    for (const auto& [id, train] : doc.trains) {
        check(id == train.id, "train key mismatch");
        ordered.push_back(&train);
    }
    std::sort(ordered.begin(), ordered.end(), [](auto a, auto b) { return a->id < b->id; });
    core::ProjectDocument batch;
    for (const auto* train : ordered) {
        batch.trains.emplace(train->id, *train);
        if (batch.trains.size() == 128) {
            append(batch);
            batch.trains.clear();
        }
    }
    if (!batch.trains.empty()) append(batch);
    return digest.result();
}

void verifyImportHistory(Probe& probe, MainWindow& window, const QByteArray& initial,
                         std::vector<std::vector<core::DataChangedEvent>>& notifications) {
    using Event = core::DataChangedEvent;
    auto& bridge = *window.bridge();
    auto& session = bridge.session();
    check(session.canUndo() && !session.canRedo() && notifications.size() == 1,
          "expected one import notification and undo step");
    QByteArray imported;
    probe.run("history_snapshot", [&] { imported = projectDigest(bridge.document()); });
    refresh(window);
    probe.run("history_undo", [&] {
        check(bridge.undo().success, "import undo failed");
        refresh(window);
    });
    check(!session.canUndo() && session.canRedo() && notifications.size() == 2 &&
          projectDigest(bridge.document()) == initial, "undo did not restore original project");
    std::vector<std::string> ids;
    for (const auto& ev : notifications.front()) {
        if (ev.entity != Event::EntityType::Train) continue;
        check(ev.change == Event::ChangeType::Created, "unexpected import train event");
        ids.push_back(ev.entityId);
    }
    const auto trainCount = ids.size();
    for (const auto& ev : notifications.back()) {
        if (ev.entity != Event::EntityType::Train) continue;
        check(ev.change == Event::ChangeType::Deleted && !ids.empty() && ev.entityId == ids.back(),
              "train undo event order mismatch");
        ids.pop_back();
    }
    check(ids.empty(), "missing train undo events");
    refresh(window);
    probe.run("history_redo", [&] {
        check(bridge.redo().success, "import redo failed");
        refresh(window);
    });
    check(session.canUndo() && !session.canRedo() && notifications.size() == 3 &&
          trainCount == bridge.document().trains.size(), "redo state mismatch");
    const auto& first = notifications.front();
    const auto& last = notifications.back();
    check(std::equal(first.begin(), first.end(), last.begin(), last.end(), [](const auto& a, const auto& b) {
        return a.entity == b.entity && a.change == b.change && a.entityId == b.entityId;
    }), "import and redo events differ");
    probe.run("history_verify", [&] {
        check(projectDigest(bridge.document()) == imported, "redo project content mismatch");
    });
    std::cout << "import_history=verified events=" << first.size() << " trains=" << trainCount
              << " digest=" << imported.toHex().toStdString() << std::endl;
    refresh(window);
}

void guiRun(Probe& probe, const QString& path, int count, bool diagnose) {
    MainWindow window;
    auto* bridge = window.bridge();
    check(bridge && bridge->session().filePath().empty() && window.aiMcpServer() &&
          !window.aiMcpServer()->isListening(), "expected unsaved project and disabled server");
    window.resize(1280, 800);
    window.show();
    refresh(window);
    const bool history = qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_HISTORY") == 1;
    const bool historyMemory = qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_HISTORY_MEMORY") == 1;
    check(!(history && historyMemory),
          "TOPODIA_BENCHMARK_HISTORY and TOPODIA_BENCHMARK_HISTORY_MEMORY cannot be enabled together");
    check(!(historyMemory && diagnose),
          "TOPODIA_BENCHMARK_HISTORY_MEMORY requires gui mode");
    const bool timings = qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_COMMIT") == 1;
    const auto initialMemoryCounts =
        topodia::test_support::history_memory::captureCounts(bridge->document());
    if (historyMemory) {
        check(!bridge->session().canUndo() && !bridge->session().canRedo(),
              "history memory expected clean undo/redo state before import");
    }
    QByteArray initial;
    std::vector<std::vector<core::DataChangedEvent>> notifications;
    QObject historyObserver;
    {
        NimbySaveImportDialog dialog(bridge, 2, QPointF(), &window);
        dialog.show();
        refresh(dialog);
        if (qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_CANCEL") == 1) {
            probe.run("wizard_cancel", [&] {
                runWizardTask(dialog, path, false, true);
                check(!dialog.hasCommittedImport() && bridge->document().trains.empty()
                      && bridge->document().railwayNetwork.stations().empty(),
                      "cancel changed the project");
            });
        }
        probe.run("wizard_load_and_preview", [&] {
            runWizardTask(dialog, path, false);
            refresh(dialog);
        });
        check(dialog.importTimetablesCheck()->isChecked() && dialog.currentTimetablePlan().selectedLineCount,
              "no timetable selected");
        if (qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_SELECT") == 1) {
            app::ImportCommitProbe::sink = reportCommitPhase;
            measureWizardSelection(probe, dialog);
            app::ImportCommitProbe::sink = nullptr;
        }
        probe.run("wizard_confirm", [&] {
            dialog.goToStep(NimbySaveImportDialog::StepConfirm);
            refresh(dialog);
        });
        if (historyMemory) {
            topodia::test_support::history_memory::reportStage(
                "before_commit", bridge->session(), check);
        }
        if (history) {
            initial = projectDigest(bridge->document());
            QObject::connect(bridge, &QtSessionBridge::dataChanged, &historyObserver,
                [&](const auto& events) { notifications.push_back(events); });
        }
        if (timings) app::ImportCommitProbe::sink = reportCommitPhase;
        probe.run("wizard_commit_and_gui", [&] {
            runWizardTask(dialog, path, true);
            check(dialog.hasCommittedImport(), "import failed");
            app::ImportCommitProbe phase("main.refresh_dialog");
            refresh(dialog);
        });
        check(dialog.importedStationCount() > 0 && dialog.importedSectionCount() > 0, "empty import");
    }
    if (historyMemory) {
        topodia::test_support::history_memory::reportStage(
            "after_dialog_destroyed_before_gui", bridge->session(), check);
    }
    {
        app::ImportCommitProbe phase("main.refresh_window");
        refresh(window);
    }
    if (historyMemory) {
        app::ImportCommitProbe::sink = nullptr;
        topodia::test_support::history_memory::runAfterImport(
            probe, window, initialMemoryCounts, [&] { refresh(window); }, check);
        return;
    }
    if (history) {
        verifyImportHistory(probe, window, initial, notifications);
        QObject::disconnect(bridge, nullptr, &historyObserver, nullptr);
        notifications.clear();
    }
    app::ImportCommitProbe::sink = nullptr;
    const auto& doc = bridge->document();
    const auto& net = doc.railwayNetwork;
    size_t records = 0, tracks = 0, templates = 0;
    for (const auto& entry : net.stations()) tracks += entry.second.yard.tracks.size();
    for (const auto& entry : doc.trains) {
        records += entry.second.schedule.records.size();
        templates += entry.second.isTemplateOnly;
    }
    std::cout << "stations_including_boxes=" << net.stations().size() << " yard_tracks=" << tracks
              << " sections=" << net.sections().size() << " trains=" << doc.trains.size()
              << " templates=" << templates << " schedule_records=" << records << std::endl;
    check(records && tracks && doc.trains.size() > templates, "incomplete project");
    auto switchTo = [&](WorkspaceMode mode, const std::string& label) {
        check(window.workspaceMode() != mode, "workspace already active");
        probe.run(label, [&] {
            window.setWorkspaceMode(mode);
            refresh(window);
            check(window.workspaceMode() == mode &&
                  window.schedulingWorkbench()->isVisible() == (mode == WorkspaceMode::Scheduling),
                  "workspace switch failed");
        });
    };
    switchTo(WorkspaceMode::Scheduling, "schedule_first");
    switchTo(WorkspaceMode::Network, "network_return");
    switchTo(WorkspaceMode::Scheduling, "schedule_repeat");
    bool blocked = false;
    {
        std::vector<core::ValidationResult> issues;
        probe.run("validate_all", [&] { issues = validation::ProjectValidator::validateAll(doc, true); });
        blocked = reportValidation(issues);
        if (!diagnose) check(!blocked, "blocking validation errors");
    }
    refresh(window);
    auto conflicts = [&] {
        std::vector<std::string> keys;
        for (const auto& conflict : logic::ConflictChecker::checkAll(doc)) keys.push_back(conflict.conflictKey);
        std::sort(keys.begin(), keys.end());
        return keys;
    };
    std::vector<std::string> baseline;
    probe.run("conflicts_and_sort_keys", [&] { baseline = conflicts(); });
    std::cout << "conflicts=" << baseline.size() << std::endl;
    refresh(window);
    ai(probe, window, count, diagnose, [&] { check(conflicts() == baseline, "conflict set changed"); });
    if (diagnose) {
        std::cout << "read_only_diagnosis=complete validation=" << (blocked ? "failed" : "passed");
        probe.report();
        if (qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_PANELS") == 1) measurePanels(window);
        check(!blocked, "blocking validation errors");
        return;
    }
    probe.run("verify_conflicts_after_undo", [&] { check(conflicts() == baseline, "conflict set changed"); });
}
} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    try {
        const auto args = application.arguments();
        const auto mode = args.value(2);
        const int count = args.value(3, "3").toInt();
        const bool diagnose = mode == "diagnose";
        check(args.size() >= 3 && args.size() <= 4 && (mode == "split" || mode == "gui" || diagnose) && count > 0,
              "usage: large_project_benchmark SAVE split|gui|diagnose [positive proposal count]");
        const QFileInfo save(args.at(1));
        check(save.isFile() && save.size() > 0, "invalid input");
        check(QDir().mkpath("cache/dev/6.7-P0"), "cache unavailable");
        QTemporaryDir temp("cache/dev/6.7-P0/settings-XXXXXX");
        check(temp.isValid(), "settings directory");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        for (auto scope : {QSettings::UserScope, QSettings::SystemScope})
            QSettings::setPath(QSettings::IniFormat, scope, QDir(temp.path()).absolutePath());
        std::cout << std::fixed << std::setprecision(3) << "mode=" << mode.toStdString()
                  << " support=" << isSupportEditionEnabled() << " qt=" << qVersion()
                  << " bytes=" << save.size() << " proposals=" << (diagnose ? 0 : count)
                  << " day=Monday scope=all heartbeat_ms=10" << std::endl;
        Probe probe;
        if (mode == "split") {
            check(qEnvironmentVariableIntValue("TOPODIA_BENCHMARK_HISTORY_MEMORY") != 1,
                  "TOPODIA_BENCHMARK_HISTORY_MEMORY requires gui mode");
            split(probe, save.absoluteFilePath());
        }
        else guiRun(probe, save.absoluteFilePath(), count, diagnose);
        std::cout << "status=success";
        probe.report();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "status=failed error=" << e.what() << std::endl;
        return 1;
    }
}
