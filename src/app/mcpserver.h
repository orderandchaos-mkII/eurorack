#pragma once

#include "dsp.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalServer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThread>
#include <QTimer>

#include <functional>
#include <memory>
#include <vector>

class Backend;
class QLocalSocket;

// Local Desktop MCP server (JSON-RPC 2.0 over Unix domain socket + stdio bridge `eurorack --mcp`).
// Exposes eurorack-js's live rack tools directly to local AI agents (Antigravity, Claude Code, Codex, etc.):
//   get_rack, describe_modules, validate_script, apply_draft, map_midi_cc,
//   perform_controls (smooth eased multi-knob sweeps), debug_rack, measure_audio, present_step.
class McpServer : public QObject {
    Q_OBJECT

public:
    explicit McpServer(Backend *backend, const QString &socketPath = {}, QObject *parent = nullptr);
    ~McpServer() override;

    static QString defaultSocketPath();
    bool startListening();
    void stopListening();
    bool isListening() const { return m_server.isListening(); }
    QString socketPath() const { return m_socketPath; }

    // Direct JSON-RPC 2.0 handler (used by Unix socket clients, `--mcp` headless mode, and tests).
    QJsonObject handleJsonRpc(const QJsonObject &request);

    // Runs `eurorack --mcp` stdio bridge: forwards newline-delimited JSON-RPC between
    // stdin/stdout and the running GUI instance's Unix socket (or falls back to headless in-process).
    static int runStdioBridge(const QString &socketPath = {});

private slots:
    void acceptClient();
    void tickPerformance();

private:
    struct RetainedDraft {
        QString draftId;
        QString source;
        eurorack::RackTopology topology;
        int baseRevision = 0;
        qint64 createdMs = 0;
    };

    struct ControlSweep {
        QString moduleId;
        QString paramId;
        double fromVal = 0.0;
        double toVal = 0.0;
        double durationMs = 0.0;
        QString easing;
        bool isMidiCc = false;
        int midiChannel = 0;
        int midiCc = 0;
    };

    QJsonArray toolSchemas() const;
    QJsonObject callTool(const QString &name, const QJsonObject &args, bool *isError);

    QJsonObject toolGetRack();
    QJsonObject toolDescribeModules(const QJsonObject &args, bool *isError);
    QJsonObject toolValidateScript(const QJsonObject &args, bool *isError);
    QJsonObject toolApplyDraft(const QJsonObject &args, bool *isError);
    QJsonObject toolMapMidiCc(const QJsonObject &args, bool *isError);
    QJsonObject toolPerformControls(const QJsonObject &args, bool *isError);
    QJsonObject toolDebugRack();
    QJsonObject toolMeasureAudio(const QJsonObject &args, bool *isError);
    QJsonObject toolPresentStep(const QJsonObject &args, bool *isError);
    QJsonObject toolEditGateVelocity(const QJsonObject &args, bool *isError);
    QJsonObject toolEditSpacer(const QJsonObject &args, bool *isError);
    QJsonObject toolNewRack(const QJsonObject &args, bool *isError);
    QJsonObject toolSetPlayback(const QJsonObject &args, bool *isError);
    QJsonObject toolAddModule(const QJsonObject &args, bool *isError);
    QJsonObject toolRemoveModule(const QJsonObject &args, bool *isError);
    QJsonObject toolConnectCable(const QJsonObject &args, bool *isError);
    QJsonObject toolDisconnectCable(const QJsonObject &args, bool *isError);
    QJsonObject toolProbeSocket(const QJsonObject &args, bool *isError);
    QJsonObject toolSavePatch(const QJsonObject &args, bool *isError);
    QJsonObject toolLoadPatch(const QJsonObject &args, bool *isError);
    QJsonObject toolInspectModules(const QJsonObject &args, bool *isError);

    struct ClientState {
        QByteArray buf;
        QList<QByteArray> pending;
        bool busy = false;
    };

    void drainClientQueue(const QPointer<QLocalSocket> &safeSock, const std::shared_ptr<ClientState> &state);
    void dispatchJsonRpcAsync(const QJsonObject &request, const std::function<void(const QJsonObject &)> &onDone);
    void trackWorkerThread(QThread *thread);
    void waitForWorkers();
    QJsonObject playbackHealthJson() const;
    static QJsonObject wrapToolResponse(const QJsonValue &idVal, const QJsonObject &payload, bool isError);

    static double applyEasing(double t, const QString &easing);
    static QJsonObject errorPayload(const QString &code, const QString &message);

    Backend *m_backend = nullptr;
    QString m_socketPath;
    QLocalServer m_server;
    QList<RetainedDraft> m_drafts;
    QList<QPointer<QThread>> m_workerThreads;

    QTimer m_perfTimer;
    qint64 m_perfStartedMs = 0;
    double m_perfMaxDurationMs = 0.0;
    std::vector<ControlSweep> m_activeSweeps;
    QTimer m_captionClearTimer;
};
