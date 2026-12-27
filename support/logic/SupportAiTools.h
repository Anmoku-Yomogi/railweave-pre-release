#pragma once

#include "app/AiBridgeService.h"

namespace railweave::logic {

struct SupportAiToolDeps {
    std::function<std::vector<StationYardTemplate>()> extraYardTemplates;
    std::function<app::DoubleTrackHandedness()> doubleTrackHandedness;
};

app::AiExternalToolProvider createSupportAiToolProvider(SupportAiToolDeps deps = {});

}  // namespace railweave::logic
