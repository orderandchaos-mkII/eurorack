#pragma once

#include "dsp.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantList>

namespace eurorack {

struct DiagnosticIssue {
    QString code;
    QString message;
    QStringList moduleIds;
};

struct DiagnosticReport {
    int moduleCount = 0;
    int cableCount = 0;
    QList<DiagnosticIssue> issues;

    QVariantList issuesToVariantList() const;
    QJsonObject toJson() const;
};

// Static rack wiring analyzer matching eurorack-js/src/js/rack/diagnostics.js.
// Pure graph inspection (no audio mutation): checks unconnected modules, dead branches,
// unused outputs, and missing/unwired audio output sinks.
DiagnosticReport analyseRackConnections(const RackTopology &topology,
                                        const PluginRegistry &registry);

} // namespace eurorack
