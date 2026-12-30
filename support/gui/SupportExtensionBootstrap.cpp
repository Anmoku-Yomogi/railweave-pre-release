#include "support/gui/SupportExtensionImpl.h"

namespace {

struct SupportExtensionAutoRegistrar {
    SupportExtensionAutoRegistrar() {
        topodia::gui::registerSupportExtension(&topodia::gui::supportExtensionSingleton());
    }
};

const SupportExtensionAutoRegistrar g_supportExtensionAutoRegistrar{};

}  // namespace
