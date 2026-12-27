#pragma once

#include "logic/StationYardTemplates.h"

namespace railweave::logic {

const std::vector<StationYardTemplate>& builtInSupportStationYardTemplates();

StationYardTemplate extractStationYardTemplateFromStation(
    const core::Station& station, const std::string& id, const std::string& name,
    const std::string& category, const std::string& description, StationYardTemplateTargetKind targetKind);

std::string serializeCustomYardTemplatesJson(const std::vector<StationYardTemplate>& templates);
core::OperationResult<std::vector<StationYardTemplate>> parseCustomYardTemplatesJson(const std::string& jsonText);

}  // namespace railweave::logic
