#include "mcpserver.h"

#include "backend.h"
#include "patchscript.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QPointer>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>

namespace {

constexpr const char *kMcpProtocolVersion = "2024-11-05";
constexpr int kMaxRetainedDrafts = 4;
constexpr int kMaxPerformanceControls = 16;

QJsonObject schemaObj(const QJsonObject &props, const QStringList &required = {}) {
    QJsonObject obj;
    obj.insert(QStringLiteral("type"), QStringLiteral("object"));
    obj.insert(QStringLiteral("properties"), props);
    if (!required.isEmpty()) {
        QJsonArray req;
        for (const QString &r : required)
            req.append(r);
        obj.insert(QStringLiteral("required"), req);
    }
    return obj;
}

QJsonObject makeTool(const QString &name, const QString &description, const QJsonObject &inputSchema) {
    QJsonObject t;
    t.insert(QStringLiteral("name"), name);
    t.insert(QStringLiteral("description"), description);
    t.insert(QStringLiteral("inputSchema"), inputSchema);
    return t;
}

} // namespace

QString McpServer::defaultSocketPath() {
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtimeDir.isEmpty())
        return QDir(runtimeDir).filePath(QStringLiteral("eurorack.sock"));
    return QDir::temp().filePath(QStringLiteral("eurorack-mcp.sock"));
}

McpServer::McpServer(Backend *backend, const QString &socketPath, QObject *parent)
    : QObject(parent),
      m_backend(backend),
      m_socketPath(socketPath.isEmpty() ? defaultSocketPath() : socketPath) {
    connect(&m_server, &QLocalServer::newConnection, this, &McpServer::acceptClient);

    m_perfTimer.setInterval(16); // ~60 Hz smooth parameter sweeps
    connect(&m_perfTimer, &QTimer::timeout, this, &McpServer::tickPerformance);

    m_captionClearTimer.setSingleShot(true);
    connect(&m_captionClearTimer, &QTimer::timeout, this, [this] {
        if (m_backend)
            m_backend->clearAgentPresentation();
    });
}

McpServer::~McpServer() {
    stopListening();
}

bool McpServer::startListening() {
    if (m_server.isListening())
        return true;
    QLocalServer::removeServer(m_socketPath);
    return m_server.listen(m_socketPath);
}

void McpServer::stopListening() {
    if (m_server.isListening())
        m_server.close();
    QLocalServer::removeServer(m_socketPath);
}

void McpServer::acceptClient() {
    while (QLocalSocket *sock = m_server.nextPendingConnection()) {
        auto buf = std::make_shared<QByteArray>();
        QPointer<QLocalSocket> safeSock(sock);
        connect(sock, &QLocalSocket::readyRead, this, [this, safeSock, buf] {
            if (!safeSock)
                return;
            buf->append(safeSock->readAll());
            while (safeSock) {
                const qsizetype nl = buf->indexOf('\n');
                if (nl < 0)
                    break;
                const QByteArray line = buf->left(nl).trimmed();
                buf->remove(0, nl + 1);
                if (line.isEmpty())
                    continue;
                QJsonParseError err;
                const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
                QJsonObject response;
                if (err.error != QJsonParseError::NoError || !doc.isObject()) {
                    response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
                    response.insert(QStringLiteral("id"), QJsonValue::Null);
                    QJsonObject e;
                    e.insert(QStringLiteral("code"), -32700);
                    e.insert(QStringLiteral("message"), QStringLiteral("Parse error"));
                    response.insert(QStringLiteral("error"), e);
                } else {
                    response = handleJsonRpc(doc.object());
                }
                if (!response.isEmpty() && safeSock && safeSock->state() == QLocalSocket::ConnectedState) {
                    safeSock->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + "\n");
                    safeSock->flush();
                }
            }
        });
        connect(sock, &QLocalSocket::disconnected, sock, [safeSock] {
            if (safeSock)
                safeSock->deleteLater();
        });
    }
}

