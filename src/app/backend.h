#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

#include "audio_analysis.h"
#include "audiobackend.h"
#include "diagnostics.h"
#include "dsp.h"
#include "filepicker.h"
#include "midiservice.h"

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList catalog READ catalog NOTIFY catalogChanged)
    Q_PROPERTY(QVariantList plugins READ plugins NOTIFY catalogChanged)
    Q_PROPERTY(QVariantList modules READ modules NOTIFY rackChanged)
    Q_PROPERTY(QVariantMap moduleParams READ moduleParams NOTIFY paramsChanged)
    Q_PROPERTY(QVariantList cables READ cables NOTIFY rackChanged)
    Q_PROPERTY(QVariantMap leds READ leds NOTIFY ledsChanged)
    Q_PROPERTY(QVariantMap moduleTraces READ moduleTraces NOTIFY moduleTracesChanged)
    Q_PROPERTY(double masterPeakL READ masterPeakL NOTIFY telemetryChanged)
    Q_PROPERTY(double masterPeakR READ masterPeakR NOTIFY telemetryChanged)
    Q_PROPERTY(QVariantList masterWave READ masterWave NOTIFY telemetryChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(int sampleRate READ sampleRate NOTIFY audioConfigChanged)
    Q_PROPERTY(QString audioBackendName READ audioBackendName NOTIFY audioConfigChanged)
    Q_PROPERTY(int renderLoadPercent READ renderLoadPercent NOTIFY telemetryChanged)
    Q_PROPERTY(int xrunCount READ xrunCount NOTIFY telemetryChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY historyChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY historyChanged)
    Q_PROPERTY(QString patchName READ patchName WRITE setPatchName NOTIFY patchMetaChanged)
    Q_PROPERTY(QString currentFilePath READ currentFilePath NOTIFY patchMetaChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY statusChanged)
    Q_PROPERTY(QVariantList factoryPatches READ factoryPatches CONSTANT)
    Q_PROPERTY(QVariantList patchLibraryDirs READ patchLibraryDirs NOTIFY patchLibrariesChanged)
    Q_PROPERTY(QVariantList allPatches READ allPatches NOTIFY patchLibrariesChanged)
    Q_PROPERTY(QString selectedModuleId READ selectedModuleId WRITE setSelectedModuleId NOTIFY selectionChanged)
    Q_PROPERTY(QStringList selectedModuleIds READ selectedModuleIds NOTIFY selectionChanged)
    Q_PROPERTY(int activePasteRow READ activePasteRow WRITE setActivePasteRow NOTIFY selectionChanged)
    Q_PROPERTY(bool cablesDimmed READ cablesDimmed WRITE setCablesDimmed NOTIFY cablesDimmedChanged)
    Q_PROPERTY(bool windowActive READ windowActive WRITE setWindowActive NOTIFY windowActiveChanged)
    Q_PROPERTY(int moduleCount READ moduleCount NOTIFY rackChanged)
    Q_PROPERTY(int cableCount READ cableCount NOTIFY rackChanged)
    Q_PROPERTY(int rowCount READ rowCount NOTIFY rackChanged)
    Q_PROPERTY(QString patchCode READ patchCode NOTIFY patchCodeChanged)
    Q_PROPERTY(QString scriptStatus READ scriptStatus NOTIFY scriptStatusChanged)
    Q_PROPERTY(bool scriptHasError READ scriptHasError NOTIFY scriptStatusChanged)
    Q_PROPERTY(QString scriptDiagnostics READ scriptDiagnostics NOTIFY scriptStatusChanged)
    Q_PROPERTY(bool midiAvailable READ midiAvailable CONSTANT)
    Q_PROPERTY(QVariantList midiPorts READ midiPorts NOTIFY midiChanged)
    Q_PROPERTY(QString midiConnectedPort READ midiConnectedPort NOTIFY midiChanged)
    Q_PROPERTY(bool midiLearnActive READ midiLearnActive WRITE setMidiLearnActive NOTIFY midiChanged)
    Q_PROPERTY(QString midiLearnTarget READ midiLearnTarget WRITE setMidiLearnTarget NOTIFY midiChanged)
    Q_PROPERTY(QVariantMap midiMappings READ midiMappings NOTIFY midiChanged)
    Q_PROPERTY(QString lastMidiActivity READ lastMidiActivity NOTIFY midiChanged)
    Q_PROPERTY(int rackRevision READ rackRevision NOTIFY rackRevisionChanged)
    Q_PROPERTY(bool socketTooltipsEnabled READ socketTooltipsEnabled WRITE setSocketTooltipsEnabled NOTIFY socketProbeChanged)
    Q_PROPERTY(QString socketProbeText READ socketProbeText NOTIFY socketProbeChanged)
    Q_PROPERTY(bool socketProbeClipping READ socketProbeClipping NOTIFY socketProbeChanged)
    Q_PROPERTY(QVariantList socketDiagnostics READ socketDiagnostics NOTIFY socketDiagnosticsChanged)
    Q_PROPERTY(int socketDiagnosticCount READ socketDiagnosticCount NOTIFY socketDiagnosticsChanged)
    Q_PROPERTY(int socketClippedCount READ socketClippedCount NOTIFY socketDiagnosticsChanged)
    Q_PROPERTY(bool socketScanRunning READ socketScanRunning NOTIFY socketDiagnosticsChanged)
    Q_PROPERTY(bool socketScanStale READ socketScanStale NOTIFY socketDiagnosticsChanged)
    Q_PROPERTY(QString socketScanStatus READ socketScanStatus NOTIFY socketDiagnosticsChanged)
    Q_PROPERTY(QVariantList debugIssues READ debugIssues NOTIFY rackChanged)
    Q_PROPERTY(int debugIssueCount READ debugIssueCount NOTIFY rackChanged)
    Q_PROPERTY(bool analysisRunning READ analysisRunning NOTIFY analysisChanged)
    Q_PROPERTY(double analysisProgress READ analysisProgress NOTIFY analysisChanged)
    Q_PROPERTY(QVariantMap analysisReport READ analysisReport NOTIFY analysisChanged)
    Q_PROPERTY(QString analysisJson READ analysisJson NOTIFY analysisChanged)
    Q_PROPERTY(QString analysisStatus READ analysisStatus NOTIFY analysisChanged)
    Q_PROPERTY(QVariantList agentActivity READ agentActivity NOTIFY agentActivityChanged)
    Q_PROPERTY(QString agentCaption READ agentCaption NOTIFY agentCaptionChanged)
    Q_PROPERTY(QString agentHighlightModuleId READ agentHighlightModuleId NOTIFY agentCaptionChanged)

public:
    explicit Backend(FilePicker *filePicker = nullptr, bool loadUserPlugins = true,
                     QObject *parent = nullptr, const QString &settingsPath = {});
    ~Backend() override;

    eurorack::PluginRegistry &pluginRegistry() { return m_registry; }
    const eurorack::PluginRegistry &pluginRegistry() const { return m_registry; }
    eurorack::RackEngine &engine() { return m_engine; }
    eurorack::MidiService &midiService() { return m_midi; }

    QVariantList catalog() const;
    QVariantList plugins() const;
    QVariantList modules() const;
    QVariantMap moduleParams() const { return m_moduleParams; }
    QVariantList cables() const;
    QVariantMap leds() const { return m_leds; }
    QVariantMap moduleTraces() const { return m_moduleTraces; }
    double masterPeakL() const { return m_masterPeakL; }
    double masterPeakR() const { return m_masterPeakR; }
    QVariantList masterWave() const { return m_masterWave; }
    bool playing() const { return m_playing; }
    int sampleRate() const { return m_engine.sampleRate(); }
    QString audioBackendName() const { return m_audio.backendName(); }
    int renderLoadPercent() const { return m_audio.renderLoadPercent(); }
    int xrunCount() const { return m_audio.xrunCount(); }
    bool dirty() const { return m_dirty; }
    bool canUndo() const { return m_historyIndex > 0; }
    bool canRedo() const { return m_historyIndex >= 0 && m_historyIndex + 1 < m_history.size(); }
    QString patchName() const { return m_patchName; }
    void setPatchName(const QString &name);
    QString currentFilePath() const { return m_currentFilePath; }
    QString statusMessage() const { return m_statusMessage; }
    QString errorMessage() const { return m_errorMessage; }
    QVariantList factoryPatches() const;
    QVariantList patchLibraryDirs() const;
    QVariantList allPatches() const;
    QString selectedModuleId() const { return m_selectedModuleId; }
    void setSelectedModuleId(const QString &moduleId);
    QStringList selectedModuleIds() const { return m_selectedModuleIds; }
    int activePasteRow() const { return m_activePasteRow; }
    void setActivePasteRow(int row);
    bool cablesDimmed() const { return m_cablesDimmed; }
    void setCablesDimmed(bool dimmed);
    bool windowActive() const { return m_windowActive; }
    void setWindowActive(bool active);
    int moduleCount() const { return m_topology.modules.size(); }
    int cableCount() const { return m_topology.cables.size(); }
    int rowCount() const { return m_rowCount; }
    QString patchCode() const;
    QString scriptStatus() const { return m_scriptStatus; }
    bool scriptHasError() const { return m_scriptHasError; }
    QString scriptDiagnostics() const { return m_scriptDiagnostics; }
    bool midiAvailable() const { return m_midi.isAvailable(); }
    QVariantList midiPorts() const;
    QString midiConnectedPort() const { return m_midi.connectedPortId(); }
    bool midiLearnActive() const { return m_midiLearnActive; }
    void setMidiLearnActive(bool active);
    QString midiLearnTarget() const { return m_midiLearnTarget; }
    void setMidiLearnTarget(const QString &target);
    QVariantMap midiMappings() const;
    QString lastMidiActivity() const { return m_lastMidiActivity; }
    int rackRevision() const { return m_rackRevision; }
    bool socketTooltipsEnabled() const { return m_socketTooltipsEnabled; }
    void setSocketTooltipsEnabled(bool enabled);
    QString socketProbeText() const { return m_socketProbeText; }
    bool socketProbeClipping() const { return m_socketProbeClipping; }
    QVariantList socketDiagnostics() const { return m_socketDiagnostics; }
    int socketDiagnosticCount() const { return static_cast<int>(m_socketDiagnostics.size()); }
    int socketClippedCount() const { return m_socketClippedCount; }
    bool socketScanRunning() const { return m_socketScanRunning; }
    bool socketScanStale() const { return m_socketScanStale; }
    QString socketScanStatus() const { return m_socketScanStatus; }
    QVariantList debugIssues() const;
    int debugIssueCount() const;
    bool analysisRunning() const { return m_analysisRunning; }
    double analysisProgress() const { return m_analysisProgress; }
    QVariantMap analysisReport() const { return m_analysisReport; }
    QString analysisJson() const { return m_analysisJson; }
    QString analysisStatus() const { return m_analysisStatus; }
    QVariantList agentActivity() const { return m_agentActivity; }
    QString agentCaption() const { return m_agentCaption; }
    QString agentHighlightModuleId() const { return m_agentHighlightModuleId; }

    Q_INVOKABLE void togglePlayback();
    Q_INVOKABLE bool startAudio();
    Q_INVOKABLE void stopAudio();
    Q_INVOKABLE bool setSampleRate(int sampleRate);
    Q_INVOKABLE void resetRack();

    Q_INVOKABLE void addRackRow();
    Q_INVOKABLE void removeRackRow();
    Q_INVOKABLE QString addModule(const QString &typeId, int row = 0);
    Q_INVOKABLE bool removeModule(const QString &moduleId);
    Q_INVOKABLE void selectModule(const QString &moduleId, bool shiftHeld = false, bool ctrlHeld = false);
    Q_INVOKABLE void clearSelection(int targetRow = 0);
    Q_INVOKABLE bool removeSelectedModules();
    Q_INVOKABLE bool copySelectedModules();
    Q_INVOKABLE bool pasteModules();
    Q_INVOKABLE bool moveModule(const QString &moduleId, int delta);
    Q_INVOKABLE bool moveModuleToRow(const QString &moduleId, int targetRow);
    Q_INVOKABLE bool moveModuleTo(const QString &moduleId, int targetRow, int targetIndex);
    Q_INVOKABLE int rowUsedHp(int row, const QString &excludeModuleId = {}) const;
    Q_INVOKABLE bool setModuleParam(const QString &moduleId, const QString &paramId, double value,
                                    bool recordUndo = true);
    Q_INVOKABLE bool setModuleStateParam(const QString &moduleId, const QString &paramId,
                                         const QVariant &value, bool commitHistory = true);
    Q_INVOKABLE bool editGateVelocity(const QString &moduleId, int track, int step, double velocity);
    Q_INVOKABLE QVariantMap editSpacer(const QString &action, const QString &moduleId,
                                       int row, int hp, int style);
    Q_INVOKABLE void commitHistory();
    Q_INVOKABLE bool connectCable(const QString &fromModule, const QString &fromPort,
                                  const QString &toModule, const QString &toPort);
    Q_INVOKABLE bool moveCable(const QString &oldToModule, const QString &oldToPort,
                               const QString &fromModule, const QString &fromPort,
                               const QString &newToModule, const QString &newToPort);
    Q_INVOKABLE bool disconnectCable(const QString &toModule, const QString &toPort);
    Q_INVOKABLE bool disconnectPort(const QString &moduleId, const QString &portId, bool isOutput);
    Q_INVOKABLE void clearCables();
    Q_INVOKABLE void newRack();

    Q_INVOKABLE void refreshMidiPorts();
    Q_INVOKABLE bool connectMidiPort(const QString &portId);
    Q_INVOKABLE void clearMidiMapping(const QString &moduleId, const QString &paramId);
    Q_INVOKABLE void triggerTestNote(int note, bool on);

    Q_INVOKABLE void setHoveredJack(const QString &moduleId, const QString &portId, bool isOutput);
    Q_INVOKABLE void clearHoveredJack();
    Q_INVOKABLE void runSocketDiagnostics(double durationSeconds = 4.0);
    Q_INVOKABLE void applySocketInspectionReport(const QJsonObject &report);
    Q_INVOKABLE QVariantMap debugReportMap() const;
    Q_INVOKABLE bool startAudioAnalysis(double durationSeconds = 2.0);
    Q_INVOKABLE void cancelAudioAnalysis();
    Q_INVOKABLE void copyAnalysisJsonToClipboard();
    Q_INVOKABLE QVariantMap analyzeOfflineAudio(double durationSeconds = 1.0);
    void applyAudioAnalysisReport(const eurorack::AudioAnalysisReport &rep);

    // MCP / Agent presentation & activity hooks (reused by Analysis -> Activity tab & MCP server).
    void recordAgentActivity(const QString &tool, const QString &status,
                             const QVariantMap &summary, int durationMs);
    void setAgentPresentation(const QString &caption, const QString &moduleId = {});
    void clearAgentPresentation();
    const eurorack::RackTopology &topology() const { return m_topology; }
    eurorack::DiagnosticReport diagnosticReport() const;

    Q_INVOKABLE bool applyPatchScript(const QString &source);
    Q_INVOKABLE void copyPatchCodeToClipboard();
    Q_INVOKABLE QString clipboardText() const;

    Q_INVOKABLE bool loadFactoryPatch(int index);
    Q_INVOKABLE void requestOpenPatch();
    Q_INVOKABLE void requestSavePatch();
    Q_INVOKABLE void requestAddPatchLibraryDir();
    Q_INVOKABLE bool addPatchLibraryDir(const QString &dirPath);
    Q_INVOKABLE bool removePatchLibraryDir(const QString &dirPath);
    Q_INVOKABLE void refreshPatchLibraries();
    Q_INVOKABLE bool loadPatchFromFile(const QString &path);
    Q_INVOKABLE bool savePatchToFile(const QString &path);

    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();
    Q_INVOKABLE void clearError();

    // Serialization in eurorack-js Patch Schema v3.
    QByteArray serializePatchJson() const;
    bool loadPatchJson(const QByteArray &jsonBytes, const QString &displayName = {},
                       const QString &filePath = {}, QString *errorOut = nullptr);

    // Useful in tests for offline rendering without audio hardware.
    void renderOfflineFrames(float *stereoOut, int frameCount);
    void flushBackgroundIo();
    bool setRecorderOutputPath(const QString &moduleId, const QString &filePath);
    void refreshTelemetryNow();

signals:
    void catalogChanged();
    void rackChanged();
    void patchLoaded();
    void paramsChanged();
    void patchCodeChanged();
    void telemetryChanged();
    void ledsChanged();
    void moduleTracesChanged();
    void playingChanged();
    void audioConfigChanged();
    void dirtyChanged();
    void historyChanged();
    void patchMetaChanged();
    void patchLibrariesChanged();
    void statusChanged();
    void selectionChanged();
    void cablesDimmedChanged();
    void windowActiveChanged();
    void scriptStatusChanged();
    void midiChanged();
    void rackRevisionChanged();
    void socketProbeChanged();
    void socketDiagnosticsChanged();
    void analysisChanged();
    void agentActivityChanged();
    void agentCaptionChanged();

private:
    struct FactoryPatch {
        QString name;
        QString description;
        eurorack::RackTopology topology;
        QString category = QStringLiteral("Starter");
    };

    struct UserLibraryPatch {
        QString name;
        QString description;
        QString category;
        QString filePath;
        QString libraryDir;
        QString moduleTypes;
        int moduleCount = 0;
        int cableCount = 0;
    };

    void initFactoryPatches();
    void loadSettings();
    bool saveSettings() const;
    void scanPatchLibraries();
    void updatePatchLibraryWatchers();
    bool parsePatchStateObject(const QJsonObject &root, eurorack::RackTopology *outTopology,
                               QString *errorOut) const;
    void pushHistorySnapshot();
    void invalidateTopologyCaches();
    void notifyRackChanged();
    void rebuildModuleParamsCache();
    void restoreTopology(const eurorack::RackTopology &topology);
    void updateDirtyState();
    void updateTelemetryTimer();
    void setError(const QString &message);
    void setStatus(const QString &message);
    QString generateModuleId(const QString &typeId) const;
    void normalizeRowIndices(eurorack::RackTopology &topology) const;

    void handleMidiControlChange(int channel, int controller, int value);
    void handleMidiNoteActivity(int channel, int note, int velocity, bool isNoteOn);

    eurorack::PluginRegistry m_registry;
    eurorack::MidiService m_midi;
    eurorack::RackEngine m_engine;
    eurorack::AudioOutputBackend m_audio;
    FilePicker *m_filePicker = nullptr;

    eurorack::RackTopology m_topology;
    QList<FactoryPatch> m_factoryPatches;
    QString m_settingsPath;
    QStringList m_patchLibraryDirs;
    QHash<QString, int> m_patchLibraryCounts;
    QList<UserLibraryPatch> m_userLibraryPatches;
    struct CachedLibraryFile {
        qint64 mtimeMs = 0;
        qint64 size = 0;
        QString libraryDir;
        QString category;
        bool valid = false;
        UserLibraryPatch patch;
    };
    QHash<QString, CachedLibraryFile> m_libraryFileCache;
    QFileSystemWatcher m_libraryWatcher;
    QTimer m_libraryRefreshDebounce;
    QList<eurorack::RackTopology> m_history;
    int m_historyIndex = -1;

    QByteArray m_savedCanonicalJson;
    bool m_dirty = false;
    QString m_patchName;
    QString m_currentFilePath;
    QString m_selectedModuleId;
    QStringList m_selectedModuleIds;
    QString m_selectionAnchorId;
    int m_activePasteRow = 1;
    QString m_statusMessage;
    QString m_errorMessage;
    bool m_cablesDimmed = false;
    bool m_windowActive = true;
    int m_rowCount = 2;
    QString m_scriptStatus;
    bool m_scriptHasError = false;
    QString m_scriptDiagnostics;
    bool m_midiLearnActive = false;
    QString m_midiLearnTarget;
    QString m_lastMidiActivity;
    int m_rackRevision = 1;

    // Socket voltage probe state (400 ms peak hold matching eurorack-js/src/js/audio/socket-probe.js).
    bool m_socketTooltipsEnabled = true;
    QString m_hoveredModId;
    QString m_hoveredPortId;
    bool m_hoveredIsOutput = false;
    QString m_hoveredSpecLine;
    QString m_hoveredSignalType;
    QString m_socketProbeText;
    bool m_socketProbeClipping = false;
    double m_probeHoldMin = 0.0;
    double m_probeHoldMax = 0.0;
    qint64 m_probeHoldMinAt = 0;
    qint64 m_probeHoldMaxAt = 0;
    qint64 m_probeClipAt = 0;
    QString m_probeClipReason;
    bool m_probeHasHold = false;

    // Background offline IN/OUT socket clipping & signal diagnostics (Code panel Diagnostics tab).
    QVariantList m_socketDiagnostics;
    int m_socketClippedCount = 0;
    bool m_socketScanRunning = false;
    bool m_socketScanStale = false;
    bool m_socketScanCompleted = false;
    QString m_socketScanStatus;
    quint64 m_socketScanGeneration = 0;
    class QThread *m_socketScanThread = nullptr;

    // Native C++ audio analysis & MCP activity/presentation state.
    bool m_analysisRunning = false;
    double m_analysisProgress = 0.0;
    QVariantMap m_analysisReport;
    QString m_analysisJson;
    QString m_analysisStatus;
    QVariantList m_agentActivity;
    QString m_agentCaption;
    QString m_agentHighlightModuleId;

    bool m_playing = false;

    QTimer m_telemetryTimer;
    QVariantMap m_moduleParams;
    QVariantMap m_leds;
    QVariantMap m_moduleTraces;
    bool m_hasAnalyzerModules = false;
    bool m_hasBackgroundIoModules = false;
    int m_lastRenderLoadPercent = -1;
    int m_lastXrunCount = -1;
    double m_masterPeakL = 0.0;
    double m_masterPeakR = 0.0;
    QVariantList m_masterWave;

    mutable bool m_modulesCacheDirty = true;
    mutable QVariantList m_cachedModules;
    mutable bool m_cablesCacheDirty = true;
    mutable QVariantList m_cachedCables;
    mutable bool m_diagnosticsDirty = true;
    mutable eurorack::DiagnosticReport m_cachedDiagnostics;
};
