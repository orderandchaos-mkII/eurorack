#include "mcpserver.h"

#include "backend.h"
#include "patchscript.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QPointer>
#include <QThread>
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
    waitForWorkers();
}

void McpServer::trackWorkerThread(QThread *thread) {
    m_workerThreads.append(QPointer<QThread>(thread));
    connect(thread, &QThread::finished, this, [this, thread]() {
        m_workerThreads.removeAll(QPointer<QThread>(thread));
        thread->deleteLater();
    });
}

void McpServer::waitForWorkers() {
    const QList<QPointer<QThread>> threads = m_workerThreads;
    m_workerThreads.clear();
    for (const QPointer<QThread> &t : threads) {
        if (!t)
            continue;
        t->disconnect(this);
        t->wait();
        delete t.data();
    }
}

QJsonObject McpServer::playbackHealthJson() const {
    return QJsonObject{
        {QStringLiteral("sampleRate"), m_backend->sampleRate()},
        {QStringLiteral("audioBackend"), m_backend->audioBackendName()},
        {QStringLiteral("renderLoadPercent"), m_backend->renderLoadPercent()},
        {QStringLiteral("xrunCount"), m_backend->xrunCount()}
    };
}

QJsonObject McpServer::wrapToolResponse(const QJsonValue &idVal, const QJsonObject &payload, bool isError) {
    QJsonObject resp;
    resp.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    resp.insert(QStringLiteral("id"), idVal);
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
        auto state = std::make_shared<ClientState>();
        QPointer<QLocalSocket> safeSock(sock);
        connect(sock, &QLocalSocket::readyRead, this, [this, safeSock, state] {
            if (!safeSock)
                return;
            state->buf.append(safeSock->readAll());
            while (true) {
                const qsizetype nl = state->buf.indexOf('\n');
                if (nl < 0)
                    break;
                const QByteArray line = state->buf.left(nl).trimmed();
                state->buf.remove(0, nl + 1);
                if (!line.isEmpty())
                    state->pending.append(line);
            }
            drainClientQueue(safeSock, state);
        });
        connect(sock, &QLocalSocket::disconnected, sock, [safeSock, state] {
            state->pending.clear();
            if (safeSock)
                safeSock->deleteLater();
        });
    }
}

void McpServer::drainClientQueue(const QPointer<QLocalSocket> &safeSock, const std::shared_ptr<ClientState> &state) {
    while (safeSock && !state->busy && !state->pending.isEmpty()) {
        const QByteArray line = state->pending.takeFirst();
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            QJsonObject response;
            response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
            response.insert(QStringLiteral("id"), QJsonValue::Null);
            response.insert(QStringLiteral("error"), QJsonObject{
                {QStringLiteral("code"), -32700},
                {QStringLiteral("message"), QStringLiteral("Parse error")}
            });
            if (safeSock->state() == QLocalSocket::ConnectedState) {
                safeSock->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + "\n");
                safeSock->flush();
            }
            continue;
        }

        auto settled = std::make_shared<bool>(false);
        auto inSync = std::make_shared<bool>(true);
        QPointer<McpServer> self(this);
        state->busy = true;
        dispatchJsonRpcAsync(doc.object(), [self, safeSock, state, settled, inSync](const QJsonObject &response) {
            if (*settled)
                return;
            *settled = true;
            if (!response.isEmpty() && safeSock && safeSock->state() == QLocalSocket::ConnectedState) {
                safeSock->write(QJsonDocument(response).toJson(QJsonDocument::Compact) + "\n");
                safeSock->flush();
            }
            state->busy = false;
            if (!*inSync && self && safeSock && !state->pending.isEmpty())
                self->drainClientQueue(safeSock, state);
        });
        *inSync = false;
    }
}