QJsonArray McpServer::toolSchemas() const {
    QJsonArray tools;
    tools.append(makeTool(
        QStringLiteral("get_rack"),
        QStringLiteral("Read the current Eurorack v3 patch, equivalent Patch Script JS, rack revision, audioRunning, playbackHealth (sampleRate, backend, DSP load %, xruns), rows HP space, and static wiring diagnostics."),
        schemaObj({})));

    QJsonObject descProps;
    descProps.insert(QStringLiteral("types"), QJsonObject{
        {QStringLiteral("type"), QStringLiteral("array")},
        {QStringLiteral("items"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}
    });
    tools.append(makeTool(
        QStringLiteral("describe_modules"),
        QStringLiteral("List all registered module summaries, or return exact parameter and voltage port contracts for 1-12 module types."),
        schemaObj(descProps)));

    QJsonObject valProps;
    valProps.insert(QStringLiteral("source"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    valProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    tools.append(makeTool(
        QStringLiteral("validate_script"),
        QStringLiteral("Validate eurorack-js Patch Script without mutating the rack; returns diagnostics and a retained draftId for apply_draft."),
        schemaObj(valProps, {QStringLiteral("source"), QStringLiteral("expectedRevision")})));

    QJsonObject applyProps;
    applyProps.insert(QStringLiteral("draftId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    applyProps.insert(QStringLiteral("discardUnsavedChanges"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}});
    tools.append(makeTool(
        QStringLiteral("apply_draft"),
        QStringLiteral("Atomically apply a validated draftId from validate_script to the live rack."),
        schemaObj(applyProps, {QStringLiteral("draftId")})));

    QJsonObject mapProps;
    mapProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    mapProps.insert(QStringLiteral("channel"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    mapProps.insert(QStringLiteral("cc"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    mapProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    mapProps.insert(QStringLiteral("paramId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("map_midi_cc"),
        QStringLiteral("Bind MIDI channel (1-16) and CC (0-127) to a live module parameter."),
        schemaObj(mapProps, {QStringLiteral("expectedRevision"), QStringLiteral("channel"),
                             QStringLiteral("cc"), QStringLiteral("moduleId"), QStringLiteral("paramId")})));

    QJsonObject perfProps;
    perfProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    perfProps.insert(QStringLiteral("caption"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    perfProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    perfProps.insert(QStringLiteral("controls"), QJsonObject{{QStringLiteral("type"), QStringLiteral("array")}});
    tools.append(makeTool(
        QStringLiteral("perform_controls"),
        QStringLiteral("Move up to 16 panel controls or virtual MIDI CCs simultaneously with durationSeconds (0-30) and easing (linear, ease-in, ease-out, ease-in-out)."),
        schemaObj(perfProps, {QStringLiteral("expectedRevision"), QStringLiteral("controls")})));

    tools.append(makeTool(
        QStringLiteral("debug_rack"),
        QStringLiteral("Run static wiring checks: unconnected modules, unused outputs, dead branches, and missing OUT."),
        schemaObj({})));

    QJsonObject measProps;
    measProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    measProps.insert(QStringLiteral("durationSeconds"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
    tools.append(makeTool(
        QStringLiteral("measure_audio"),
        QStringLiteral("Measure 0.5-10 seconds of stereo output with native C++ DSP analyzer (peak, RMS, LUFS, DC, stereo width, FFT centroid/rolloff/bands)."),
        schemaObj(measProps, {QStringLiteral("expectedRevision")})));

    QJsonObject presProps;
    presProps.insert(QStringLiteral("caption"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    presProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    presProps.insert(QStringLiteral("holdSeconds"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
    tools.append(makeTool(
        QStringLiteral("present_step"),
        QStringLiteral("Show a short walkthrough caption over the live rack and optionally highlight a module."),
        schemaObj(presProps, {QStringLiteral("caption")})));

    QJsonObject gvProps;
    gvProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    gvProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    gvProps.insert(QStringLiteral("track"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    gvProps.insert(QStringLiteral("step"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    gvProps.insert(QStringLiteral("velocity"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
    tools.append(makeTool(
        QStringLiteral("edit_gate_velocity"),
        QStringLiteral("Set per-step velocity (0-10V) on a gate-seq track (A-D) and step (1-64)."),
        schemaObj(gvProps, {QStringLiteral("expectedRevision"), QStringLiteral("moduleId"),
                            QStringLiteral("track"), QStringLiteral("step"), QStringLiteral("velocity")})));

    QJsonObject spProps;
    spProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    spProps.insert(QStringLiteral("action"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    spProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    spProps.insert(QStringLiteral("row"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    spProps.insert(QStringLiteral("hp"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    spProps.insert(QStringLiteral("style"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("edit_spacer"),
        QStringLiteral("Add, resize (hp 1-84 or 0/'fill'), restyle (contour/grid/flat), or remove a spacer panel."),
        schemaObj(spProps, {QStringLiteral("expectedRevision"), QStringLiteral("action")})));

    return tools;
}

QJsonObject McpServer::handleJsonRpc(const QJsonObject &request) {
    const QString method = request.value(QStringLiteral("method")).toString();
    const bool hasId = request.contains(QStringLiteral("id"));
    const QJsonValue idVal = request.value(QStringLiteral("id"));

    // Notifications (no id) require no response.
    if (!hasId || method.startsWith(QStringLiteral("notifications/")))
        return {};

    QJsonObject resp;
    resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    resp.insert(QStringLiteral("id"), idVal);

    if (method == QStringLiteral("initialize")) {
        QJsonObject result;
        result.insert(QStringLiteral("protocolVersion"), QLatin1String(kMcpProtocolVersion));
        result.insert(QStringLiteral("serverInfo"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("eurorack")},
            {QStringLiteral("version"), QStringLiteral("0.1.0")}
        });
        result.insert(QStringLiteral("capabilities"), QJsonObject{
            {QStringLiteral("tools"), QJsonObject{}}
        });
        resp.insert(QStringLiteral("result"), result);
        return resp;
    }

    if (method == QStringLiteral("ping")) {
        resp.insert(QStringLiteral("result"), QJsonObject{});
        return resp;
    }

    if (method == QStringLiteral("tools/list")) {
        resp.insert(QStringLiteral("result"), QJsonObject{{QStringLiteral("tools"), toolSchemas()}});
        return resp;
    }

    if (method == QStringLiteral("tools/call")) {
        const QJsonObject params = request.value(QStringLiteral("params")).toObject();
        const QString toolName = params.value(QStringLiteral("name")).toString();
        const QJsonObject args = params.value(QStringLiteral("arguments")).toObject();
        QElapsedTimer timer;
        timer.start();
        bool isError = false;
        const QJsonObject payload = callTool(toolName, args, &isError);
        const int elapsedMs = static_cast<int>(timer.elapsed());
        if (m_backend) {
            m_backend->recordAgentActivity(
                toolName,
                isError ? QStringLiteral("error") : QStringLiteral("ok"),
                payload.toVariantMap(),
                elapsedMs);
        }
        QJsonArray content;
        content.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("text")},
            {QStringLiteral("text"), QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact))}
        });
        QJsonObject result;
        result.insert(QStringLiteral("content"), content);
        result.insert(QStringLiteral("structuredContent"), payload);
        if (isError)
            result.insert(QStringLiteral("isError"), true);
        resp.insert(QStringLiteral("result"), result);
        return resp;
    }

    QJsonObject errObj;
    errObj.insert(QStringLiteral("code"), -32601);
    errObj.insert(QStringLiteral("message"), QStringLiteral("Method not found: %1").arg(method));
    resp.insert(QStringLiteral("error"), errObj);
    return resp;
}

QJsonObject McpServer::errorPayload(const QString &code, const QString &message) {
    return QJsonObject{
        {QStringLiteral("error"), code},
        {QStringLiteral("message"), message}
    };
}

QJsonObject McpServer::callTool(const QString &name, const QJsonObject &args, bool *isError) {
    if (!m_backend) {
        *isError = true;
        return errorPayload(QStringLiteral("unavailable"), QStringLiteral("Rack backend is not available."));
    }
    if (name == QStringLiteral("get_rack"))
        return toolGetRack();
    if (name == QStringLiteral("describe_modules"))
        return toolDescribeModules(args, isError);
    if (name == QStringLiteral("validate_script"))
        return toolValidateScript(args, isError);
    if (name == QStringLiteral("apply_draft"))
        return toolApplyDraft(args, isError);
    if (name == QStringLiteral("map_midi_cc"))
        return toolMapMidiCc(args, isError);
    if (name == QStringLiteral("perform_controls"))
        return toolPerformControls(args, isError);
    if (name == QStringLiteral("debug_rack"))
        return toolDebugRack();
    if (name == QStringLiteral("measure_audio"))
        return toolMeasureAudio(args, isError);
    if (name == QStringLiteral("present_step"))
        return toolPresentStep(args, isError);
    if (name == QStringLiteral("edit_gate_velocity"))
        return toolEditGateVelocity(args, isError);
    if (name == QStringLiteral("edit_spacer"))
        return toolEditSpacer(args, isError);

    *isError = true;
    return errorPayload(QStringLiteral("unknown-tool"), QStringLiteral("Unknown tool: %1").arg(name));
}

QJsonObject McpServer::toolGetRack() {
    QJsonObject out;
    out.insert(QStringLiteral("revision"), m_backend->rackRevision());
    out.insert(QStringLiteral("patchName"), m_backend->patchName());
    out.insert(QStringLiteral("hasUnsavedChanges"), m_backend->dirty());
    out.insert(QStringLiteral("audioRunning"), m_backend->playing());
    out.insert(QStringLiteral("playbackHealth"), QJsonObject{
        {QStringLiteral("sampleRate"), m_backend->sampleRate()},
        {QStringLiteral("audioBackend"), m_backend->audioBackendName()},
        {QStringLiteral("renderLoadPercent"), m_backend->renderLoadPercent()},
        {QStringLiteral("xrunCount"), m_backend->xrunCount()}
    });
    out.insert(QStringLiteral("patch"), QJsonDocument::fromJson(m_backend->serializePatchJson()).object());
    out.insert(QStringLiteral("patchScript"), m_backend->patchCode());

    QJsonArray rows;
    for (int r = 1; r <= m_backend->rowCount(); ++r) {
        const int used = m_backend->rowUsedHp(r);
        rows.append(QJsonObject{
            {QStringLiteral("row"), r},
            {QStringLiteral("usedHP"), used},
            {QStringLiteral("freeHP"), std::max(0, eurorack::kMaxHpPerRow - used)}
        });
    }
    out.insert(QStringLiteral("rows"), rows);
    out.insert(QStringLiteral("diagnostics"), m_backend->diagnosticReport().toJson());
    return out;
}

QJsonObject McpServer::toolDescribeModules(const QJsonObject &args, bool *isError) {
    const eurorack::PluginRegistry &reg = m_backend->pluginRegistry();
    QJsonArray modulesArr;

    if (!args.contains(QStringLiteral("types"))) {
        for (const eurorack::ModuleDefinition *def : reg.allModuleDefinitions()) {
            modulesArr.append(QJsonObject{
                {QStringLiteral("id"), def->id},
                {QStringLiteral("name"), def->name},
                {QStringLiteral("category"), def->category},
                {QStringLiteral("hp"), def->hp},
                {QStringLiteral("pluginId"), reg.pluginForModule(def->id)}
            });
        }
        return QJsonObject{{QStringLiteral("modules"), modulesArr}};
    }

    const QJsonArray types = args.value(QStringLiteral("types")).toArray();
    if (types.isEmpty() || types.size() > 12) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("Provide 1-12 module types."));
    }

    for (const QJsonValue &v : types) {
        const QString typeId = v.toString();
        const eurorack::ModuleDefinition *def = reg.moduleDefinition(typeId);
        if (!def) {
            *isError = true;
            return errorPayload(QStringLiteral("unknown-module"), QStringLiteral("Unknown module type: %1").arg(typeId));
        }
        QJsonArray inputs, outputs, params;
        for (const eurorack::PortDef &raw : def->ui.inputs) {
            const eurorack::PortDef p = eurorack::PluginRegistry::normalizePort(raw, true);
            inputs.append(QJsonObject{
                {QStringLiteral("port"), p.port},
                {QStringLiteral("label"), p.label},
                {QStringLiteral("signal"), eurorack::signalTypeName(p.signal)},
                {QStringLiteral("minVoltage"), p.minVoltage},
                {QStringLiteral("maxVoltage"), p.maxVoltage},
                {QStringLiteral("normalVoltage"), p.normalVoltage}
            });
        }
        for (const eurorack::PortDef &raw : def->ui.outputs) {
            const eurorack::PortDef p = eurorack::PluginRegistry::normalizePort(raw, false);
            outputs.append(QJsonObject{
                {QStringLiteral("port"), p.port},
                {QStringLiteral("label"), p.label},
                {QStringLiteral("signal"), eurorack::signalTypeName(p.signal)},
                {QStringLiteral("minVoltage"), p.minVoltage},
                {QStringLiteral("maxVoltage"), p.maxVoltage}
            });
        }
        auto appendCtrls = [&](const QList<eurorack::ControlDef> &list, const QString &kind) {
            for (const eurorack::ControlDef &c : list) {
                params.append(QJsonObject{
                    {QStringLiteral("param"), c.param},
                    {QStringLiteral("label"), c.label},
                    {QStringLiteral("kind"), kind},
                    {QStringLiteral("min"), c.min},
                    {QStringLiteral("max"), c.max},
                    {QStringLiteral("default"), c.defaultValue},
                    {QStringLiteral("step"), c.step}
                });
            }
        };
        appendCtrls(def->ui.knobs, QStringLiteral("knob"));
        appendCtrls(def->ui.switches, QStringLiteral("switch"));
        appendCtrls(def->ui.buttons, QStringLiteral("button"));

        modulesArr.append(QJsonObject{
            {QStringLiteral("id"), def->id},
            {QStringLiteral("name"), def->name},
            {QStringLiteral("category"), def->category},
            {QStringLiteral("hp"), def->hp},
            {QStringLiteral("role"), def->role == eurorack::ModuleRole::AudioOutput ? QStringLiteral("audio-output") : QStringLiteral("normal")},
            {QStringLiteral("inputs"), inputs},
            {QStringLiteral("outputs"), outputs},
            {QStringLiteral("parameters"), params}
        });
    }
    return QJsonObject{{QStringLiteral("modules"), modulesArr}};
}

QJsonObject McpServer::toolValidateScript(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    const QString source = args.value(QStringLiteral("source")).toString();
    if (expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"),
                            QStringLiteral("Rack revision is %1, expected %2. Read get_rack again.")
                                .arg(m_backend->rackRevision())
                                .arg(expectedRev));
    }
    const eurorack::PatchScriptResult res = eurorack::evaluatePatchScript(source, m_backend->pluginRegistry());
    if (!res.ok) {
        *isError = true;
        return errorPayload(QStringLiteral("validation-failed"), res.error);
    }

    RetainedDraft draft;
    draft.draftId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    draft.source = source;
    draft.topology = res.topology;
    draft.baseRevision = m_backend->rackRevision();
    draft.createdMs = QDateTime::currentMSecsSinceEpoch();
    m_drafts.prepend(draft);
    while (m_drafts.size() > kMaxRetainedDrafts)
        m_drafts.removeLast();

    const eurorack::DiagnosticReport diag =
        eurorack::analyseRackConnections(res.topology, m_backend->pluginRegistry());

    return QJsonObject{
        {QStringLiteral("valid"), true},
        {QStringLiteral("draftId"), draft.draftId},
        {QStringLiteral("moduleCount"), static_cast<int>(res.topology.modules.size())},
        {QStringLiteral("cableCount"), static_cast<int>(res.topology.cables.size())},
        {QStringLiteral("diagnostics"), diag.toJson()}
    };
}

QJsonObject McpServer::toolApplyDraft(const QJsonObject &args, bool *isError) {
    const QString draftId = args.value(QStringLiteral("draftId")).toString();
    const bool discard = args.value(QStringLiteral("discardUnsavedChanges")).toBool(false);
    int idx = -1;
    for (int i = 0; i < m_drafts.size(); ++i) {
        if (m_drafts[i].draftId == draftId) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        *isError = true;
        return errorPayload(QStringLiteral("unknown-draft"), QStringLiteral("Draft not found or expired."));
    }
    const RetainedDraft draft = m_drafts[idx];
    if (draft.baseRevision != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"), QStringLiteral("The rack changed since validation; revalidate first."));
    }
    if (m_backend->dirty() && !discard) {
        *isError = true;
        return errorPayload(QStringLiteral("unsaved-changes"), QStringLiteral("Rack has unsaved changes; pass discardUnsavedChanges: true to replace them."));
    }
    if (!m_backend->applyPatchScript(draft.source)) {
        *isError = true;
        return errorPayload(QStringLiteral("apply-failed"), m_backend->scriptDiagnostics());
    }
    m_drafts.removeAt(idx);
    return QJsonObject{
        {QStringLiteral("applied"), true},
        {QStringLiteral("revision"), m_backend->rackRevision()},
        {QStringLiteral("moduleCount"), m_backend->moduleCount()},
        {QStringLiteral("cableCount"), m_backend->cableCount()}
    };
}

QJsonObject McpServer::toolMapMidiCc(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"), QStringLiteral("Rack revision mismatch."));
    }
    const int channel = args.value(QStringLiteral("channel")).toInt(-1);
    const int cc = args.value(QStringLiteral("cc")).toInt(-1);
    const QString modId = args.value(QStringLiteral("moduleId")).toString();
    const QString paramId = args.value(QStringLiteral("paramId")).toString();
    if (channel < 1 || channel > 16 || cc < 0 || cc > 127 || modId.isEmpty() || paramId.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("Use channel 1-16, cc 0-127, and valid moduleId/paramId."));
    }
    m_backend->setMidiLearnActive(true);
    m_backend->setMidiLearnTarget(modId + QLatin1Char('.') + paramId);
    m_backend->midiService().injectControlChange(channel - 1, cc, 64);
    return QJsonObject{
        {QStringLiteral("key"), QStringLiteral("%1:%2").arg(channel - 1).arg(cc)},
        {QStringLiteral("moduleId"), modId},
        {QStringLiteral("paramId"), paramId},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

double McpServer::applyEasing(double t, const QString &easing) {
    const double u = std::clamp(t, 0.0, 1.0);
    if (easing == QStringLiteral("ease-in"))
        return u * u;
    if (easing == QStringLiteral("ease-out"))
        return u * (2.0 - u);
    if (easing == QStringLiteral("ease-in-out"))
        return u < 0.5 ? (2.0 * u * u) : (1.0 - 2.0 * (1.0 - u) * (1.0 - u));
    return u;
}

QJsonObject McpServer::toolPerformControls(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"), QStringLiteral("Rack revision mismatch."));
    }
    const QJsonArray ctrls = args.value(QStringLiteral("controls")).toArray();
    if (ctrls.isEmpty() || ctrls.size() > kMaxPerformanceControls) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("Provide 1-16 control moves."));
    }

    const QString caption = args.value(QStringLiteral("caption")).toString().trimmed();
    const QString focusMod = args.value(QStringLiteral("moduleId")).toString().trimmed();
    if (!caption.isEmpty() || !focusMod.isEmpty())
        m_backend->setAgentPresentation(caption, focusMod);

    std::vector<ControlSweep> sweeps;
    double maxDurationMs = 0.0;
    const QVariantMap allParams = m_backend->moduleParams();

    for (const QJsonValue &v : ctrls) {
        const QJsonObject c = v.toObject();
        const double durSec = std::clamp(c.value(QStringLiteral("durationSeconds")).toDouble(0.0), 0.0, 30.0);
        const QString easing = c.value(QStringLiteral("easing")).toString(QStringLiteral("linear"));

        ControlSweep sw;
        sw.durationMs = durSec * 1000.0;
        sw.easing = easing;

        if (c.contains(QStringLiteral("channel")) && c.contains(QStringLiteral("cc"))) {
            sw.isMidiCc = true;
            sw.midiChannel = std::clamp(c.value(QStringLiteral("channel")).toInt(1) - 1, 0, 15);
            sw.midiCc = std::clamp(c.value(QStringLiteral("cc")).toInt(0), 0, 127);
            sw.fromVal = static_cast<double>(m_backend->midiService().ccValue(sw.midiChannel, sw.midiCc));
            sw.toVal = std::clamp(c.value(QStringLiteral("value")).toDouble(0.0), 0.0, 127.0);
            if (sw.durationMs <= 1.0) {
                m_backend->midiService().injectControlChange(sw.midiChannel, sw.midiCc,
                                                             static_cast<int>(std::round(sw.toVal)));
                continue;
            }
        } else {
            sw.moduleId = c.value(QStringLiteral("moduleId")).toString();
            sw.paramId = c.value(QStringLiteral("paramId")).toString();
            sw.toVal = c.value(QStringLiteral("value")).toDouble(0.0);
            if (!allParams.contains(sw.moduleId)) {
                *isError = true;
                return errorPayload(QStringLiteral("unknown-module"),
                                    QStringLiteral("Module \"%1\" not found.").arg(sw.moduleId));
            }
            sw.fromVal = allParams.value(sw.moduleId).toMap().value(sw.paramId, 0.0).toDouble();
            if (sw.durationMs <= 1.0) {
                if (!m_backend->setModuleParam(sw.moduleId, sw.paramId, sw.toVal, true)) {
                    *isError = true;
                    return errorPayload(QStringLiteral("invalid-input"), m_backend->errorMessage());
                }
                continue;
            }
        }

        maxDurationMs = std::max(maxDurationMs, sw.durationMs);
        sweeps.push_back(sw);
    }

    if (!sweeps.empty()) {
        m_activeSweeps = std::move(sweeps);
        m_perfStartedMs = QDateTime::currentMSecsSinceEpoch();
        m_perfMaxDurationMs = maxDurationMs;
        m_perfTimer.start();
    } else if (!caption.isEmpty()) {
        m_captionClearTimer.start(3000);
    }

    return QJsonObject{
        {QStringLiteral("scheduled"), static_cast<int>(ctrls.size())},
        {QStringLiteral("durationSeconds"), maxDurationMs / 1000.0},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

void McpServer::tickPerformance() {
    if (!m_backend || m_activeSweeps.empty()) {
        m_perfTimer.stop();
        return;
    }
    const double elapsed = static_cast<double>(QDateTime::currentMSecsSinceEpoch() - m_perfStartedMs);
    bool allDone = true;
    for (const ControlSweep &sw : m_activeSweeps) {
        const double rawT = sw.durationMs > 0.0 ? std::clamp(elapsed / sw.durationMs, 0.0, 1.0) : 1.0;
        if (rawT < 1.0)
            allDone = false;
        const double eased = applyEasing(rawT, sw.easing);
        const double val = sw.fromVal + (sw.toVal - sw.fromVal) * eased;
        if (sw.isMidiCc) {
            m_backend->midiService().injectControlChange(sw.midiChannel, sw.midiCc,
                                                         static_cast<int>(std::round(val)));
        } else {
            m_backend->setModuleParam(sw.moduleId, sw.paramId, val, false);
        }
    }
    if (allDone) {
        m_activeSweeps.clear();
        m_perfTimer.stop();
        m_backend->commitHistory();
        m_captionClearTimer.start(1500);
    }
}

QJsonObject McpServer::toolDebugRack() {
    QJsonObject out = m_backend->diagnosticReport().toJson();
    out.insert(QStringLiteral("revision"), m_backend->rackRevision());
    return out;
}

QJsonObject McpServer::toolMeasureAudio(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"), QStringLiteral("Rack revision mismatch."));
    }
    const double dur = std::clamp(args.value(QStringLiteral("durationSeconds")).toDouble(2.0), 0.5, 10.0);
    const QVariantMap rep = m_backend->analyzeOfflineAudio(dur);
    QJsonObject out;
    out.insert(QStringLiteral("revision"), m_backend->rackRevision());
    out.insert(QStringLiteral("report"), QJsonObject::fromVariantMap(rep));
    out.insert(QStringLiteral("playbackHealth"), QJsonObject{
        {QStringLiteral("sampleRate"), m_backend->sampleRate()},
        {QStringLiteral("audioBackend"), m_backend->audioBackendName()},
        {QStringLiteral("renderLoadPercent"), m_backend->renderLoadPercent()},
        {QStringLiteral("xrunCount"), m_backend->xrunCount()}
    });
    return out;
}

QJsonObject McpServer::toolPresentStep(const QJsonObject &args, bool *isError) {
    const QString caption = args.value(QStringLiteral("caption")).toString().trimmed();
    if (caption.isEmpty() || caption.size() > 240) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("Provide a caption of 1-240 characters."));
    }
    const QString modId = args.value(QStringLiteral("moduleId")).toString().trimmed();
    const double holdSec = std::clamp(args.value(QStringLiteral("holdSeconds")).toDouble(5.0), 0.5, 30.0);
    m_backend->setAgentPresentation(caption, modId);
    if (!modId.isEmpty())
        m_backend->selectModule(modId, false, false);
    m_captionClearTimer.start(static_cast<int>(std::round(holdSec * 1000.0)));
    return QJsonObject{
        {QStringLiteral("caption"), caption},
        {QStringLiteral("moduleId"), modId},
        {QStringLiteral("holdSeconds"), holdSec}
    };
}

QJsonObject McpServer::toolEditGateVelocity(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev >= 0 && expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("revision_mismatch"),
                            QStringLiteral("Expected revision %1, current revision is %2.")
                                .arg(expectedRev).arg(m_backend->rackRevision()));
    }
    const QString modId = args.value(QStringLiteral("moduleId")).toString();
    const QString trackStr = args.value(QStringLiteral("track")).toString().trimmed().toUpper();
    int trackIdx = -1;
    if (trackStr == QStringLiteral("A") || trackStr == QStringLiteral("0")) trackIdx = 0;
    else if (trackStr == QStringLiteral("B") || trackStr == QStringLiteral("1")) trackIdx = 1;
    else if (trackStr == QStringLiteral("C") || trackStr == QStringLiteral("2")) trackIdx = 2;
    else if (trackStr == QStringLiteral("D") || trackStr == QStringLiteral("3")) trackIdx = 3;
    const int stepOneBased = args.value(QStringLiteral("step")).toInt(0);
    const double velocity = args.value(QStringLiteral("velocity")).toDouble(-1.0);
    if (trackIdx < 0 || stepOneBased < 1 || stepOneBased > 64 || velocity < 0.0 || velocity > 10.0) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid_arguments"),
                            QStringLiteral("track must be A-D, step 1-64, velocity 0-10."));
    }
    if (!m_backend->editGateVelocity(modId, trackIdx, stepOneBased - 1, velocity)) {
        *isError = true;
        return errorPayload(QStringLiteral("not_found"),
                            QStringLiteral("Module \"%1\" is not an active gate-seq module.").arg(modId));
    }
    return QJsonObject{
        {QStringLiteral("moduleId"), modId},
        {QStringLiteral("track"), trackStr},
        {QStringLiteral("step"), stepOneBased},
        {QStringLiteral("velocity"), velocity},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolEditSpacer(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev >= 0 && expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("revision_mismatch"),
                            QStringLiteral("Expected revision %1, current revision is %2.")
                                .arg(expectedRev).arg(m_backend->rackRevision()));
    }
    const QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
    const QString modId = args.value(QStringLiteral("moduleId")).toString();
    const int row = args.value(QStringLiteral("row")).toInt(1);
    int hp = 4;
    const QJsonValue hpVal = args.value(QStringLiteral("hp"));
    if (hpVal.isString() && hpVal.toString().compare(QStringLiteral("fill"), Qt::CaseInsensitive) == 0)
        hp = 0;
    else if (hpVal.isDouble())
        hp = hpVal.toInt(4);

    int style = -1;
    const QJsonValue styleVal = args.value(QStringLiteral("style"));
    if (styleVal.isString()) {
        const QString s = styleVal.toString().trimmed().toLower();
        if (s == QStringLiteral("contour")) style = 0;
        else if (s == QStringLiteral("orbit")) style = 1;
        else if (s == QStringLiteral("weave") || s == QStringLiteral("grid")) style = 2;
        else if (s == QStringLiteral("dunes") || s == QStringLiteral("flat")) style = 3;
        else if (s == QStringLiteral("prism")) style = 4;
        else if (s == QStringLiteral("pulse")) style = 5;
    } else if (styleVal.isDouble()) {
        style = styleVal.toInt(-1);
    }

    const QVariantMap res = m_backend->editSpacer(action, modId, row, hp, style);
    if (res.contains(QStringLiteral("error"))) {
        *isError = true;
        return errorPayload(QStringLiteral("spacer_error"), res.value(QStringLiteral("error")).toString());
    }
    return QJsonObject::fromVariantMap(res);
}

int McpServer::runStdioBridge(const QString &socketPath) {
    const QString path = socketPath.isEmpty() ? defaultSocketPath() : socketPath;
    QLocalSocket sock;
    sock.connectToServer(path);
    const bool connectedToLiveGui = sock.waitForConnected(400);

    std::unique_ptr<Backend> headlessBackend;
    std::unique_ptr<McpServer> headlessServer;
    if (!connectedToLiveGui) {
        headlessBackend = std::make_unique<Backend>(nullptr, false);
        headlessServer = std::make_unique<McpServer>(headlessBackend.get(), QString());
    }

    std::string line;
    while (std::getline(std::cin, line)) {
        const QByteArray payload = QByteArray::fromStdString(line).trimmed();
        if (payload.isEmpty())
            continue;
        if (connectedToLiveGui) {
            sock.write(payload + "\n");
            sock.flush();
            if (sock.bytesToWrite() > 0 && !sock.waitForBytesWritten(2000))
                break;
            QByteArray resp;
            while (!resp.contains('\n')) {
                if (sock.state() != QLocalSocket::ConnectedState || !sock.waitForReadyRead(10000))
                    break;
                resp.append(sock.readAll());
            }
            const qsizetype nl = resp.indexOf('\n');
            if (nl >= 0) {
                std::cout << resp.left(nl).constData() << std::endl;
            } else if (sock.state() != QLocalSocket::ConnectedState) {
                break;
            }
        } else {
            const QJsonDocument doc = QJsonDocument::fromJson(payload);
            if (!doc.isObject())
                continue;
            const QJsonObject resp = headlessServer->handleJsonRpc(doc.object());
            if (!resp.isEmpty())
                std::cout << QJsonDocument(resp).toJson(QJsonDocument::Compact).constData() << std::endl;
        }
    }
    return 0;
}
