#include "support/gui/SupportExtensionImpl.h"

namespace {

struct SupportExtensionAutoRegistrar {
    SupportExtensionAutoRegistrar() {
        railweave::gui::registerSupportExtension(&railweave::gui::supportExtensionSingleton());
    }
};

const SupportExtensionAutoRegistrar g_supportExtensionAutoRegistrar{};

}  // namespace
