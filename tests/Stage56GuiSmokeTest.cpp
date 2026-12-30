#include "app/Commands.h"
#include "core/Persistence.h"
#include "gui/StationTrackEditorDialog.h"
#include "gui/SettingsDialog.h"
#include "gui/SupportExtension.h"
#include "support/gui/CustomYardTemplateDialog.h"
#include "support/logic/SupportStationYardTemplates.h"
#include "support/gui/StationPlatformAppearanceDialog.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/AppSettings.h"
#include "gui/AiMcpServer.h"
#include "gui/AiProposalReviewDialog.h"
#include <QEventLoop>
#include <QHostAddress>
#include <QTcpSocket>
#include "support/gui/AssistDialogs.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/LineTimetableWidget.h"
#include "gui/MainWindow.h"
#include "gui/NetworkView.h"
#include "gui/NetworkScene.h"
#include <QTreeWidget>
#include <QLineF>
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/TimetableEditorDialog.h"
#include "gui/TrainPickerWidget.h"
#include "logic/ConflictChecker.h"

#include <QApplication>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QTimer>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QWheelEvent>
#include <cassert>
#include <algorithm>
#include <iostream>
#include <memory>

using namespace topodia::app;
using namespace topodia::core;
using namespace topodia::gui;
using namespace topodia::logic;

static void testPlatformAppearanceEditor() {
    using namespace topodia::persistence;
    QtSessionBridge bridge;
    Station station{"H", "枢纽", "", 3, ""};
    station.yard.layers = {{"G", "地面", 0, ""}, {"U", "高架", 1, ""}};
    station.yard.tracks = {{"1", "G", "1", "到发", 0, {}}, {"2", "G", "2", "到发", 1, {}},
                           {"3", "U", "3", "正线", 0, {}}};
    assert(bridge.session().mutableDocumentUnchecked().railwayNetwork.addStation(station).success);
    StationTrackEditorDialog editor(&bridge, "H");
    editor.show();
    assert(editor.platformAppearanceButton()->isVisible());
    StationPlatformAppearanceDialog dialog(editor.draftStation(), {});
    assert(dialog.addPlatform({"island", "1/2", "G", StationPlatformKind::Island, {"1","2"}, 0}));
    assert(!dialog.addPlatform({"wrong", "跨层", "U", StationPlatformKind::Island, {"2","3"}, 1}));
    assert(dialog.addPlatform({"side", "3", "U", StationPlatformKind::Side, {"3"}, 1}));
    assert(dialog.movePlatform(-1));
    assert(dialog.editPlatform("island", {"island", "1/2 站台", "G", StationPlatformKind::Island, {"1","2"}, 1}));
    assert(dialog.addPlatform({"bay", "港湾", "G", StationPlatformKind::Bay, {"1"}, 2}));
    assert(dialog.removePlatform("bay"));
    dialog.accept();
    assert(dialog.result() == QDialog::Accepted);
    const auto groups = dialog.appearances();
    assert(groups.size() == 2 && groups[0].id == "side" && groups[1].name == "1/2 站台");
    editor.setPlatformAppearances(groups);
    QApplication::processEvents();
    assert(editor.localUndo() && editor.draftStation().platformAppearances.empty());
    assert(editor.localRedo() && editor.draftStation().platformAppearances == groups);
    assert(editor.commitChanges());
    const auto& net = bridge.document().railwayNetwork;
    assert(net.getStation("H")->yard == station.yard);
    assert(net.getStation("H")->platformAppearances == groups);
    const auto serialized = ProjectWriter::serializeToString(bridge.document(), 2);
    assert(serialized.success);
    const auto loaded = ProjectParser::parseFromString(serialized.value);
    assert(loaded.success);
    const auto* restored = loaded.value.document.railwayNetwork.getStation("H");
    assert(restored && restored->platformAppearances == groups && restored->yard == station.yard);
    assert(bridge.undo().success && net.getStation("H")->platformAppearances.empty());
    assert(bridge.redo().success && net.getStation("H")->platformAppearances == groups);
}

static void testCustomYardTemplates() {
    auto* extension = activeSupportExtension();
    assert(extension && isSupportEditionEnabled());
    assert(saveCustomStationYardTemplates({}));
    auto extras = extension->extraStationYardTemplates();
    assert(extras.size() == 5);
    const StationYardTemplate* cross = nullptr;
    for (const auto& tpl : extras) {
        assert(tpl.isBuiltIn && tpl.isSupportOnly);
        if (tpl.id == "support_two_level_cross") cross = &tpl;
    }
    assert(cross);
    QtSessionBridge bridge;
    auto& net = bridge.session().mutableDocumentUnchecked().railwayNetwork;
    assert(net.addStation({"Y", "枢纽", "", 5, ""}).success);
    assert(net.addStation({"B", "批量", "", 5, ""}).success);
    StationTrackEditorDialog editor(&bridge, "Y");
    editor.show();
    QApplication::processEvents();
    assert(editor.saveCustomTemplateButton() == editor.findChild<QPushButton*>("btnSaveCustomYardTemplate"));
    assert(editor.manageCustomTemplatesButton() == editor.findChild<QPushButton*>("btnManageCustomYardTemplates"));
    assert(editor.saveCustomTemplateButton() && editor.saveCustomTemplateButton()->isVisible());
    assert(editor.manageCustomTemplatesButton() && editor.manageCustomTemplatesButton()->isVisible());
    assert(editor.applyTemplate(*cross, true));
    const auto original = editor.draftStation();
    assert(original.yard.layers.size() == 2 && original.platformAppearances.size() == 2);
    assert(editor.localUndo() && editor.draftStation().platformAppearances.empty());
    assert(editor.localRedo() && editor.draftStation().platformAppearances == original.platformAppearances);
    QTimer::singleShot(0, [] {
        auto* dialog = qobject_cast<SaveCustomYardTemplateDialog*>(QApplication::activeModalWidget());
        assert(dialog && dialog->objectName() == "dlgSaveCustomYardTemplate");
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        assert(buttons && buttons->button(QDialogButtonBox::Save)->isEnabled());
        buttons->button(QDialogButtonBox::Save)->click();
    });
    editor.saveCustomTemplateButton()->click();
    auto saved = loadCustomStationYardTemplates();
    assert(saved.size() == 1 && saved.front().name == "枢纽 站场模板");
    auto custom = saved.front();
    custom.platformAppearances[0].name = "自定义站台";
    assert(upsertCustomStationYardTemplate(custom));
    const auto merged = extension->extraStationYardTemplates();
    assert(merged.size() == 6 && merged.back().id == custom.id && !merged.back().isBuiltIn);
    assert(merged.back().platformAppearances == custom.platformAppearances);
    assert(editor.applyTemplate(merged.back(), true));
    const auto applied = editor.draftStation();
    assert(applied.platformAppearances.size() == 2 && applied.platformAppearances[0].name == "自定义站台");
    for (const auto& group : applied.platformAppearances) {
        assert(group.trackIds.size() == 2);
        for (const auto& id : group.trackIds) {
            const auto* track = applied.yard.findTrack(id);
            assert(track && track->layerId == group.layerId);
        }
    }
    assert(editor.localUndo() && editor.draftStation().platformAppearances == original.platformAppearances);
    assert(editor.localRedo() && editor.draftStation().platformAppearances == applied.platformAppearances);
    assert(editor.commitChanges() && net.getStation("Y")->platformAppearances == applied.platformAppearances);
    assert(bridge.undo().success && net.getStation("Y")->platformAppearances.empty());
    assert(bridge.redo().success && net.getStation("Y")->platformAppearances == applied.platformAppearances);

    const auto id = QString::fromStdString(custom.id);
    SettingsDialog settings;
    auto* tabs = settings.findChild<QTabWidget*>();
    assert(tabs);
    tabs->setCurrentWidget(settings.defaultYardTemplateTable()->parentWidget());
    settings.show();
    QApplication::processEvents();
    auto* manage = settings.findChild<QPushButton*>("btnSettingsManageCustomYardTemplates");
    assert(manage && manage->isVisible());
    for (int level = 0; level <= 10; ++level) {
        auto* combo = settings.defaultYardTemplateCombo(level);
        assert(combo && combo->findData(id) > 0);
        for (const auto& tpl : extras)
            assert((combo->findData(QString::fromStdString(tpl.id)) > 0) ==
                   (tpl.targetKind != StationYardTemplateTargetKind::Depot));
        combo->setCurrentIndex(combo->findData(id));
    }
    custom.name = "重命名";
    assert(upsertCustomStationYardTemplate(custom));
    QTimer::singleShot(0, [] {
        auto* dialog = qobject_cast<ManageCustomYardTemplatesDialog*>(QApplication::activeModalWidget());
        assert(dialog && dialog->objectName() == "dlgManageCustomYardTemplates");
        auto* table = dialog->findChild<QTableWidget*>();
        assert(table && table->rowCount() == 4);
        dialog->accept();
    });
    manage->click();
    for (int level = 0; level <= 10; ++level) {
        auto* combo = settings.defaultYardTemplateCombo(level);
        assert(combo->currentData().toString() == id && combo->currentText().contains("重命名"));
    }
    auto& appSettings = AppSettings::instance();
    const auto old = appSettings.defaultYardTemplateIdForLevel(5);
    appSettings.setDefaultYardTemplateIdForLevel(5, id);
    StationTrackEditorDialog blank(&bridge, "B");
    assert(blank.applyDefaultTemplateButton());
    blank.applyDefaultTemplateButton()->click();
    const auto groups = blank.draftStation().platformAppearances;
    assert(groups.size() == 2 && groups[0].name == "自定义站台");
    appSettings.setDefaultYardTemplateIdForLevel(5, old);
    BatchApplyYardTemplatesSummary summary;
    auto batch = buildBatchApplyStationYardTemplatesCommand(bridge.document(), bridge.activeLayoutId(),
                                                           {{5, &custom}}, &summary, true);
    assert(summary.updatedStationCount == 1 && bridge.execute(std::move(batch), false).success);
    assert(net.getStation("B")->platformAppearances == groups);
    assert(bridge.undo().success && net.getStation("B")->platformAppearances.empty());
    assert(bridge.redo().success && net.getStation("B")->platformAppearances == groups);
    assert(saveCustomStationYardTemplates({}));
}

