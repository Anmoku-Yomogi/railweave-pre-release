#include "logic/RunTimeCalibrator.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace railweave::logic {

std::vector<SectionCalibrationEntry> RunTimeCalibrator::previewCalibration(
    const core::ProjectDocument& doc,
    const std::vector<core::TrainID>& sourceTrainIds,
    CalibrationAggregate mode) {
    std::vector<const core::Train*> targetTrains;
    if (sourceTrainIds.empty()) {
        targetTrains.reserve(doc.trains.size());
        for (const auto& [tid, tr] : doc.trains) {
            (void)tid;
            if (!tr.isTemplateOnly) {
                targetTrains.push_back(&tr);
            }
        }
    } else {
        std::unordered_set<core::TrainID> seenIds;
        seenIds.reserve(sourceTrainIds.size());
        targetTrains.reserve(sourceTrainIds.size());
        for (const auto& tid : sourceTrainIds) {
            if (!seenIds.insert(tid).second) {
                continue;
            }
            auto it = doc.trains.find(tid);
            if (it != doc.trains.end()) {
                targetTrains.push_back(&it->second);
            }
        }
    }

    std::unordered_map<core::SectionID, std::vector<int64_t>> samplesBySection;
    for (const core::Train* tr : targetTrains) {
        if (!tr || tr->route.occurrences.size() < 2 ||
            tr->route.sectionIds.size() + 1 != tr->route.occurrences.size()) {
            continue;
        }

        std::unordered_map<core::OccurrenceID, const core::ScheduleRecord*> recByOcc;
        recByOcc.reserve(tr->schedule.records.size());
        for (const auto& rec : tr->schedule.records) {
            recByOcc[rec.occurrenceId] = &rec;
        }

        const std::size_t hops = tr->route.sectionIds.size();
        for (std::size_t h = 0; h < hops; ++h) {
            const core::SectionID& secId = tr->route.sectionIds[h];
            if (!doc.railwayNetwork.getSection(secId)) {
                continue;
            }

            auto itFrom = recByOcc.find(tr->route.occurrences[h].occurrenceId);
            auto itTo = recByOcc.find(tr->route.occurrences[h + 1].occurrenceId);
            if (itFrom == recByOcc.end() || itTo == recByOcc.end()) {
                continue;
            }

            const std::optional<core::Duration> runTime =
                TimetableService::computeSectionRunTime(*itFrom->second, *itTo->second);
            if (runTime.has_value() && runTime->seconds > 0) {
                samplesBySection[secId].push_back(runTime->seconds);
            }
        }
    }

    std::vector<SectionCalibrationEntry> entries;
    entries.reserve(samplesBySection.size());
    for (auto& [secId, samples] : samplesBySection) {
        if (samples.empty()) {
            continue;
        }
        const core::Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) {
            continue;
        }

        std::sort(samples.begin(), samples.end());
        const std::size_t count = samples.size();
        const int64_t minSec = samples.front();
        const int64_t medianSec = (count % 2 == 1)
                                      ? samples[count / 2]
                                      : (samples[count / 2 - 1] +
                                         (samples[count / 2] - samples[count / 2 - 1]) / 2);
        const int64_t proposedSec =
            (mode == CalibrationAggregate::Minimum) ? minSec : medianSec;

        SectionCalibrationEntry entry;
        entry.sectionId = secId;
        entry.sectionName = sec->name.empty() ? secId : sec->name;
        entry.oldBaseRunTime = sec->baseRunTime;
        entry.proposedBaseRunTime = core::Duration{proposedSec};
        entry.sampleCount = count;
        entry.minSampleSec = minSec;
        entry.medianSampleSec = medianSec;
        entries.push_back(std::move(entry));
    }

    std::sort(entries.begin(), entries.end(),
              [](const SectionCalibrationEntry& a, const SectionCalibrationEntry& b) {
                  if (a.sectionName != b.sectionName) {
                      return a.sectionName < b.sectionName;
                  }
                  return a.sectionId < b.sectionId;
              });

    return entries;
}

}  // namespace railweave::logic
