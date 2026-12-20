#include "gui/SupportExtension.h"

namespace railweave::gui {

namespace {

SupportExtension* g_activeSupportExtension = nullptr;

}  // namespace

SupportExtension* activeSupportExtension() {
    return g_activeSupportExtension;
}

void registerSupportExtension(SupportExtension* extension) {
    g_activeSupportExtension = extension;
}

bool isSupportEditionEnabled() {
    return g_activeSupportExtension != nullptr;
}

bool isTemplateTrainManualUiEnabled() {
    return g_activeSupportExtension != nullptr &&
           g_activeSupportExtension->enableTemplateTrainManualUi();
}

}  // namespace railweave::gui