static void testSupportAiHttp() {
    MainWindow window;
    window.show();
    QApplication::processEvents();
    auto* server = window.aiMcpServer();
    auto* bridge = window.bridge();
    AiServerConfig cfg{0,true,QStringLiteral("test-local-secret"),true};
    assert(isSupportEditionEnabled() && server && server->start(cfg));
    const auto prompt = server->buildAutoInstallPrompt();
    const auto url = QString("http://127.0.0.1:%1/mcp").arg(server->serverPort());
    assert(prompt.contains(url) && prompt.contains("get_project_summary") && prompt.contains("Support"));
    assert(prompt.contains("get_project_summary(includeConflicts=false)"));
    assert(prompt.contains("Authorization: Bearer " + cfg.authToken) && prompt.contains("/health"));
    for (auto brand : {"DSH","DeepSeek","Claude","Cursor","Antigravity","Codex","Windsurf"})
        assert(!prompt.contains(brand,Qt::CaseInsensitive));
    const auto yaml = server->buildClientConfigSnippet("Streamable HTTP (YAML)");
    assert(yaml.contains("serverName: topodia") && yaml.contains("transport: streamable-http"));
    assert(yaml.contains("url: " + url) && yaml.contains("headers:\n  Authorization:") && yaml.contains("Bearer " + cfg.authToken));
    auto noAuth = cfg;
    noAuth.port = server->serverPort();
    noAuth.requireAuth = false;
    assert(!AiMcpServer::clientConfigSnippet("YAML",noAuth).contains("headers"));
    assert(!AiMcpServer::autoInstallPrompt(noAuth,true).contains(cfg.authToken));
    auto post = [&](const QByteArray& body, const QByteArray& path = "/") {
        QTcpSocket client;
        QEventLoop loop;
        QObject::connect(&client,&QTcpSocket::disconnected,&loop,&QEventLoop::quit);
        QTimer::singleShot(5000,&loop,&QEventLoop::quit);
        client.connectToHost(QHostAddress::LocalHost,server->serverPort());
        client.write("POST " + path + " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(server->serverPort()) +
            "\r\nX-TopoDia-Token: " + cfg.authToken.toUtf8() + "\r\nContent-Type: application/json\r\nContent-Length: " +
            QByteArray::number(body.size()) + "\r\n\r\n" + body);
        loop.exec();
        return client.readAll();
    };
    auto notice = post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    assert(notice.startsWith("HTTP/1.1 202 Accepted\r\n") && notice.endsWith("Content-Length: 0\r\n\r\n"));
    assert(notice.contains("Connection: close") && notice.contains("Cache-Control: no-store"));
    assert(server->logs().last().status == 202);
    const auto tools = post(R"({"jsonrpc":"2.0","method":"tools/list","id":1})");
    assert(tools.startsWith("HTTP/1.1 200") && tools.contains("list_support_yard_templates") &&
           tools.contains("propose_create_station") && tools.contains("propose_conflict_assist_fix"));
    for (auto name : {"list_template_trains","get_template_train_detail","propose_update_template_train",
                      "propose_manage_train_template_link"}) assert(tools.contains(name));
    auto snapshot = [&] { return topodia::persistence::ProjectWriter::serializeToString(bridge->document(),0).value; };
    const auto before = snapshot();
    const bool dirtyBefore = bridge->session().isDirty();
    const bool undoBefore = bridge->session().canUndo();
    const QByteArray params = R"("method":"tools/call","params":{"name":"propose_create_station","arguments":{"name":"AI-Hub","templateId":"support_double_6_hub"}}})";
    assert(post("{\"jsonrpc\":\"2.0\"," + params).startsWith("HTTP/1.1 202 Accepted"));
    assert(server->service().pendingProposals().empty());
    const auto reply = post("{\"jsonrpc\":\"2.0\",\"id\":2," + params);
    assert(reply.contains("pending_review") && snapshot() == before);
    assert(window.scene()->aiDraftOverlayItemCount() > 0);
    assert(bridge->session().isDirty() == dirtyBefore && bridge->session().canUndo() == undoBefore);
    const auto& pending = server->service().pendingProposals();
    assert(pending.size() == 1 && pending.front().kind == AiProposalKind::CustomMacro);
    window.openAiProposalReviewDialog();
    {
        auto* dialog = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
        assert(dialog && dialog->isVisible() && !dialog->isModal());
        auto* table = dialog->findChild<QTableWidget*>();
        assert(table && table->columnCount() == 3 && table->rowCount() == int(pending.front().diffRows.size()));
        assert(table->rowCount() >= 2 && table->item(0,2)->text().contains("AI-Hub"));
        dialog->findChild<QPushButton*>("btnMergeAiProposal")->click();
        dialog->accept();
    }
    assert(pending.empty() && snapshot() != before);
    assert(window.scene()->aiDraftOverlayItemCount() == 0);
    bool found = false;
    for (const auto& [id,s] : bridge->document().railwayNetwork.stations())
        if (s.name == "AI-Hub" && s.yard.tracks.size() == 6) found = true;
    assert(found && bridge->undo().success && snapshot() == before);
    using namespace topodia::json;
    auto call = [&](const std::string& name, JsonObject args, bool expectError = false) {
        JsonValue request = JsonObject{{"jsonrpc","2.0"},{"id",3},{"method","tools/call"},
            {"params",JsonObject{{"name",name},{"arguments",args}}}};
        const auto response = post(QByteArray::fromStdString(request.dump()),"/mcp");
        assert(response.startsWith("HTTP/1.1 200"));
        JsonValue rpc, data;
        std::string error;
        assert(JsonValue::parse(response.mid(response.indexOf("\r\n\r\n")+4).toStdString(),rpc,error));
        const auto& result = *rpc.find("result");
        assert(result.find("isError")->asBool() == expectError);
        assert(JsonValue::parse(result.find("content")->asArray().at(0).find("text")->asString(),data,error));
        return data;
    };
    QTimer::singleShot(0,&window,[] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        assert(box && box->icon() == QMessageBox::Warning);
        box->accept();
    });
    QMessageBox::warning(&window,"Support warning","Support warning text");
    emit bridge->statusMessage("Support failed command",true);
    auto report = call("get_diagnostics_and_recent_errors",{});
    bool warning = false, failure = false;
    for (const auto& row : report.find("recentGuiErrors")->asArray()) {
        if (row.find("category")->asString() == "dialog_warning" && row.find("title")->asString() == "Support warning")
            warning = row.find("message")->asString() == "Support warning text";
        if (row.find("category")->asString() == "command_error" && row.find("message")->asString() == "Support failed command")
            failure = true;
    }
    assert(warning && failure);
    Station station;
    station.id = station.name = "existing";
    assert(bridge->execute(std::make_unique<CreateStationCommand>(station,bridge->activeLayoutId(),Point2D{})).success);
    const auto originalLayout = bridge->activeLayoutId();
    auto secondLayout = *bridge->activeLayout();
    secondLayout.id = secondLayout.name = "ai_other_layout";
    secondLayout.stationLayouts.at(station.id).pos = {80, 90};
    assert(bridge->execute(std::make_unique<CreateLayoutCommand>(secondLayout)).success);
    const auto initial = snapshot();
    auto created = call("propose_create_station",{{"name","AI endpoint"}});
    const auto end = created.find("createdStationId")->asString();
    auto section = call("propose_create_section",{{"fromStationId",station.id},{"toStationId",end},{"mode","double"}});
    const auto& sectionIds = section.find("createdSectionIds")->asArray();
    assert(sectionIds.size() == 2);
    auto line = call("propose_create_line",{{"name","AI line"},{"stationIds",JsonArray{station.id,end}},
                                            {"sectionIds",JsonArray{sectionIds[0]}}});
    assert(pending.size() == 3 && snapshot() == initial);
    auto* scene = window.scene();
    assert(scene->aiDraftOverlayItemCount() > 0);
    const auto diagnosticsBefore = server->service().diagnostics().size();
    assert(bridge->setActiveLayout(QString::fromStdString(secondLayout.id)).success);
    assert(pending.size() == 3 && server->service().diagnostics().size() == diagnosticsBefore);
    assert(bridge->setActiveLayout(QString::fromStdString(originalLayout)).success);
    assert(pending.size() == 3 && scene->aiDraftOverlayItemCount() > 0 && snapshot() == initial);
    window.openAiProposalReviewDialog();
    {
        auto* dialog = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
        assert(dialog && dialog->isVisible() && pending.back().dependsOnEarlierPending && !pending.back().hasBlockingErrors);
        auto* button = dialog->findChild<QPushButton*>("btnMergeAllAiProposals");
        assert(button);
        button->click();
        dialog->accept();
    }
    const auto& net = bridge->document().railwayNetwork;
    assert(pending.empty() && net.getStation(end) && net.getLine(line.find("createdLineId")->asString()));
    for (const auto& id : sectionIds) assert(net.getSection(id.asString()));
    assert(bridge->undo().success && snapshot() == initial);
    assert(bridge->redo().success);
    auto base = call("propose_create_train",{{"trainNumber","D901"},{"lineId",*line.find("createdLineId")},
        {"departureTime","10:00"}});
    auto generated = call("propose_batch_generate_trains",{{"baseTrainId",*base.find("createdTrainId")},
        {"startTime","10:10"},{"endTime","10:20"},{"intervalSeconds",600},{"markBaseAsTemplateOnly",true},
        {"syncChildrenWithBase",true},{"linkToBase",true}});
    const auto id = generated.find("createdTrainIds")->asArray().at(0).asString();
    std::string reason;
    auto setup = server->service().buildMergeAllProposalsCommand(bridge->document(),bridge->activeLayoutId(),&reason);
    assert(setup && reason.empty() && bridge->execute(std::move(setup),false).success);
    server->service().clearPendingProposals();
    emit server->proposalsChanged();
    const auto linked = snapshot();
    auto trains = call("list_trains",{});
    assert(trains.find("trains")->asArray().at(0).find("templateLink")->find("syncWithBase")->asBool());
    auto* danger = window.findChild<QAction*>("actAiPermDangerous");
    assert(danger && danger->isEnabled() && !danger->isChecked() && !server->policy().allowDangerousOperations);
    JsonObject detach{{"action","detach"},{"trainIds",JsonArray{id}}};
    auto denied = call("propose_manage_train_template_link",detach,true);
    assert(denied.find("error")->asString().find("允许高危操作") != std::string::npos && pending.empty());
    danger->trigger();
    assert(server->policy().allowDangerousOperations);
    auto risk = call("propose_manage_train_template_link",detach);
    assert(risk.find("isHighRisk")->asBool() && pending.size() == 1 && pending.front().isHighRisk);
    window.openAiProposalReviewDialog();
    {
        auto* dialog = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
        assert(dialog && dialog->isVisible() && dialog->findChild<QTreeWidget*>("aiProposalTree")
               ->topLevelItem(0)->child(0)->text(0).contains("[高危]"));
        for (bool confirm : {false,true}) {
            bool shown = false;
            QTimer::singleShot(0,dialog,[&] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                assert(box && box->objectName() == "msgAiHighRiskConfirm");
                assert(box->text().contains(QString::fromStdString(pending.front().highRiskReason)));
                shown = true;
                for (auto* button : box->buttons()) {
                    if (box->buttonRole(button) == (confirm ? QMessageBox::AcceptRole : QMessageBox::RejectRole)) {
                        button->click();
                        return;
                    }
                }
                assert(false);
            });
            dialog->findChild<QPushButton*>("btnMergeAiProposal")->click();
            assert(shown && pending.empty() == confirm && bridge->document().trains.at(id).syncWithBase == !confirm);
            if (!confirm) assert(snapshot() == linked);
        }
        dialog->accept();
    }
    assert(pending.empty() && bridge->undo().success && snapshot() == linked);
    {
        const auto removedId = generated.find("createdTrainIds")->asArray().at(1).asString();
        const auto oldTime = bridge->document().trains.at(id).schedule.records.front().departureTime;
        const auto extra = call("propose_create_station",{{"name","AI branch"},{"x",480},{"y",180}});
        const auto extraId = extra.find("createdStationId")->asString();
        call("propose_apply_yard_template",{{"stationIds",JsonArray{station.id}},{"templateId","support_double_6_hub"}});
        const auto pair = call("propose_create_section",{{"fromStationId",end},{"toStationId",extraId},{"mode","double"}});
        const auto& tracks = pair.find("createdSectionIds")->asArray();
        const auto branch = call("propose_create_line",{{"name","AI branch line"},{"stationIds",JsonArray{end,extraId}},
                                                        {"sectionIds",JsonArray{tracks.at(0)}}});
        const auto shift = call("propose_batch_modify_or_delete_trains",
                                {{"action","shift"},{"trainIds",JsonArray{id}},{"shiftSeconds",60}});
        call("propose_batch_modify_or_delete_trains",{{"action","delete"},{"trainIds",JsonArray{removedId}}});
        assert(pending.size() == 6 && snapshot() == linked && bridge->session().canRedo());
        const auto overlay = server->service().buildDraftVisualOverlay(bridge->document(),originalLayout);
        assert(overlay.hasAny && overlay.stations.size() == 2 && overlay.sections.size() == 2 &&
               overlay.lines.size() == 1 && overlay.trains.size() == 2);
        assert(std::any_of(overlay.stations.begin(),overlay.stations.end(),[&](const auto& s) {
            return s.stationId == station.id && !s.isNew;
        }));
        const int itemCount = scene->aiDraftOverlayItemCount();
        assert(itemCount > 0);
        scene->setAiDraftOverlayVisible(false);
        assert(scene->aiDraftOverlayItemCount() == 0);
        scene->setAiDraftOverlayVisible(true);
        assert(scene->aiDraftOverlayItemCount() == itemCount);
        window.setWorkspaceMode(WorkspaceMode::Scheduling);
        auto* workbench = window.schedulingWorkbench();
        workbench->selectLineAxis(line.find("createdLineId")->asString());
        auto* canvas = workbench->diagramCanvas();
        assert(canvas->hasAiDraftRuns());
        auto draftFor = [&](const TrainID& target) -> const AiDraftDiagramRun& {
            const auto& runs = canvas->aiDraftRuns();
            auto found = std::find_if(runs.begin(),runs.end(),[&](const auto& r) { return r.run.trainId == target; });
            assert(found != runs.end());
            return *found;
        };
        assert(draftFor(id).isModified && draftFor(removedId).isDeleted && draftFor(removedId).isHighRisk);
        assert(draftFor(id).proposalId == shift.find("proposalId")->asString());
        window.openAiProposalReviewDialog();
        auto* review = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
        auto* entries = review->findChild<QTreeWidget*>("aiProposalTree");
        auto* group = entries->topLevelItem(entries->topLevelItemCount()-1);
        assert(group && group->childCount() == 2 && group->child(0)->data(0,Qt::UserRole).toInt() == 4);
        entries->setCurrentItem(group->child(0));
        review->findChild<QPushButton*>("btnJumpAiProposal")->click();
        assert(draftFor(id).isFocused && !draftFor(removedId).isFocused);
        assert(!canvas->grab().isNull() && snapshot() == linked);
        QTimer::singleShot(0,review,[] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            assert(box && box->objectName() == "msgAiHighRiskConfirm");
            for (auto* button : box->buttons()) {
                if (box->buttonRole(button) == QMessageBox::AcceptRole) {
                    button->click();
                    return;
                }
            }
            assert(false);
        });
        review->findChild<QPushButton*>("btnMergeAllAiProposals")->click();
        assert(pending.empty() && scene->aiDraftOverlayItemCount() == 0 && !canvas->hasAiDraftRuns());
        assert(net.getStation(extraId) && net.getStation(station.id)->yard.tracks.size() == 6);
        assert(net.getLine(branch.find("createdLineId")->asString()));
        for (const auto& track : tracks) assert(net.getSection(track.asString()));
        assert(!bridge->document().trains.count(removedId));
        assert(oldTime && bridge->document().trains.at(id).schedule.records.front().departureTime ==
               *oldTime + Duration{60});
        assert(bridge->undo().success && snapshot() == linked);
        review->accept();
    }
    danger->trigger();
    window.setWorkspaceMode(WorkspaceMode::Scheduling);
    const auto mixedBefore = snapshot();
    const auto destination = call("propose_create_station",{{"name","AI focus"},{"x",620},{"y",-320}});
    const auto focusId = destination.find("createdStationId")->asString();
    call("propose_create_section",{{"fromStationId",end},{"toStationId",focusId},{"mode","double"}});
    auto train = call("propose_create_train",{{"trainNumber","D970"},{"lineId",*line.find("createdLineId")},
                                               {"departureTime","16:30"}});
    const auto trainId = train.find("createdTrainId")->asString();
    auto checkDot = [&](const char* name,const char* expected) {
        auto* host = window.findChild<QWidget*>(name);
        assert(host);
        auto* dot = host->findChild<QWidget*>("aiBadgeDot",Qt::FindDirectChildrenOnly);
        assert(dot && dot->property("aiDotState").toString() == expected);
        assert(dot->isHidden() == (QString(expected) == "none"));
    };
    auto checkAll = [&](const char* expected) {
        for (auto* name : {"btnModeNetwork","btnModeScheduling","btnOverviewStations","btnOverviewSections",
                           "btnOverviewTrains","editorPage0Btn","editorPage1Btn","AiProposalBanner","BtnAiStatusPill"})
            checkDot(name,expected);
    };
    assert(pending.size() == 3 && !net.getStation(focusId) && !bridge->document().trains.count(trainId));
    checkAll("unread");
    server->stop();
    assert(window.aiStatusPillButton()->isVisible() && window.aiProposalBanner()->isVisible());
    window.openAiProposalReviewDialog();
    auto* card = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
    assert(card && card->isVisible() && !card->isModal());
    auto* tree = card->findChild<QTreeWidget*>("aiProposalTree");
    assert(tree && tree->topLevelItemCount() == 3);
    assert(tree->topLevelItem(0)->text(0).contains("路网站点"));
    assert(tree->topLevelItem(1)->text(0).contains("区间与平行线网"));
    tree->setCurrentItem(tree->topLevelItem(1)->child(0));
    checkDot("btnOverviewSections","reviewed");
    checkDot("btnModeNetwork","unread");
    tree->setCurrentItem(tree->topLevelItem(0)->child(0));
    card->findChild<QPushButton*>("btnJumpAiProposal")->click();
    QApplication::processEvents();
    assert(window.workspaceMode() == WorkspaceMode::Network && card->isVisible());
    const auto center = window.view()->mapToScene(window.view()->viewport()->rect().center());
    assert(QLineF(center,QPointF(620,-320)).length() < 5.0);
    checkDot("btnModeNetwork","reviewed");
    checkDot("btnModeScheduling","unread");
    assert(pending.size() == 3 && pending[0].reviewed && pending[1].reviewed && !pending[2].reviewed);
    card->findChild<QPushButton*>("btnMarkAllAiReviewed")->click();
    checkAll("reviewed");
    assert(pending.size() == 3 && snapshot() == mixedBefore);
    card->findChild<QPushButton*>("btnMergeAllAiProposals")->click();
    assert(pending.empty() && net.getStation(focusId) && bridge->document().trains.count(trainId));
    checkAll("none");
    assert(bridge->undo().success && snapshot() == mixedBefore);
    checkAll("none");
    card->accept();
}

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    QTemporaryDir settingsDir;
    assert(settingsDir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    testPlatformAppearanceEditor();
    testCustomYardTemplates();
    testSupportAiHttp();

    // 1. 构建小型单线测试路网（A - B - C 单线双向）与区间基准时分标定验证
    MainWindow assistWin;
    assistWin.show();
    QApplication::processEvents();

    // 构建小型单线测试路网（A - B - C 单线双向）
    auto makeSt = [](const std::string& id, const std::string& name, int lv) {
        Station s;
        s.id = id;
        s.name = name;
        s.level = lv;
        return s;
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateStationCommand>(makeSt("sA", "小倉", 8),
                                                              "layout_default", Point2D{0, 0}),
                         false)
               .success);
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateStationCommand>(makeSt("sB", "諫早", 6),
                                                              "layout_default", Point2D{200, 0}),
                         false)
               .success);
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateStationCommand>(makeSt("sC", "長崎", 8),
                                                              "layout_default", Point2D{400, 0}),
                         false)
               .success);

    auto makeSec = [](const std::string& id, const std::string& a, const std::string& b, int64_t rt) {
        Section s;
        s.id = id;
        s.name = id;
        s.startStationId = a;
        s.endStationId = b;
        s.direction = SectionDirection::Bidirectional;
        s.sectionNetId = RailwayNetwork::kDefaultNetId;
        s.baseRunTime = Duration{rt};
        return s;
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateSectionCommand>(makeSec("secAB", "sA", "sB", 600),
                                                              "layout_default"),
                         false)
               .success);
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateSectionCommand>(makeSec("secBC", "sB", "sC", 600),
                                                              "layout_default"),
                         false)
               .success);

    Line mainLine;
    mainLine.id = "line_main";
    mainLine.name = "长崎模拟线";
    mainLine.stationIds = {"sA", "sB", "sC"};
    mainLine.sectionIds = {"secAB", "secBC"};
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateLineCommand>(mainLine, "layout_default"), false)
               .success);

    assert(assistWin.bridge()->document().trainTypes.count("tt_local") == 1);
    assert(assistWin.bridge()->document().trainTypes.count("tt_express") == 1);

    // 直接构建特急列车 K901（小倉 08:00 -> 諫早 08:08/08:10 -> 長崎 08:22）用于标定与冲突消解冒烟验证
    Train k901Train;
    k901Train.id = "tr_k901";
    k901Train.trainNumber = "K901";
    k901Train.trainTypeId = "tt_express";
    k901Train.route.occurrences = {{"ok1", "sA"}, {"ok2", "sB"}, {"ok3", "sC"}};
    k901Train.route.sectionIds = {"secAB", "secBC"};
    k901Train.route.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    k901Train.schedule.id = "sched_k901";
    k901Train.schedule.records = {
        {"ok1", "sA", std::nullopt, ServiceTime{8 * 3600}, StopType::Stop, "1"},
        {"ok2", "sB", ServiceTime{8 * 3600 + 8 * 60}, ServiceTime{8 * 3600 + 10 * 60}, StopType::Stop, "2"},
        {"ok3", "sC", ServiceTime{8 * 3600 + 22 * 60}, std::nullopt, StopType::Stop, "1"},
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateTrainCommand>(k901Train), false)
               .success);
    QApplication::processEvents();
    assert(assistWin.bridge()->document().trains.size() == 1);

    // 2. 区间基准时分标定对话框：K901 实测 08:00->08:08 (480s) 与 08:10->08:22 (720s)
    RunTimeCalibrationDialog calDlg(assistWin.bridge(), &assistWin);
    calDlg.setUseAllFormalTrains(true);
    calDlg.setAggregateMode(CalibrationAggregate::Median);
    assert(calDlg.previewCount() == 2);
    assert(calDlg.applyCheckedEntries());
    assert(assistWin.bridge()->document().railwayNetwork.getSection("secAB")->baseRunTime ==
           Duration{480});
    assert(assistWin.bridge()->document().railwayNetwork.getSection("secBC")->baseRunTime ==
           Duration{720});
    assert(assistWin.bridge()->undo().success);
    assert(assistWin.bridge()->document().railwayNetwork.getSection("secAB")->baseRunTime ==
           Duration{600});

    // 4. 构建反向普通列车造成 secAB 单线对向相撞 -> 全网冲突面板 + 交会分析 + 智能消解闭环
    Train revTrain;
    revTrain.id = "tr_rev";
    revTrain.trainNumber = "L102";
    revTrain.trainTypeId = "tt_local";
    revTrain.route.occurrences = {{"ro1", "sC"}, {"ro2", "sB"}, {"ro3", "sA"}};
    revTrain.route.sectionIds = {"secBC", "secAB"};
    revTrain.route.directions = {TraversalDirection::EndToStart, TraversalDirection::EndToStart};
    revTrain.schedule.id = "sched_rev";
    revTrain.schedule.records = {
        {"ro1", "sC", std::nullopt, ServiceTime{7 * 3600 + 50 * 60}, StopType::Stop, ""},
        {"ro2", "sB", ServiceTime{8 * 3600 + 2 * 60}, ServiceTime{8 * 3600 + 3 * 60}, StopType::Stop, ""},
        {"ro3", "sA", ServiceTime{8 * 3600 + 12 * 60}, std::nullopt, StopType::Stop, ""},
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateTrainCommand>(revTrain), false)
               .success);

    assistWin.setWorkspaceMode(WorkspaceMode::Scheduling);
    SchedulingWorkbench* wb = assistWin.schedulingWorkbench();
    assert(wb != nullptr && wb->globalConflictPanel() != nullptr);
    wb->selectLineAxis("line_main");
    auto* canvas = wb->diagramCanvas();
    canvas->setTimeRange(ServiceTime{7*3600 + 45*60}, ServiceTime{8*3600 + 30*60});
    canvas->resetZoom();
    canvas->setDragEditEnabled(true);
    wb->showSchedulePlanPage();
    wb->findChild<QToolButton*>("editorMaximizeBtn")->click();
    assert(canvas->isHidden() && wb->planTable()->isVisible());
    wb->showGlobalConflictTab();
    QApplication::processEvents();
    const int initialConflicts = wb->globalConflictPanel()->conflictCount();
    assert(initialConflicts >= 1);
    {
        auto* panel = wb->globalConflictPanel();
        assert(canvas->isVisible() && !canvas->isDragEditEnabled());
        assert(!canvas->simulateDragPoint("tr_k901", "ok1", false, 60, false));
        auto redPoint = [canvas]() {
            const QImage image = canvas->grab().toImage();
            const double dpr = image.devicePixelRatio();
            for (int y = image.height() - 1; y >= 0; y -= 2)
                for (int x = 0; x < image.width(); x += 2) {
                    const QPointF pt(x / dpr, y / dpr);
                    if (image.pixelColor(x, y) != Qt::white &&
                        !canvas->hitTestConflictCandidates(pt).empty())
                        return pt;
                }
            return QPointF(-1, -1);
        };
        const auto point = redPoint();
        assert(point.x() >= 0);
        const auto before = wb->schedTrainPicker()->currentTrainId();
        panel->table()->clearSelection();
        assert(!canvas->renderToImage().isNull());
        QMouseEvent press(QEvent::MouseButtonPress, point, canvas->mapToGlobal(point),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &press);
        QApplication::processEvents();
        const auto sel = panel->selectedConflict();
        assert(sel && sel->sectionId == "secAB");
        auto* detail = panel->findChild<QLabel*>("conflictDetailLabel");
        assert(detail && detail->isVisible() && detail->text().contains(QStringLiteral("单线对向")));
        assert(detail->text().contains("K901") && detail->text().contains("L102"));
        assert(detail->text().contains(QStringLiteral("推荐避让/会车站")));
        assert(detail->text().contains(QStringLiteral("小倉")) || detail->text().contains(QStringLiteral("諫早")));
        assert(detail->text().contains(QStringLiteral("K901 等待约 720 秒")));
        assert(detail->text().contains(QStringLiteral("L102 等待约 300 秒")));
        assert(panel->findChild<QPushButton*>("assistFixBtn")->isEnabled());
        assert(wb->schedTrainPicker()->currentTrainId() == before);

        // 同车、同经停位置但不同区间，以及同区间的其他经停，均不应误报。
        auto wrong = *sel;
        wrong.sectionId = "parallel";
        canvas->setConflictAnalysis(true, {wrong});
        assert(redPoint().x() < 0);
        wrong = *sel;
        wrong.occA = wrong.occB = "other_occurrence";
        canvas->setConflictAnalysis(true, {wrong});
        assert(redPoint().x() < 0);
        wb->findChild<QToolButton*>("editorCollapseBtn")->click();
        assert(canvas->isDragEditEnabled());
        wb->showGlobalConflictTab();
        assert(redPoint().x() >= 0);

        // 从不含冲突车次的轴双击跳转，实际走到“车次时段”，不能预先重置缩放。
        wb->setAxisMode(DiagramAxisMode::CustomOriginDest);
        assert(canvas->displayData().timetableColumns.empty());
        panel->table()->cellDoubleClicked(0, 0);
        QApplication::processEvents();
        auto* dialog = assistWin.findChild<TimetableEditorDialog*>();
        assert(dialog && dialog->isVisible());
        dialog->close();
        QApplication::processEvents();
        assert(wb->findChild<QComboBox*>("diagramTimeRange")->currentData().toInt() == 3);
        auto wheel = [canvas](int x, int delta, Qt::KeyboardModifiers mods) {
            const QPointF pos(x, canvas->height()/2);
            QWheelEvent ev(pos, canvas->mapToGlobal(pos), {}, QPoint(0, delta),
                           Qt::NoButton, mods, Qt::NoScrollPhase, false);
            QApplication::sendEvent(canvas, &ev);
            QApplication::processEvents();
        };
        const auto trainZoom = canvas->zoomX();
        const auto trainWidth = canvas->contentWidth();
        const auto trainStart = canvas->visibleTimeStart();
        const auto trainEnd = canvas->visibleTimeEnd();
        assert(trainStart.seconds > 0 && trainEnd.seconds - trainStart.seconds < 7200);
        wheel(canvas->width()/2, -120, Qt::NoModifier);
        assert(canvas->visibleTimeStart() == trainStart && canvas->visibleTimeEnd() == trainEnd);
        wheel(canvas->width()/2, -120, Qt::ControlModifier);
        assert(canvas->zoomX() < trainZoom && canvas->contentWidth() < trainWidth);
        assert(canvas->visibleTimeStart() < trainStart && trainEnd < canvas->visibleTimeEnd());
        assert(canvas->timeStart().seconds == 0 && canvas->timeEnd().seconds >= 86400);
        assert(canvas->horizontalScrollOffset() > 0);
        for (int i = 0; i < 40; ++i) wheel(canvas->width()/2, -120, Qt::ControlModifier);
        assert(canvas->horizontalScrollOffset() < 1 && canvas->contentWidth() <= canvas->width());
        assert(canvas->visibleTimeStart().seconds == 0 && canvas->visibleTimeEnd().seconds >= 86400);
        // 图内和站名列都沿纵向滚动，到达边界后不应自动切换为缩放。
        canvas->setZoomFactors(2.0, 2.0);
        canvas->setHorizontalScrollOffset(100.0);
        const auto offset = canvas->horizontalScrollOffset();
        canvas->setVerticalScrollOffset(80.0);
        const auto pan = canvas->verticalScrollOffset();
        assert(pan > 0);
        wheel(canvas->width()/2, 120, Qt::NoModifier);
        assert(canvas->verticalScrollOffset() < pan);
        wheel(canvas->width()/2, 120, Qt::NoModifier);
        assert(canvas->verticalScrollOffset() == 0);
        wheel(25, -120, Qt::NoModifier);
        assert(canvas->verticalScrollOffset() > 0);
        assert(canvas->zoomX() == 2.0 && canvas->horizontalScrollOffset() == offset);
        const auto vertical = canvas->verticalScrollOffset();
        wheel(canvas->width()/2, 120, Qt::ShiftModifier);
        assert(canvas->horizontalScrollOffset() < offset && canvas->verticalScrollOffset() == vertical);
        wheel(canvas->width()/2, 120, Qt::AltModifier);
        assert(canvas->zoomY() > 2.0 && canvas->zoomX() == 2.0);
        wheel(canvas->width()/2, -120, Qt::ControlModifier);
        assert(canvas->zoomX() < 2.0);
        for (int page = 0; page < wb->leftTabs()->count(); ++page) {
            if (page == 3) wb->showGlobalConflictTab();
            else wb->showEditorPage(page);
            QApplication::processEvents();
            canvas->setZoomFactors(2.0, 2.0);
            canvas->setHorizontalScrollOffset(100.0);
            canvas->setVerticalScrollOffset(80.0);
            const auto x = canvas->horizontalScrollOffset(), y = canvas->verticalScrollOffset();
            wheel(canvas->width()/2, 120, Qt::NoModifier);
            assert(canvas->verticalScrollOffset() < y && canvas->horizontalScrollOffset() == x);
            wheel(canvas->width()/2, 120, Qt::ShiftModifier);
            assert(canvas->horizontalScrollOffset() < x);
            wheel(canvas->width()/2, 120, Qt::AltModifier);
            assert(canvas->zoomY() > 2.0 && canvas->zoomX() == 2.0);
            wheel(canvas->width()/2, -120, Qt::ControlModifier);
            assert(canvas->zoomX() < 2.0);
        }
        wb->findChild<QToolButton*>("editorCollapseBtn")->click();
        assert(canvas->isVisible() && canvas->isDragEditEnabled());
        wb->showGlobalConflictTab();
        canvas->resetZoom();
    }

    MeetingTableDialog meetDlg(assistWin.bridge(), &assistWin);
    QApplication::processEvents();
    assert(meetDlg.rowCount() >= 1);

    wb->globalConflictPanel()->table()->selectRow(0);
    QApplication::processEvents();
    const auto selConflict = wb->globalConflictPanel()->selectedConflict();
    assert(selConflict.has_value());

    AssistFixDialog fixDlg(assistWin.bridge(), *selConflict, {}, &assistWin);
    assert(fixDlg.proposalCount() >= 1);
    assert(fixDlg.applyProposalAt(0));
    QApplication::processEvents();
    assert(wb->globalConflictPanel()->conflictCount() < initialConflicts);

    // 撤销消解后冲突恢复
    assert(assistWin.bridge()->undo().success);
    QApplication::processEvents();
    assert(wb->globalConflictPanel()->conflictCount() == initialConflicts);

    // 5. NIMBY 写回兼容模式 GUI 冒烟（AssistFixDialog + TimetableEditorDialog）
    {
        // 非 NIMBY 冲突的 AssistFixDialog 应隐藏且不勾选兼容模式
        assert(fixDlg.nimbyCompatCheckBox() != nullptr);
        assert(!fixDlg.nimbyCompatCheckBox()->isChecked());
        assert(fixDlg.nimbyCompatCheckBox()->isHidden());

        // 普通非 NIMBY 车次的 TimetableEditorDialog 应隐藏 nimbyHintLabel
        TimetableEditorDialog plainTtDlg(assistWin.bridge(), "tr_k901", &assistWin);
        assert(plainTtDlg.nimbyHintLabel() != nullptr);
        assert(plainTtDlg.nimbyHintLabel()->isHidden());

        // 创建 NIMBY 模板 + 2 趟同步派生班次 + 对向锁定冲突车
        Train nimbyTpl;
        nimbyTpl.id = "tpl_nimby";
        nimbyTpl.trainNumber = "N-TPL";
        nimbyTpl.trainTypeId = "tt_local";
        nimbyTpl.isTemplateOnly = true;
        nimbyTpl.route.occurrences = {{"nt1", "sC"}, {"nt2", "sB"}, {"nt3", "sA"}};
        nimbyTpl.route.sectionIds = {"secBC", "secAB"};
        nimbyTpl.route.directions = {TraversalDirection::EndToStart, TraversalDirection::EndToStart};
        nimbyTpl.schedule.id = "sched_tpl_nimby";
        nimbyTpl.schedule.records = {
            {"nt1", "sC", std::nullopt, ServiceTime{0}, StopType::Stop, ""},
            {"nt2", "sB", ServiceTime{300}, ServiceTime{360}, StopType::Stop, ""},
            {"nt3", "sA", ServiceTime{660}, std::nullopt, StopType::Stop, ""},
        };
        {
            NimbyTrainSourceMeta meta;
            meta.scheduleId = "0x6000000090001";
            meta.lineId = "0x4000000090001";
            nimbyTpl.nimbySource = meta;
        }

        auto makeDerived = [&](const std::string& id, const std::string& num, int64_t offset, int dispIdx) {
            Train tr = nimbyTpl;
            tr.id = id;
            tr.trainNumber = num;
            tr.isTemplateOnly = false;
            tr.baseTrainId = nimbyTpl.id;
            tr.syncWithBase = true;
            tr.baseTimeOffsetSeconds = offset;
            tr.route.occurrences = {{id + "_o1", "sC"}, {id + "_o2", "sB"}, {id + "_o3", "sA"}};
            tr.schedule.id = "sched_" + id;
            tr.schedule.records = {
                {id + "_o1", "sC", std::nullopt, ServiceTime{offset}, StopType::Stop, ""},
                {id + "_o2", "sB", ServiceTime{offset + 300}, ServiceTime{offset + 360}, StopType::Stop, ""},
                {id + "_o3", "sA", ServiceTime{offset + 660}, std::nullopt, StopType::Stop, ""},
            };
            tr.nimbySource->dispatchIndex = dispIdx;
            tr.nimbySource->importedFirstDeparture = ServiceTime{offset};
            return tr;
        };

        Train nimbyRun1 = makeDerived("tr_nimby_1", "N101", 10 * 3600, 0);
        Train nimbyRun2 = makeDerived("tr_nimby_2", "N103", 11 * 3600, 1);

        // 对向车在 secAB (10:03..10:08) 与 nimbyRun1 (10:06..10:11) 单线对向相撞
        Train nimbyOpp;
        nimbyOpp.id = "tr_nimby_opp";
        nimbyOpp.trainNumber = "N-EXP";
        nimbyOpp.trainTypeId = "tt_express";
        nimbyOpp.isTemplateOnly = false;
        nimbyOpp.route.occurrences = {{"no1", "sA"}, {"no2", "sB"}, {"no3", "sC"}};
        nimbyOpp.route.sectionIds = {"secAB", "secBC"};
        nimbyOpp.route.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
        nimbyOpp.schedule.id = "sched_nimby_opp";
        nimbyOpp.schedule.records = {
            {"no1", "sA", std::nullopt, ServiceTime{10 * 3600 + 180}, StopType::Stop, ""},
            {"no2", "sB", ServiceTime{10 * 3600 + 480}, ServiceTime{10 * 3600 + 540}, StopType::Stop, ""},
            {"no3", "sC", ServiceTime{10 * 3600 + 840}, std::nullopt, StopType::Stop, ""},
        };

        assert(assistWin.bridge()->execute(std::make_unique<CreateTrainCommand>(nimbyTpl), false).success);
        assert(assistWin.bridge()->execute(std::make_unique<CreateTrainCommand>(nimbyRun1), false).success);
        assert(assistWin.bridge()->execute(std::make_unique<CreateTrainCommand>(nimbyRun2), false).success);
        assert(assistWin.bridge()->execute(std::make_unique<CreateTrainCommand>(nimbyOpp), false).success);
        QApplication::processEvents();

        // 验证 TimetableEditorDialog::nimbyHintLabel() 对模板与派生车次的可见性与文案
        TimetableEditorDialog tplTtDlg(assistWin.bridge(), "tpl_nimby", &assistWin);
        assert(tplTtDlg.nimbyHintLabel() != nullptr);
        assert(!tplTtDlg.nimbyHintLabel()->isHidden());
        assert(tplTtDlg.nimbyHintLabel()->text().contains(QStringLiteral("NIMBY 线路模板")));
        assert(tplTtDlg.nimbyHintLabel()->text().contains(QStringLiteral("2")));

        TimetableEditorDialog runTtDlg(assistWin.bridge(), "tr_nimby_1", &assistWin);
        assert(runTtDlg.nimbyHintLabel() != nullptr);
        assert(!runTtDlg.nimbyHintLabel()->isHidden());
        assert(runTtDlg.nimbyHintLabel()->text().contains(QStringLiteral("NIMBY 派生班次")));

        // 定位 nimbyRun1 与 nimbyOpp 在 secAB 的冲突
        const auto allConflicts = ConflictChecker::checkAll(assistWin.bridge()->document(), {});
        std::optional<GlobalConflict> nimbyConflict;
        for (const auto& c : allConflicts) {
            if (c.sectionId == "secAB" &&
                ((c.trainA == "tr_nimby_1" && c.trainB == "tr_nimby_opp") ||
                 (c.trainA == "tr_nimby_opp" && c.trainB == "tr_nimby_1"))) {
                nimbyConflict = c;
                break;
            }
        }
        assert(nimbyConflict.has_value());

        AssistFixDialog nimbyFixDlg(assistWin.bridge(), *nimbyConflict, {}, &assistWin);
        assert(nimbyFixDlg.nimbyCompatCheckBox() != nullptr);
        assert(nimbyFixDlg.nimbyCompatCheckBox()->isChecked());
        assert(!nimbyFixDlg.nimbyCompatCheckBox()->isHidden());
        nimbyFixDlg.setTrainLocked("tr_nimby_opp", true);
        QApplication::processEvents();
        assert(nimbyFixDlg.proposalCount() >= 1);

        // 查找模板停站延长方案（包含 "同步修改基底模板"）
        int tplRow = -1;
        for (int r = 0; r < nimbyFixDlg.proposalTable()->rowCount(); ++r) {
            if (nimbyFixDlg.proposalTable()->item(r, 0)->text().contains(QStringLiteral("同步修改基底模板"))) {
                tplRow = r;
                break;
            }
        }
        assert(tplRow >= 0);

        const int64_t origRun1DepB =
            assistWin.bridge()->document().trains.at("tr_nimby_1").schedule.records[1].departureTime->seconds;
        const int64_t origRun2DepB =
            assistWin.bridge()->document().trains.at("tr_nimby_2").schedule.records[1].departureTime->seconds;

        assert(nimbyFixDlg.applyProposalAt(tplRow));
        QApplication::processEvents();

        const int64_t newRun1DepB =
            assistWin.bridge()->document().trains.at("tr_nimby_1").schedule.records[1].departureTime->seconds;
        const int64_t newRun2DepB =
            assistWin.bridge()->document().trains.at("tr_nimby_2").schedule.records[1].departureTime->seconds;
        assert(newRun1DepB > origRun1DepB);
        assert(newRun2DepB - origRun2DepB == newRun1DepB - origRun1DepB);

        // 单步 Undo 完整还原模板及所有派生子车次
        assert(assistWin.bridge()->undo().success);
        QApplication::processEvents();
        assert(assistWin.bridge()->document().trains.at("tr_nimby_1").schedule.records[1].departureTime->seconds ==
               origRun1DepB);
        assert(assistWin.bridge()->document().trains.at("tr_nimby_2").schedule.records[1].departureTime->seconds ==
               origRun2DepB);
    }

    // 5.3 非模态智能消解与工作台共用预览
    {
        auto* bridge = assistWin.bridge();
        auto* panel = wb->globalConflictPanel();
        wb->selectLineAxis("line_main");
        wb->showGlobalConflictTab();
        panel->refreshAll();
        auto* filter = panel->typeFilterCombo();
        const auto type = QStringLiteral("单线对向相撞");
        filter->setCurrentText(type);
        QApplication::processEvents();
        assert(filter->currentText() == type && panel->conflictCount() >= 2);
        const auto before = panel->filteredConflicts();
        const auto total = ConflictChecker::checkAll(bridge->document(), {}).size();
        auto* open = panel->findChild<QPushButton*>("assistFixBtn");
        auto openRow = [&](int row) {
            panel->table()->selectRow(row);
            assert(panel->selectedConflict() && open && open->isEnabled());
            open->click();
            QApplication::processEvents();
            auto* dlg = assistWin.findChild<AssistFixDialog*>("assistFixDialog");
            assert(dlg && !dlg->isModal() && dlg->isVisible());
            return dlg;
        };
        QPointer<AssistFixDialog> dlg = openRow(0);
        auto* list = dlg->findChild<QListWidget*>("assistConflictDiffList");
        auto* summary = dlg->findChild<QLabel*>("assistConflictDiffSummary");
        auto* apply = dlg->findChild<QPushButton*>("applyBtn");
        auto* banner = dlg->findChild<QLabel*>("assistStaleBanner");
        auto* recompute = dlg->findChild<QPushButton*>("assistRecomputeBtn");
        assert(list && summary && apply && banner && recompute);
        auto checkPreview = [&] {
            assert(canvas->hasSchedulePreviewRuns() && wb->lineTimetableWidget()->hasSchedulePreview());
            assert(list->count() > 0 && list->item(0)->text().startsWith(QStringLiteral("[消除]")));
            assert(summary->text().contains(QStringLiteral("预计消除")));
            assert(apply->isEnabled() && !dlg->isProposalsStale());
        };
        checkPreview();
        const QPointF pos = list->visualItemRect(list->item(0)).center();
        for (auto event : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent mouse(event, pos, list->viewport()->mapToGlobal(pos), Qt::LeftButton,
                              event == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                              Qt::NoModifier);
            QApplication::sendEvent(list->viewport(), &mouse);
        }
        QApplication::processEvents();
        assert(list->currentRow() == 0 && dlg->isVisible() && !dlg->isModal());
        checkPreview();
        assert(openRow(1) == dlg);
        assert(assistWin.findChildren<AssistFixDialog*>("assistFixDialog").size() == 1);
        assert(openRow(0) == dlg);
        dlg->setTrainLocked(before.front().trainA, true);
        dlg->setTrainLocked(before.front().trainB, true);
        assert(!canvas->hasSchedulePreviewRuns() && !wb->lineTimetableWidget()->hasSchedulePreview());
        assert(!list->count() && summary->text().isEmpty() && !apply->isEnabled());
        dlg->setTrainLocked(before.front().trainA, false);
        dlg->setTrainLocked(before.front().trainB, false);
        checkPreview();

        auto changed = bridge->document().trains.at(k901Train.id).schedule;
        changed.records.front().departureTime->seconds += 30;
        assert(bridge->execute(std::make_unique<ModifyScheduleCommand>(k901Train.id, changed), false).success);
        QApplication::processEvents();
        assert(dlg->isProposalsStale() && banner->isVisible() && recompute->isVisible());
        assert(!apply->isEnabled() && !dlg->applyProposalAt(0) && !list->count());
        assert(!canvas->hasSchedulePreviewRuns() && !wb->lineTimetableWidget()->hasSchedulePreview());
        assert(bridge->undo().success);
        QApplication::processEvents();
        assert(dlg->isProposalsStale());
        const auto undoText = bridge->session().undoText();
        const auto redoText = bridge->session().redoText();
        const bool dirty = bridge->session().isDirty();
        recompute->click();
        checkPreview();
        assert(!banner->isVisible() && !recompute->isVisible());
        dlg->close();
        QApplication::processEvents();
        assert(!dlg || !dlg->isVisible());
        assert(!canvas->hasSchedulePreviewRuns() && !wb->lineTimetableWidget()->hasSchedulePreview());
        assert(bridge->session().isDirty() == dirty && bridge->session().undoText() == undoText);
        assert(bridge->session().canRedo() && bridge->session().redoText() == redoText);
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        dlg = openRow(0);
        auto* commit = dlg->findChild<QPushButton*>("applyBtn");
        assert(commit && commit->isEnabled());
        commit->click();
        QApplication::processEvents();
        assert(!dlg || !dlg->isVisible());
        assert(!canvas->hasSchedulePreviewRuns() && !wb->lineTimetableWidget()->hasSchedulePreview());
        assert(filter->currentText() == type && panel->filteredConflicts().size() < before.size());
        assert(ConflictChecker::checkAll(bridge->document(), {}).size() < total);
        const auto next = panel->selectedConflict();
        assert(next && next->conflictKey == before[1].conflictKey);
        assert(bridge->undo().success);
        QApplication::processEvents();
        assert(ConflictChecker::checkAll(bridge->document(), {}).size() == total);
        assert(panel->filteredConflicts().size() == before.size());
        for (size_t i = 0; i < before.size(); ++i)
            assert(panel->filteredConflicts()[i].conflictKey == before[i].conflictKey);
    }

    std::cout << "Stage56GuiSmokeTest: ALL PASSED!\n";
    return 0;
}
