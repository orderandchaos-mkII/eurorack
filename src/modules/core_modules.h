#pragma once

#include "pluginregistry.h"

namespace eurorack {

void appendMidiModules(QList<ModuleDefinition> &out);
void appendClockSeqModules(QList<ModuleDefinition> &out);
void appendSequencerModules(QList<ModuleDefinition> &out);
void appendSourceModules(QList<ModuleDefinition> &out);
void appendDrumModules(QList<ModuleDefinition> &out);
void appendFilterModules(QList<ModuleDefinition> &out);
void appendModulationModules(QList<ModuleDefinition> &out);
void appendDynamicsModules(QList<ModuleDefinition> &out);
void appendFxModules(QList<ModuleDefinition> &out);
void appendAnalyzerModules(QList<ModuleDefinition> &out);
void appendUtilityModules(QList<ModuleDefinition> &out);

} // namespace eurorack
