#include "core_modules.h"
#include "dsp.h"

namespace eurorack {

PluginManifest corePluginManifest() {
    PluginManifest manifest;
    manifest.id = QStringLiteral("core");
    manifest.name = QStringLiteral("Core Eurorack");
    manifest.version = QStringLiteral("1.0.0");
    manifest.apiVersion = kPluginApiVersion;
    manifest.patchVersion = 1;

    appendClockSeqModules(manifest.modules);
    appendSequencerModules(manifest.modules);
    appendSourceModules(manifest.modules);
    appendDrumModules(manifest.modules);
    appendFilterModules(manifest.modules);
    appendModulationModules(manifest.modules);
    appendDynamicsModules(manifest.modules);
    appendFxModules(manifest.modules);
    appendMidiModules(manifest.modules);
    appendAnalyzerModules(manifest.modules);
    appendUtilityModules(manifest.modules);

    return manifest;
}

bool registerCorePlugin(PluginRegistry &registry, QString *error) {
    return registry.registerPlugin(corePluginManifest(), error);
}

} // namespace eurorack
