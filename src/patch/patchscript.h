#pragma once

#include <QString>
#include <QStringList>

#include "dsp.h"

namespace eurorack {

constexpr int kMaxHpPerRow = 84;
constexpr int kMaxRackRows = 16;

struct PatchScriptResult {
    bool ok = false;
    RackTopology topology;
    QString error;
    QStringList warnings;
    QStringList processOrder;
    QStringList feedbackRoutes;
};

// Formats a RackTopology into canonical eurorack-js Patch Script source code
// (`patch().module(...).connect(...)`), omitting default parameter values so
// patches round-trip cleanly with the browser version of eurorack-js.
QString formatPatchScript(const RackTopology &topology, const PluginRegistry &registry);

// Evaluates eurorack-js Patch Script JavaScript source in an isolated QJSEngine
// exposing only the `patch()` builder DSL, validates every module/parameter/cable
// against `registry`, and compiles the signal graph for diagnostics.
PatchScriptResult evaluatePatchScript(const QString &source, const PluginRegistry &registry);

} // namespace eurorack
