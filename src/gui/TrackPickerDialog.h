#pragma once
#include "logic/StationTrackQuery.h"
#include <QDialog>

class QLineEdit;
class QListWidget;
class QTableWidgetItem;

namespace railweave::gui {

class TrackPickerDialog : public QDialog {
public:
    TrackPickerDialog(const core::ProjectDocument&, const core::StationID&,
                      const std::optional<core::SectionID>& in, const std::optional<core::SectionID>& out,
                      core::StopType, std::optional<logic::StationTrackQuery::Window>,
                      const core::TrainID&, const core::OccurrenceID&,
                      const std::optional<core::StationTrackID>&, const std::string&, QWidget* parent = nullptr);
    std::optional<core::StationTrackID> selectedTrackId() const;
    std::string selectedPlatformText() const;
    const std::vector<logic::ReachableTrackOption>& options() const { return options_; }

    static std::vector<logic::ReachableTrackOption> available(
        const core::ProjectDocument&, const core::TrainID&, const core::ScheduleRecord&);
    static bool pick(const core::ProjectDocument&, const core::TrainID&, core::ScheduleRecord&, QWidget*);
    static bool assign(const core::ProjectDocument&, const core::TrainID&, core::ScheduleRecord&,
                       const std::optional<core::StationTrackID>&);
    static void formatItem(QTableWidgetItem*, const core::Station*, const core::ScheduleRecord&);

private:
    QListWidget* list_ = nullptr;
    QLineEdit* text_ = nullptr;
    std::vector<logic::ReachableTrackOption> options_;
};
}  // namespace railweave::gui
