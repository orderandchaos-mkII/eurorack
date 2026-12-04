#include "diagnostics.h"

#include <QHash>
#include <QJsonArray>
#include <QQueue>
#include <QSet>

namespace eurorack {

namespace {

bool isMonitorOrSink(const ModuleDefinition *def) {
    if (!def)
        return false;
    if (def->role == ModuleRole::AudioOutput)
        return true;
    static const QSet<QString> kMonitors = {
        QStringLiteral("out"),
        QStringLiteral("scope"),
        QStringLiteral("spectrum"),
        QStringLiteral("spectrogram"),
        QStringLiteral("plot"),
        QStringLiteral("db"),
        QStringLiteral("rec"),
        QStringLiteral("midi-out"),
    };
    return kMonitors.contains(def->id);
}

bool isPassivePanel(const ModuleDefinition *def) {
    return def && def->id == QStringLiteral("spacer");
}

} // namespace

QVariantList DiagnosticReport::issuesToVariantList() const {
    QVariantList out;
    for (const DiagnosticIssue &issue : issues) {
        QVariantMap m;
        m.insert(QStringLiteral("code"), issue.code);
        m.insert(QStringLiteral("message"), issue.message);
        m.insert(QStringLiteral("moduleIds"), issue.moduleIds);
        out.append(m);
    }
    return out;
}

QJsonObject DiagnosticReport::toJson() const {
    QJsonObject root;
    root.insert(QStringLiteral("moduleCount"), moduleCount);
    root.insert(QStringLiteral("cableCount"), cableCount);
    QJsonArray arr;
    for (const DiagnosticIssue &issue : issues) {
        QJsonObject obj;
        obj.insert(QStringLiteral("code"), issue.code);
        obj.insert(QStringLiteral("message"), issue.message);
        QJsonArray ids;
        for (const QString &id : issue.moduleIds)
            ids.append(id);
        obj.insert(QStringLiteral("moduleIds"), ids);
        arr.append(obj);
    }
    root.insert(QStringLiteral("issues"), arr);
    return root;
}

DiagnosticReport analyseRackConnections(const RackTopology &topology,
                                        const PluginRegistry &registry) {
    DiagnosticReport report;
    report.moduleCount = static_cast<int>(topology.modules.size());
    report.cableCount = static_cast<int>(topology.cables.size());
    if (topology.modules.isEmpty())
        return report;

    QHash<QString, const ModuleDefinition *> defsById;
    QHash<QString, QSet<QString>> outgoing;
    QHash<QString, QSet<QString>> incoming;
    QHash<QString, int> outCableCount;
    QHash<QString, int> inCableCount;
    QStringList sinks;
    bool hasAudioOutput = false;

    for (const ModulePlacement &m : topology.modules) {
        const ModuleDefinition *def = registry.moduleDefinition(m.type);
        defsById.insert(m.id, def);
        if (def && def->role == ModuleRole::AudioOutput)
            hasAudioOutput = true;
        if (isMonitorOrSink(def))
            sinks.append(m.id);
    }

    for (const CableConnection &c : topology.cables) {
        outgoing[c.fromModule].insert(c.toModule);
        incoming[c.toModule].insert(c.fromModule);
        outCableCount[c.fromModule] += 1;
        inCableCount[c.toModule] += 1;
    }

    if (!hasAudioOutput) {
        report.issues.append(DiagnosticIssue{
            QStringLiteral("no-audio-output"),
            QStringLiteral("No OUT module in rack; sound cannot reach speakers."),
            {}
        });
    }

    // Reverse BFS from all audio outputs and monitors to find every module that reaches a sink.
    QSet<QString> reachesSink;
    QQueue<QString> q;
    for (const QString &sinkId : sinks) {
        reachesSink.insert(sinkId);
        q.enqueue(sinkId);
    }
    while (!q.isEmpty()) {
        const QString cur = q.dequeue();
        for (const QString &pred : incoming.value(cur)) {
            if (!reachesSink.contains(pred)) {
                reachesSink.insert(pred);
                q.enqueue(pred);
            }
        }
    }

    for (const ModulePlacement &m : topology.modules) {
        const ModuleDefinition *def = defsById.value(m.id, nullptr);
        if (!def || isPassivePanel(def))
            continue;

        const int inCount = inCableCount.value(m.id, 0);
        const int outCount = outCableCount.value(m.id, 0);

        if (def->role == ModuleRole::AudioOutput) {
            if (inCount == 0) {
                report.issues.append(DiagnosticIssue{
                    QStringLiteral("unconnected-audio-output"),
                    QStringLiteral("OUT has no audio cables connected to L or R."),
                    {m.id}
                });
            }
            continue;
        }

        if (inCount == 0 && outCount == 0) {
            report.issues.append(DiagnosticIssue{
                QStringLiteral("unconnected-module"),
                QStringLiteral("%1 has no cables connected.").arg(def->name),
                {m.id}
            });
            continue;
        }

        if (!def->ui.outputs.isEmpty() && outCount == 0 && !isMonitorOrSink(def)) {
            report.issues.append(DiagnosticIssue{
                QStringLiteral("unused-outputs"),
                QStringLiteral("%1 has no outputs patched.").arg(def->name),
                {m.id}
            });
            continue;
        }

        if (hasAudioOutput && !reachesSink.contains(m.id)) {
            report.issues.append(DiagnosticIssue{
                QStringLiteral("dead-branch"),
                QStringLiteral("%1 does not connect to OUT or a monitor.").arg(def->name),
                {m.id}
            });
        }
    }

    return report;
}

} // namespace eurorack
