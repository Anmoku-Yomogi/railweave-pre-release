#pragma once

#include "app/Commands.h"
#include <QDialog>
#include <array>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;

namespace railweave::gui {

class QtSessionBridge;
class StationTrackCanvasWidget;

class StationTrackEditorDialog final : public QDialog {
    Q_OBJECT
public:
    StationTrackEditorDialog(QtSessionBridge* bridge, const core::StationID& id, QWidget* parent = nullptr);

    const core::Station& draftStation() const { return draftStation_; }
    const core::StationLayerID& currentLayerId() const { return layer_; }
    core::StationLayerID addLayer(const std::string& name);
    bool selectLayer(const core::StationLayerID& id);
    bool removeLayer(const core::StationLayerID& id);
    bool addTrack(core::StationTrack track);
    bool removeTrack(core::StationTrackID id, std::optional<core::StationTrackID> reassignTo = std::nullopt);
    bool setSectionAttachment(const core::SectionID&, const core::StationLayerID&, core::StationThroatSide);
    bool setLink(const core::SectionID&, const core::StationTrackID&, core::StationThroatSide, bool connected);
    bool batchConnectRange(const std::vector<core::SectionID>& sections, core::StationThroatSide side,
                           std::size_t startTrackIdx, std::size_t endTrackIdx, bool connected);
    bool applyStandardDoubleTrack4Preset();
    bool applyTemplate(const logic::StationYardTemplate& tpl, bool skipConfirm = false);
    QWidget* defaultTemplateBanner() const { return defaultTemplateBanner_; }
    QPushButton* applyDefaultTemplateButton() const { return applyDefaultTemplateBtn_; }
    QPushButton* saveCustomTemplateButton() const { return saveTemplateBtn_; }
    QPushButton* manageCustomTemplatesButton() const { return manageTemplatesBtn_; }
    bool applyConnectAllInLayerPreset();
    bool applyStraightPreset();
    bool clearLayerLinks();
    QString throatDirectionSummary(core::StationThroatSide side) const;
    bool flipCurrentLayerThroats();
    bool flipSectionSide(const core::SectionID& sectionId);
    bool clearSectionLinks(const core::SectionID& sectionId);
    StationTrackCanvasWidget* canvas() const { return canvas_; }
    QPushButton* platformAppearanceButton() const { return appearance_; }
    void setPlatformAppearances(std::vector<core::StationPlatformAppearance> values);
    bool localUndo();
    bool localRedo();
    bool commitChanges();

private:
    friend class StationTrackCanvasWidget;
    struct Snapshot {
        core::Station station;
        app::TrackReassignments deleted;
        core::StationLayerID layer;
        core::StationTrackID track;
    };
    Snapshot snapshot() const;
    bool finish(Snapshot before);
    bool restore(std::vector<Snapshot>& source, std::vector<Snapshot>& destination);
    void buildUi();
    void openApplyTemplateDialog();
    QWidget* defaultTemplateBanner_ = nullptr;
    QPushButton* applyDefaultTemplateBtn_ = nullptr;
    QPushButton* saveTemplateBtn_ = nullptr;
    QPushButton* manageTemplatesBtn_ = nullptr;
    void refreshDefaultTemplate();
    QLabel* defaultTemplateLabel_ = nullptr;
    std::optional<logic::StationYardTemplate> defaultTemplate_;
    void refresh();
    void refreshProperties();
    void editTrack();
    void moveTrack(int step);
    void requestDeletion();
    void updateSectionControls();
    void updateBatchList();
    void updateHint();
    std::vector<const core::StationTrack*> tracks() const;
    std::vector<const core::StationThroatAttachment*> ports(core::StationThroatSide side) const;
    QString sectionLabel(const core::SectionID& id) const;
    bool changeLink(const core::StationThroatLink& link, bool connected);
    void eraseLayerLinks();

    std::unordered_map<core::SectionID, QPointF> directions_;
    QtSessionBridge* bridge_;
    core::Station draftStation_;
    app::TrackReassignments deletedTrackReassignments_;
    core::StationLayerID layer_;
    core::StationTrackID track_;
    std::vector<Snapshot> undo_, redo_;
    std::vector<std::string> legacyTexts_;
    bool refreshing_ = false;
    StationTrackCanvasWidget* canvas_ = nullptr;
    QComboBox *layers_, *section_, *sectionLayer_, *sectionSide_, *batchSide_, *from_, *to_;
    QListWidget *trackList_, *batchList_;
    QLineEdit *code_, *name_;
    std::array<QCheckBox*, 4> capabilities_;
    QComboBox *direction_, *kind_;
    QWidget* properties_;
    QPushButton *appearance_, *undoButton_, *redoButton_, *standard_;
    QLabel* hint_;
};

}  // namespace railweave::gui