void McpServer::dispatchJsonRpcAsync(const QJsonObject &request,
                                     const std::function<void(const QJsonObject &)> &onDone) {
    const QString method = request.value(QStringLiteral("method")).toString();
    const bool hasId = request.contains(QStringLiteral("id"));
    if (m_backend && hasId && method == QStringLiteral("tools/call")) {
        const QJsonValue idVal = request.value(QStringLiteral("id"));
        const QJsonObject params = request.value(QStringLiteral("params")).toObject();
        const QString toolName = params.value(QStringLiteral("name")).toString();
        const QJsonObject args = params.value(QStringLiteral("arguments")).toObject();

        // Offload multi-second offline DSP renders off the Qt/Wayland GUI thread so the
        // window stays responsive to compositor pings and user input (no ANR dialogs).
        if (toolName == QStringLiteral("inspect_modules")) {
            const double dur = std::clamp(args.value(QStringLiteral("durationSeconds")).toDouble(12.0), 1.0, 30.0);
            const int windows = std::clamp(args.value(QStringLiteral("windows")).toInt(3), 1, 6);
            const eurorack::RackTopology snapshot = m_backend->topology();
            eurorack::PluginRegistry *reg = &m_backend->pluginRegistry();
            const int sr = m_backend->sampleRate();
            const int startRev = m_backend->rackRevision();
            const qint64 startedMs = QDateTime::currentMSecsSinceEpoch();
            QPointer<McpServer> self(this);

            QThread *thread = QThread::create([self, reg, snapshot, sr, dur, windows, startRev, startedMs, idVal, onDone]() {
                QJsonObject res = eurorack::RackEngine::inspectAllModules(
                    reg, nullptr, snapshot, sr, dur, windows);
                QMetaObject::invokeMethod(
                    self.data(),
                    [self, res = std::move(res), startRev, startedMs, idVal, onDone]() mutable {
                        if (!self || !self->m_backend)
                            return;
                        const bool isError = res.contains(QStringLiteral("error"));
                        if (!isError) {
                            if (self->m_backend->rackRevision() == startRev)
                                self->m_backend->applySocketInspectionReport(res);
                            res.insert(QStringLiteral("revision"), self->m_backend->rackRevision());
                            res.insert(QStringLiteral("playbackHealth"), self->playbackHealthJson());
                        }
                        const int elapsedMs = static_cast<int>(
                            std::max<qint64>(0, QDateTime::currentMSecsSinceEpoch() - startedMs));
                        self->m_backend->recordAgentActivity(
                            QStringLiteral("inspect_modules"),
                            isError ? QStringLiteral("error") : QStringLiteral("ok"),
                            res.toVariantMap(),
                            elapsedMs);
                        onDone(wrapToolResponse(idVal, res, isError));
                    },
                    Qt::QueuedConnection);
            });
            trackWorkerThread(thread);
            thread->start();
            return;
        }

        if (toolName == QStringLiteral("measure_audio")) {
            const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
            if (expectedRev != m_backend->rackRevision()) {
                const QJsonObject payload = errorPayload(
                    QStringLiteral("rack-changed"), QStringLiteral("Rack revision mismatch."));
                m_backend->recordAgentActivity(
                    QStringLiteral("measure_audio"), QStringLiteral("error"), payload.toVariantMap(), 0);
                onDone(wrapToolResponse(idVal, payload, true));
                return;
            }
            const double dur = std::clamp(args.value(QStringLiteral("durationSeconds")).toDouble(2.0), 0.5, 10.0);
            const eurorack::RackTopology snapshot = m_backend->topology();
            eurorack::PluginRegistry *reg = &m_backend->pluginRegistry();
            const int sr = m_backend->sampleRate();
            const int bs = m_backend->engine().blockSize();
            const int startRev = m_backend->rackRevision();
            const qint64 startedMs = QDateTime::currentMSecsSinceEpoch();
            QPointer<McpServer> self(this);

            QThread *thread = QThread::create([self, reg, snapshot, sr, bs, dur, startRev, startedMs, idVal, onDone]() {
                const int frames = static_cast<int>(std::round(dur * sr));
                std::vector<float> interleaved(static_cast<size_t>(frames) * 2, 0.0f);
                eurorack::RackEngine offline(reg, nullptr, sr, bs);
                QString err;
                if (offline.applyTopology(snapshot, &err, true))
                    offline.renderInterleaved(interleaved.data(), frames);
                std::vector<float> left(static_cast<size_t>(frames));
                std::vector<float> right(static_cast<size_t>(frames));
                for (int i = 0; i < frames; ++i) {
                    left[static_cast<size_t>(i)] = interleaved[static_cast<size_t>(i * 2)];
                    right[static_cast<size_t>(i)] = interleaved[static_cast<size_t>(i * 2 + 1)];
                }
                const eurorack::AudioAnalysisReport rep =
                    eurorack::analyzeStereoAudio(left.data(), right.data(), frames, sr);
                QMetaObject::invokeMethod(
                    self.data(),
                    [self, rep, startRev, startedMs, idVal, onDone]() {
                        if (!self || !self->m_backend)
                            return;
                        if (self->m_backend->rackRevision() == startRev)
                            self->m_backend->applyAudioAnalysisReport(rep);
                        QJsonObject out;
                        out.insert(QStringLiteral("revision"), self->m_backend->rackRevision());
                        out.insert(QStringLiteral("report"), QJsonObject::fromVariantMap(rep.toVariantMap()));
                        out.insert(QStringLiteral("playbackHealth"), self->playbackHealthJson());
                        const int elapsedMs = static_cast<int>(
                            std::max<qint64>(0, QDateTime::currentMSecsSinceEpoch() - startedMs));
                        self->m_backend->recordAgentActivity(
                            QStringLiteral("measure_audio"), QStringLiteral("ok"), out.toVariantMap(), elapsedMs);
                        onDone(wrapToolResponse(idVal, out, false));
                    },
                    Qt::QueuedConnection);
            });
            trackWorkerThread(thread);
            thread->start();
            return;
        }
    }

    onDone(handleJsonRpc(request));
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

    QJsonObject newRackProps;
    newRackProps.insert(QStringLiteral("rows"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    newRackProps.insert(QStringLiteral("patchName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("new_rack"),
        QStringLiteral("Clear the rack to a fresh workspace with 1-16 rows (default 2) and optional patchName."),
        schemaObj(newRackProps)));

    QJsonObject playProps;
    playProps.insert(QStringLiteral("playing"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}});
    playProps.insert(QStringLiteral("reset"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}});
    tools.append(makeTool(
        QStringLiteral("set_playback"),
        QStringLiteral("Start or stop live audio playback, optionally resetting all module phases/sequencers."),
        schemaObj(playProps, {QStringLiteral("playing")})));

    QJsonObject addModProps;
    addModProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    addModProps.insert(QStringLiteral("typeId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    addModProps.insert(QStringLiteral("row"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    addModProps.insert(QStringLiteral("params"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}});
    addModProps.insert(QStringLiteral("stateParams"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}});
    tools.append(makeTool(
        QStringLiteral("add_module"),
        QStringLiteral("Add a module live to the rack (auto-placed or to a specific row 1-16) and optionally initialize numeric params and stateParams."),
        schemaObj(addModProps, {QStringLiteral("typeId")})));

    QJsonObject remModProps;
    remModProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    remModProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("remove_module"),
        QStringLiteral("Remove a module (and its attached cables) live from the rack."),
        schemaObj(remModProps, {QStringLiteral("moduleId")})));

    QJsonObject connProps;
    connProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    connProps.insert(QStringLiteral("fromModule"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    connProps.insert(QStringLiteral("fromPort"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    connProps.insert(QStringLiteral("toModule"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    connProps.insert(QStringLiteral("toPort"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("connect_cable"),
        QStringLiteral("Patch a live cable from an output jack (fromModule.fromPort) to an input jack (toModule.toPort)."),
        schemaObj(connProps, {QStringLiteral("fromModule"), QStringLiteral("fromPort"),
                              QStringLiteral("toModule"), QStringLiteral("toPort")})));

    QJsonObject discProps;
    discProps.insert(QStringLiteral("expectedRevision"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    discProps.insert(QStringLiteral("toModule"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    discProps.insert(QStringLiteral("toPort"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("disconnect_cable"),
        QStringLiteral("Unplug the cable connected to an input jack (toModule.toPort)."),
        schemaObj(discProps, {QStringLiteral("toModule"), QStringLiteral("toPort")})));

    QJsonObject probeProps;
    probeProps.insert(QStringLiteral("moduleId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    probeProps.insert(QStringLiteral("portId"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    probeProps.insert(QStringLiteral("isOutput"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}});
    probeProps.insert(QStringLiteral("samples"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    tools.append(makeTool(
        QStringLiteral("probe_socket"),
        QStringLiteral("Measure real-time voltage statistics (currentV, minV, maxV, rmsV, dcOffsetV, nonFiniteCount) on any live input or output jack."),
        schemaObj(probeProps, {QStringLiteral("moduleId"), QStringLiteral("portId"), QStringLiteral("isOutput")})));

    QJsonObject saveProps;
    saveProps.insert(QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    saveProps.insert(QStringLiteral("patchName"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("save_patch"),
        QStringLiteral("Save the current live rack as a canonical v3 JSON patch file (creating parent directories if needed)."),
        schemaObj(saveProps, {QStringLiteral("filePath")})));

    QJsonObject loadProps;
    loadProps.insert(QStringLiteral("filePath"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
    tools.append(makeTool(
        QStringLiteral("load_patch"),
        QStringLiteral("Load an existing canonical v3 JSON patch file onto the live rack."),
        schemaObj(loadProps, {QStringLiteral("filePath")})));

    QJsonObject inspProps;
    inspProps.insert(QStringLiteral("durationSeconds"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
    inspProps.insert(QStringLiteral("windows"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}});
    tools.append(makeTool(
        QStringLiteral("inspect_modules"),
        QStringLiteral("Run a thorough multi-window playthrough (1-30s across 1-6 consecutive windows) inspecting EVERY connected module output port (minV, maxV, rmsV, peakToPeakV, dcV, nonFiniteCount, activeWindows) plus per-window stereo mastering metrics and dead/stuck port lists."),
        schemaObj(inspProps)));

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
        return wrapToolResponse(idVal, payload, isError);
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
    if (name == QStringLiteral("new_rack"))
        return toolNewRack(args, isError);
    if (name == QStringLiteral("set_playback"))
        return toolSetPlayback(args, isError);
    if (name == QStringLiteral("add_module"))
        return toolAddModule(args, isError);
    if (name == QStringLiteral("remove_module"))
        return toolRemoveModule(args, isError);
    if (name == QStringLiteral("connect_cable"))
        return toolConnectCable(args, isError);
    if (name == QStringLiteral("disconnect_cable"))
        return toolDisconnectCable(args, isError);
    if (name == QStringLiteral("probe_socket"))
        return toolProbeSocket(args, isError);
    if (name == QStringLiteral("save_patch"))
        return toolSavePatch(args, isError);
    if (name == QStringLiteral("load_patch"))
        return toolLoadPatch(args, isError);
    if (name == QStringLiteral("inspect_modules"))
        return toolInspectModules(args, isError);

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

QJsonObject McpServer::toolNewRack(const QJsonObject &args, bool *isError) {
    Q_UNUSED(isError);
    const int desiredRows = std::clamp(args.value(QStringLiteral("rows")).toInt(2), 1, eurorack::kMaxRackRows);
    const QString patchName = args.value(QStringLiteral("patchName")).toString().trimmed();

    m_activeSweeps.clear();
    m_perfTimer.stop();
    m_backend->newRack();
    while (m_backend->rowCount() < desiredRows)
        m_backend->addRackRow();
    while (m_backend->rowCount() > desiredRows)
        m_backend->removeRackRow();
    if (!patchName.isEmpty())
        m_backend->setPatchName(patchName);

    QJsonArray rows;
    for (int r = 1; r <= m_backend->rowCount(); ++r) {
        const int used = m_backend->rowUsedHp(r);
        rows.append(QJsonObject{
            {QStringLiteral("row"), r},
            {QStringLiteral("usedHP"), used},
            {QStringLiteral("freeHP"), std::max(0, eurorack::kMaxHpPerRow - used)}
        });
    }
    return QJsonObject{
        {QStringLiteral("revision"), m_backend->rackRevision()},
        {QStringLiteral("rowCount"), m_backend->rowCount()},
        {QStringLiteral("patchName"), m_backend->patchName()},
        {QStringLiteral("rows"), rows}
    };
}

QJsonObject McpServer::toolSetPlayback(const QJsonObject &args, bool *isError) {
    const bool wantPlaying = args.value(QStringLiteral("playing")).toBool(false);
    const bool doReset = args.value(QStringLiteral("reset")).toBool(false);
    if (doReset)
        m_backend->resetRack();

    if (wantPlaying) {
        if (!m_backend->playing()) {
            if (!m_backend->startAudio()) {
                *isError = true;
                return errorPayload(QStringLiteral("audio-start-failed"),
                                    m_backend->errorMessage().isEmpty()
                                        ? QStringLiteral("Failed to start audio playback.")
                                        : m_backend->errorMessage());
            }
        }
    } else if (m_backend->playing()) {
        m_backend->stopAudio();
    }

    return QJsonObject{
        {QStringLiteral("playing"), m_backend->playing()},
        {QStringLiteral("sampleRate"), m_backend->sampleRate()},
        {QStringLiteral("audioBackend"), m_backend->audioBackendName()},
        {QStringLiteral("renderLoadPercent"), m_backend->renderLoadPercent()},
        {QStringLiteral("xrunCount"), m_backend->xrunCount()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolAddModule(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev >= 0 && expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"),
                            QStringLiteral("Expected revision %1, current revision is %2.")
                                .arg(expectedRev).arg(m_backend->rackRevision()));
    }
    const QString typeId = args.value(QStringLiteral("typeId")).toString().trimmed();
    const int row = args.value(QStringLiteral("row")).toInt(0);
    if (typeId.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("typeId is required."));
    }

    const QString modId = m_backend->addModule(typeId, row);
    if (modId.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("add-failed"),
                            m_backend->errorMessage().isEmpty()
                                ? QStringLiteral("Could not add module type: %1").arg(typeId)
                                : m_backend->errorMessage());
    }

    bool mutatedParams = false;
    const QJsonObject paramsObj = args.value(QStringLiteral("params")).toObject();
    for (auto it = paramsObj.begin(); it != paramsObj.end(); ++it) {
        if (!it.value().isDouble())
            continue;
        if (!m_backend->setModuleParam(modId, it.key(), it.value().toDouble(), false)) {
            *isError = true;
            return errorPayload(QStringLiteral("invalid-param"),
                                QStringLiteral("Failed setting %1.%2: %3")
                                    .arg(modId, it.key(), m_backend->errorMessage()));
        }
        mutatedParams = true;
    }
    const QJsonObject stateObj = args.value(QStringLiteral("stateParams")).toObject();
    for (auto it = stateObj.begin(); it != stateObj.end(); ++it) {
        if (!m_backend->setModuleStateParam(modId, it.key(), it.value().toVariant(), false)) {
            *isError = true;
            return errorPayload(QStringLiteral("invalid-state"),
                                QStringLiteral("Failed setting state %1.%2: %3")
                                    .arg(modId, it.key(), m_backend->errorMessage()));
        }
        mutatedParams = true;
    }
    if (mutatedParams)
        m_backend->commitHistory();

    int placedRow = 1;
    for (const eurorack::ModulePlacement &m : m_backend->topology().modules) {
        if (m.id == modId) {
            placedRow = m.row;
            break;
        }
    }
    const int usedHp = m_backend->rowUsedHp(placedRow);
    return QJsonObject{
        {QStringLiteral("moduleId"), modId},
        {QStringLiteral("typeId"), typeId},
        {QStringLiteral("row"), placedRow},
        {QStringLiteral("rowUsedHP"), usedHp},
        {QStringLiteral("rowFreeHP"), std::max(0, eurorack::kMaxHpPerRow - usedHp)},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolRemoveModule(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev >= 0 && expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"),
                            QStringLiteral("Expected revision %1, current revision is %2.")
                                .arg(expectedRev).arg(m_backend->rackRevision()));
    }
    const QString modId = args.value(QStringLiteral("moduleId")).toString().trimmed();
    if (modId.isEmpty() || !m_backend->removeModule(modId)) {
        *isError = true;
        return errorPayload(QStringLiteral("remove-failed"),
                            m_backend->errorMessage().isEmpty()
                                ? QStringLiteral("Module \"%1\" not found.").arg(modId)
                                : m_backend->errorMessage());
    }
    return QJsonObject{
        {QStringLiteral("removed"), true},
        {QStringLiteral("moduleId"), modId},
        {QStringLiteral("moduleCount"), m_backend->moduleCount()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolConnectCable(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev >= 0 && expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"),
                            QStringLiteral("Expected revision %1, current revision is %2.")
                                .arg(expectedRev).arg(m_backend->rackRevision()));
    }
    const QString fromMod = args.value(QStringLiteral("fromModule")).toString().trimmed();
    const QString fromPort = args.value(QStringLiteral("fromPort")).toString().trimmed();
    const QString toMod = args.value(QStringLiteral("toModule")).toString().trimmed();
    const QString toPort = args.value(QStringLiteral("toPort")).toString().trimmed();
    if (fromMod.isEmpty() || fromPort.isEmpty() || toMod.isEmpty() || toPort.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"),
                            QStringLiteral("fromModule, fromPort, toModule, and toPort are required."));
    }
    if (!m_backend->connectCable(fromMod, fromPort, toMod, toPort)) {
        *isError = true;
        return errorPayload(QStringLiteral("connect-failed"),
                            m_backend->errorMessage().isEmpty()
                                ? QStringLiteral("Could not connect %1.%2 -> %3.%4.")
                                      .arg(fromMod, fromPort, toMod, toPort)
                                : m_backend->errorMessage());
    }
    return QJsonObject{
        {QStringLiteral("connected"), true},
        {QStringLiteral("fromModule"), fromMod},
        {QStringLiteral("fromPort"), fromPort},
        {QStringLiteral("toModule"), toMod},
        {QStringLiteral("toPort"), toPort},
        {QStringLiteral("cableCount"), m_backend->cableCount()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolDisconnectCable(const QJsonObject &args, bool *isError) {
    const int expectedRev = args.value(QStringLiteral("expectedRevision")).toInt(-1);
    if (expectedRev >= 0 && expectedRev != m_backend->rackRevision()) {
        *isError = true;
        return errorPayload(QStringLiteral("rack-changed"),
                            QStringLiteral("Expected revision %1, current revision is %2.")
                                .arg(expectedRev).arg(m_backend->rackRevision()));
    }
    const QString toMod = args.value(QStringLiteral("toModule")).toString().trimmed();
    const QString toPort = args.value(QStringLiteral("toPort")).toString().trimmed();
    if (toMod.isEmpty() || toPort.isEmpty() || !m_backend->disconnectCable(toMod, toPort)) {
        *isError = true;
        return errorPayload(QStringLiteral("disconnect-failed"),
                            QStringLiteral("No cable connected to %1.%2.").arg(toMod, toPort));
    }
    return QJsonObject{
        {QStringLiteral("disconnected"), true},
        {QStringLiteral("toModule"), toMod},
        {QStringLiteral("toPort"), toPort},
        {QStringLiteral("cableCount"), m_backend->cableCount()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolProbeSocket(const QJsonObject &args, bool *isError) {
    const QString modId = args.value(QStringLiteral("moduleId")).toString().trimmed();
    const QString portId = args.value(QStringLiteral("portId")).toString().trimmed();
    const bool isOutput = args.value(QStringLiteral("isOutput")).toBool(true);
    const int sampleCount = std::clamp(args.value(QStringLiteral("samples")).toInt(1024), 128, 8192);

    bool found = false;
    for (const eurorack::ModulePlacement &m : m_backend->topology().modules) {
        if (m.id == modId) {
            found = true;
            break;
        }
    }
    if (!found || portId.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("unknown-socket"),
                            QStringLiteral("Module \"%1\" or port \"%2\" not found.").arg(modId, portId));
    }

    // Highlight in UI footer + arm RT hover probe directly.
    m_backend->setHoveredJack(modId, portId, isOutput);
    m_backend->engine().setHoverProbe(modId, portId, isOutput);

    eurorack::SocketProbeReading reading;
    if (m_backend->playing()) {
        QElapsedTimer waitTimer;
        waitTimer.start();
        while (waitTimer.elapsed() < 150) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            reading = m_backend->engine().hoverProbeReading();
            if (reading.valid && reading.samples > 0)
                break;
            QThread::msleep(4);
        }
    } else {
        std::vector<float> tmp(static_cast<size_t>(sampleCount) * 2, 0.0f);
        m_backend->renderOfflineFrames(tmp.data(), sampleCount);
        reading = m_backend->engine().hoverProbeReading();
    }

    return QJsonObject{
        {QStringLiteral("moduleId"), modId},
        {QStringLiteral("portId"), portId},
        {QStringLiteral("isOutput"), isOutput},
        {QStringLiteral("signal"), reading.signalType},
        {QStringLiteral("limitMinV"), reading.limitMinV},
        {QStringLiteral("limitMaxV"), reading.limitMaxV},
        {QStringLiteral("valid"), reading.valid},
        {QStringLiteral("samples"), reading.samples},
        {QStringLiteral("currentV"), reading.currentV},
        {QStringLiteral("minV"), reading.minV},
        {QStringLiteral("maxV"), reading.maxV},
        {QStringLiteral("rmsV"), reading.rmsV},
        {QStringLiteral("dcOffsetV"), reading.dcOffsetV},
        {QStringLiteral("headroomDb"), std::round(reading.headroomDb * 100.0) / 100.0},
        {QStringLiteral("clippedSamples"), reading.clippedSamples},
        {QStringLiteral("overrunSamples"), reading.overrunSamples},
        {QStringLiteral("clipped"), reading.clipped},
        {QStringLiteral("clipReason"), reading.clipReason},
        {QStringLiteral("nonFiniteCount"), reading.nonFiniteCount},
        {QStringLiteral("specText"), m_backend->socketProbeText()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolSavePatch(const QJsonObject &args, bool *isError) {
    QString path = args.value(QStringLiteral("filePath")).toString().trimmed();
    const QString patchName = args.value(QStringLiteral("patchName")).toString().trimmed();
    if (path.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("filePath is required."));
    }
    if (path.startsWith(QStringLiteral("~/")))
        path = QDir::homePath() + path.mid(1);
    const QFileInfo fi(path);
    const QString parentDir = fi.absolutePath();
    if (!parentDir.isEmpty() && !QDir().mkpath(parentDir)) {
        *isError = true;
        return errorPayload(QStringLiteral("mkdir-failed"),
                            QStringLiteral("Could not create directory: %1").arg(parentDir));
    }
    if (!m_backend->savePatchToFile(fi.absoluteFilePath())) {
        *isError = true;
        return errorPayload(QStringLiteral("save-failed"),
                            m_backend->errorMessage().isEmpty()
                                ? QStringLiteral("Failed saving patch to %1").arg(fi.absoluteFilePath())
                                : m_backend->errorMessage());
    }
    if (!patchName.isEmpty())
        m_backend->setPatchName(patchName);
    m_backend->refreshPatchLibraries();
    return QJsonObject{
        {QStringLiteral("saved"), true},
        {QStringLiteral("filePath"), m_backend->currentFilePath()},
        {QStringLiteral("patchName"), m_backend->patchName()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolLoadPatch(const QJsonObject &args, bool *isError) {
    QString path = args.value(QStringLiteral("filePath")).toString().trimmed();
    if (path.isEmpty()) {
        *isError = true;
        return errorPayload(QStringLiteral("invalid-input"), QStringLiteral("filePath is required."));
    }
    if (path.startsWith(QStringLiteral("~/")))
        path = QDir::homePath() + path.mid(1);
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) {
        *isError = true;
        return errorPayload(QStringLiteral("not-found"), QStringLiteral("Patch file not found: %1").arg(path));
    }
    m_activeSweeps.clear();
    m_perfTimer.stop();
    if (!m_backend->loadPatchFromFile(fi.absoluteFilePath())) {
        *isError = true;
        return errorPayload(QStringLiteral("load-failed"),
                            m_backend->errorMessage().isEmpty()
                                ? QStringLiteral("Failed loading patch: %1").arg(fi.absoluteFilePath())
                                : m_backend->errorMessage());
    }
    return QJsonObject{
        {QStringLiteral("loaded"), true},
        {QStringLiteral("filePath"), m_backend->currentFilePath()},
        {QStringLiteral("patchName"), m_backend->patchName()},
        {QStringLiteral("moduleCount"), m_backend->moduleCount()},
        {QStringLiteral("cableCount"), m_backend->cableCount()},
        {QStringLiteral("rowCount"), m_backend->rowCount()},
        {QStringLiteral("revision"), m_backend->rackRevision()}
    };
}

QJsonObject McpServer::toolInspectModules(const QJsonObject &args, bool *isError) {
    const double dur = std::clamp(args.value(QStringLiteral("durationSeconds")).toDouble(12.0), 1.0, 30.0);
    const int windows = std::clamp(args.value(QStringLiteral("windows")).toInt(3), 1, 6);
    QJsonObject res = eurorack::RackEngine::inspectAllModules(
        &m_backend->pluginRegistry(),
        nullptr,
        m_backend->topology(),
        m_backend->sampleRate(),
        dur,
        windows);
    if (res.contains(QStringLiteral("error"))) {
        *isError = true;
        return res;
    }
    m_backend->applySocketInspectionReport(res);
    res.insert(QStringLiteral("revision"), m_backend->rackRevision());
    res.insert(QStringLiteral("playbackHealth"), QJsonObject{
        {QStringLiteral("sampleRate"), m_backend->sampleRate()},
        {QStringLiteral("audioBackend"), m_backend->audioBackendName()},
        {QStringLiteral("renderLoadPercent"), m_backend->renderLoadPercent()},
        {QStringLiteral("xrunCount"), m_backend->xrunCount()}
    });
    return res;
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
                if (sock.state() != QLocalSocket::ConnectedState || !sock.waitForReadyRead(60000))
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
