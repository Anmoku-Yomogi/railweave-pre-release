#pragma once
#include "gui/AppSettings.h"
#include "logic/DiagramService.h"
#include <QAbstractTableModel>
#include <QSet>
#include <map>
#include <unordered_map>

namespace railweave::gui {
struct LineFilter {
    int direction = 0;
    QString type, via, from, to;
    bool stops = false;
    std::optional<std::pair<int64_t, int64_t>> window;
    bool pinnedOnly = false;
    QSet<QString> pinnedTrains;
    bool matches(const logic::AxisTimetableColumn&, const std::vector<logic::DiagramStationRow>&) const;
};
struct LineLayout {
    LinePreferences prefs;
    LinePreferences::Density density = LinePreferences::Standard;
    bool expanded = true, signalsVisible = true, depotsVisible = true;
    QHash<QString, LinePreferences::Rule> overrides;
    QSet<QString> unfolded;
    LineFilter filter;
};
class LineTimetableModel final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    enum Field {
        NumberRange,
        Name,
        Origin,
        Destination,
        RollingStock, // 阶段 6 接入车底运用后在信息区显示
        Outside,
        Arrival,
        Departure,
        CombinedStop
    };
    enum Role {
        TrainId = Qt::UserRole,
        Occurrence,
        SignalBox,
        Depot,
        FieldType,
        StationId,
        Conflict,
        Raw,
        Dot,
        Seconds,
        Missing,
        TrackShort,
        Unfolded,
        DragPreview
    };
    struct DragPreviewCell {
        std::optional<core::ServiceTime> arrival, departure;
        std::optional<core::StopType> scheduleStopType{};
    };
    using PreviewMap = std::unordered_map<core::OccurrenceID, DragPreviewCell>;
    using MultiPreviewMap = std::unordered_map<core::TrainID, PreviewMap>;
    void setSchedulePreview(const MultiPreviewMap& overrides);
    void clearSchedulePreview();
    bool hasSchedulePreview() const { return !schedulePreview.empty(); }
    void setDragPreview(const core::TrainID&, const PreviewMap&);
    void clearDragPreview();
    bool hasDragPreview() const { return !preview.empty(); }
    struct StationSpan {
        int firstRow = -1;
        int rowCount = 1;
        int offset = 0;
    };
    StationSpan stationRowSpan(int row) const;
    bool isMetadataRow(int r) const {
        return r >= 0 && r < rowCount() && row(r).station < 0 && row(r).field != Outside;
    }
    bool stationShowsTrack(int i) const { return i >= 0 && i < int(trackFlags.size()) && trackFlags[i]; }
    bool anyStationShowsTrack() const { return showTracks; }
    struct Row {
        int station;
        Field field;
    };
    int rowCount(const QModelIndex& p = {}) const override { return p.isValid() ? 0 : int(rows.size()); }
    int columnCount(const QModelIndex& p = {}) const override {
        return p.isValid() ? 0 : int(columns.size());
    }
    QVariant data(const QModelIndex&, int role = Qt::DisplayRole) const override;
    QVariant headerData(int, Qt::Orientation, int role = Qt::DisplayRole) const override;
    void setSource(const core::ProjectDocument&, const logic::DiagramAxis&, const logic::DiagramDisplayData&,
                   const LineLayout&);
    void apply(const LineLayout&);
    QString tsv(const QModelIndexList&) const;
    const auto& stations() const { return source.stationRows; }
    const auto& trains() const { return source.timetableColumns; }
    const auto& column(int c) const { return trains()[columns[c]]; }
    Row row(int r) const { return rows[r]; }

private:
    core::TrainID previewTrain;
    PreviewMap preview;
    MultiPreviewMap schedulePreview;
    void rebuild();
    struct TrainInfo {
        QString name, range = "—", rangeTip = "—";
        std::string first, last;
    };
    using Key = std::pair<std::string, std::string>;
    std::map<Key, QString> warnings, tracks, codes;
    std::vector<bool> trackFlags;
    bool showTracks = false;
    std::map<std::string, TrainInfo> info;
    std::map<std::pair<int, int>, QString> badges;
    logic::DiagramDisplayData source;
    LineLayout layout;
    std::vector<int> columns;
    std::vector<Row> rows;
};
} // namespace railweave::gui
