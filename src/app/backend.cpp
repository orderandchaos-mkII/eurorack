#include "backend.h"
#include "patchscript.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int kMaxHistory = 64;
constexpr qint64 kProbeClipHoldMs = 1500;

QString formatSignedVolts(double v) {
    const double c = std::abs(v) < 0.005 ? 0.0 : v;
    return QStringLiteral("%1%2V")
        .arg(c < 0.0 ? QStringLiteral("-") : QStringLiteral("+"))
        .arg(std::abs(c), 0, 'f', 2);
}

QVariantMap makeDiagRow(const QString &tag, const QString &severity, const QString &direction,
                        const QString &moduleId, const QString &socketLabel,
                        const QString &rangeText, const QString &detailText) {
    return QVariantMap{
        {QStringLiteral("tag"), tag},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("direction"), direction},
        {QStringLiteral("moduleId"), moduleId},
        {QStringLiteral("socket"), socketLabel},
        {QStringLiteral("range"), rangeText},
        {QStringLiteral("detail"), detailText}
    };
}

QString moduleIdFromPortLabel(const QString &label) {
    const qsizetype dot = label.indexOf(QLatin1Char('.'));
    return dot > 0 ? label.left(dot) : label;
}

QVariantList buildSocketDiagnosticRows(const QJsonObject &report, int *outClippedCount) {
    QVariantList rows;
    const QJsonArray clipped = report.value(QStringLiteral("clippedPorts")).toArray();
    if (outClippedCount)
        *outClippedCount = static_cast<int>(clipped.size());

    for (const QJsonValue &val : clipped) {
        const QJsonObject c = val.toObject();
        const QString dir = c.value(QStringLiteral("direction")).toString();
        const QString port = c.value(QStringLiteral("port")).toString();
        const QString modId = c.value(QStringLiteral("moduleId")).toString();
        const double mn = c.value(QStringLiteral("minV")).toDouble();
        const double mx = c.value(QStringLiteral("maxV")).toDouble();
        const double limMin = c.value(QStringLiteral("limitMinV")).toDouble(-5.0);
        const double limMax = c.value(QStringLiteral("limitMaxV")).toDouble(5.0);
        const qint64 smp = c.value(QStringLiteral("clippedSamples")).toInteger();
        const QString reason = c.value(QStringLiteral("reason")).toString();
        const QString limStr = (std::abs(limMin + limMax) < 0.01)
                                   ? QStringLiteral("±%1V").arg(limMax, 0, 'f', 0)
                                   : QStringLiteral("%1..%2V").arg(limMin, 0, 'f', 0).arg(limMax, 0, 'f', 0);
        const QString range = QStringLiteral("%1..%2").arg(formatSignedVolts(mn), formatSignedVolts(mx));
        const QString detail = QStringLiteral("limit %1 · %2 smp · %3").arg(limStr).arg(smp).arg(reason);
        rows.append(makeDiagRow(QStringLiteral("CLIP"), QStringLiteral("error"), dir, modId, port, range, detail));
    }

    for (const QJsonValue &val : report.value(QStringLiteral("nonFinitePorts")).toArray()) {
        const QString port = val.toString();
        rows.append(makeDiagRow(QStringLiteral("NAN"), QStringLiteral("error"), QStringLiteral("sig"),
                                moduleIdFromPortLabel(port), port, QStringLiteral("NaN/Inf"),
                                QStringLiteral("non-finite voltage detected")));
    }

    for (const QJsonValue &val : report.value(QStringLiteral("wildPitchPorts")).toArray()) {
        const QString port = val.toString();
        rows.append(makeDiagRow(QStringLiteral("PITCH"), QStringLiteral("warn"), QStringLiteral("out"),
                                moduleIdFromPortLabel(port), port, QStringLiteral("> ±3.2V"),
                                QStringLiteral("wild vOct/root swing (> 3.2 oct)")));
    }

    for (const QJsonValue &val : report.value(QStringLiteral("unroutedOutputs")).toArray()) {
        const QJsonObject u = val.toObject();
        const QString port = u.value(QStringLiteral("port")).toString();
        const QString modId = u.value(QStringLiteral("moduleId")).toString();
        const double rms = u.value(QStringLiteral("rmsV")).toDouble();
        rows.append(makeDiagRow(QStringLiteral("ROUTE"), QStringLiteral("warn"), QStringLiteral("out"),
                                modId, port, QStringLiteral("RMS %1V").arg(rms, 0, 'f', 2),
                                QStringLiteral("active audio has no path to OUT")));
    }

    for (const QJsonValue &val : report.value(QStringLiteral("deadPorts")).toArray()) {
        const QString port = val.toString();
        rows.append(makeDiagRow(QStringLiteral("DEAD"), QStringLiteral("info"), QStringLiteral("out"),
                                moduleIdFromPortLabel(port), port, QStringLiteral("0.00V"),
                                QStringLiteral("silent across scan window")));
    }
    return rows;
}

QVariantMap controlToVariant(const eurorack::ControlDef &ctrl) {
    QVariantMap map;
    map.insert(QStringLiteral("id"), ctrl.id);
    map.insert(QStringLiteral("label"), ctrl.label);
    map.insert(QStringLiteral("param"), ctrl.param);
    map.insert(QStringLiteral("min"), ctrl.min);
    map.insert(QStringLiteral("max"), ctrl.max);
    map.insert(QStringLiteral("defaultValue"), ctrl.defaultValue);
    map.insert(QStringLiteral("step"), ctrl.step);
    map.insert(QStringLiteral("small"), ctrl.small);
    map.insert(QStringLiteral("momentary"), ctrl.momentary);
    map.insert(QStringLiteral("positions"), ctrl.positions);
    QVariantList vals;
    for (double v : ctrl.values)
        vals.append(v);
    map.insert(QStringLiteral("values"), vals);
    return map;
}

QVariantMap portToVariant(const eurorack::PortDef &raw, bool isInput) {
    const eurorack::PortDef port = eurorack::PluginRegistry::normalizePort(raw, isInput);
    QVariantMap map;
    map.insert(QStringLiteral("id"), port.id);
    map.insert(QStringLiteral("label"), port.label);
    map.insert(QStringLiteral("port"), port.port);
    map.insert(QStringLiteral("signal"), eurorack::signalTypeName(port.signal));
    map.insert(QStringLiteral("minVoltage"), port.minVoltage);
    map.insert(QStringLiteral("maxVoltage"), port.maxVoltage);
    map.insert(QStringLiteral("normalVoltage"), port.normalVoltage);
    return map;
}

eurorack::ModulePlacement makePlacement(const QString &id, const QString &type, int row, int index,
                                        const QHash<QString, double> &params = {}) {
    eurorack::ModulePlacement p;
    p.id = id;
    p.type = type;
    p.row = row;
    p.index = index;
    p.params = params;
    return p;
}

eurorack::CableConnection makeCable(const QString &fromMod, const QString &fromPort,
                                    const QString &toMod, const QString &toPort) {
    return {fromMod, fromPort, toMod, toPort};
}

} // namespace

Backend::Backend(FilePicker *filePicker, bool loadUserPlugins, QObject *parent,
                 const QString &settingsPath)
    : QObject(parent),
      m_registry(static_cast<int>(eurorack::kDefaultSampleRate), eurorack::kBlockSize, this),
      m_midi(loadUserPlugins, this),
      m_engine(&m_registry, &m_midi, static_cast<int>(eurorack::kDefaultSampleRate), eurorack::kBlockSize),
      m_audio(&m_engine),
      m_filePicker(filePicker),
      m_settingsPath(settingsPath) {
    QString coreError;
    eurorack::registerCorePlugin(m_registry, &coreError);

    if (loadUserPlugins) {
        QStringList candidateDirs;
        const QString appDir = QCoreApplication::applicationDirPath();
        if (!appDir.isEmpty()) {
            candidateDirs.append(appDir + QStringLiteral("/plugins"));
            candidateDirs.append(QDir::cleanPath(appDir + QStringLiteral("/../share/eurorack/plugins")));
        }
        const QStringList dataDirs = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
        for (const QString &base : dataDirs)
            candidateDirs.append(base + QStringLiteral("/eurorack/plugins"));

        QSet<QString> visited;
        for (const QString &dirPath : candidateDirs) {
            const QFileInfo fi(dirPath);
            if (!fi.exists() || !fi.isDir())
                continue;
            const QString canon = fi.canonicalFilePath();
            if (canon.isEmpty() || visited.contains(canon))
                continue;
            visited.insert(canon);
            m_registry.loadPluginsFromDirectory(canon);
        }

        if (m_settingsPath.isEmpty()) {
            const QString cfgDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
            if (!cfgDir.isEmpty())
                m_settingsPath = cfgDir + QStringLiteral("/settings.json");
        }
    }

    connect(&m_registry, &eurorack::PluginRegistry::pluginRegistered, this, &Backend::catalogChanged);
    connect(&m_registry, &eurorack::PluginRegistry::pluginUnregistered, this, &Backend::catalogChanged);
    connect(this, &Backend::rackChanged, this, &Backend::patchCodeChanged);
    connect(this, &Backend::rackChanged, this, [this] {
        ++m_rackRevision;
        emit rackRevisionChanged();
        if (m_analysisRunning)
            cancelAudioAnalysis();
        if (m_socketScanCompleted || !m_socketDiagnostics.isEmpty()) {
            m_socketScanStale = true;
            m_socketScanStatus = tr("Patch changed — click Scan Sockets to refresh.");
            emit socketDiagnosticsChanged();
        }
    });
    connect(this, &Backend::paramsChanged, this, [this] {
        ++m_rackRevision;
        emit rackRevisionChanged();
        if (m_socketScanCompleted && !m_socketScanStale) {
            m_socketScanStale = true;
            m_socketScanStatus = tr("Parameters changed — click Scan Sockets to refresh.");
            emit socketDiagnosticsChanged();
        }
    });
    connect(&m_midi, &eurorack::MidiService::controlChangeReceived, this, &Backend::handleMidiControlChange);
    connect(&m_midi, &eurorack::MidiService::noteActivity, this, &Backend::handleMidiNoteActivity);
    connect(&m_midi, &eurorack::MidiService::connectionChanged, this, &Backend::midiChanged);

    if (m_filePicker) {
        connect(m_filePicker, &FilePicker::openSelected, this, [this](const QUrl &url) {
            const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
            loadPatchFromFile(path);
        });
        connect(m_filePicker, &FilePicker::saveSelected, this, [this](const QUrl &url) {
            const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
            savePatchToFile(path);
        });
        connect(m_filePicker, &FilePicker::folderSelected, this, [this](const QUrl &url) {
            const QString path = url.isLocalFile() ? url.toLocalFile() : url.toString();
            addPatchLibraryDir(path);
        });
        connect(m_filePicker, &FilePicker::failed, this, &Backend::setError);
    }

    m_libraryRefreshDebounce.setSingleShot(true);
    m_libraryRefreshDebounce.setInterval(200);
    connect(&m_libraryRefreshDebounce, &QTimer::timeout, this, &Backend::refreshPatchLibraries);
    connect(&m_libraryWatcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &) {
        m_libraryRefreshDebounce.start();
    });

    m_masterWave.reserve(128);
    for (int i = 0; i < 128; ++i)
        m_masterWave.append(0.0);

    m_telemetryTimer.setInterval(40);
    connect(&m_telemetryTimer, &QTimer::timeout, this, [this]() {
        if (!m_windowActive) {
            m_engine.flushBackgroundIo();
            return;
        }
        refreshTelemetryNow();
    });

    initFactoryPatches();
    if (!m_settingsPath.isEmpty())
        loadSettings();
    loadFactoryPatch(0);
}

Backend::~Backend() {
    ++m_socketScanGeneration;
    if (m_socketScanThread) {
        m_socketScanThread->disconnect(this);
        m_socketScanThread->wait();
        delete m_socketScanThread;
        m_socketScanThread = nullptr;
    }
    stopAudio();
}

void Backend::initFactoryPatches() {
    // 1. Sequenced Voice: full 6-module + OUT subtractive synth voice
    {
        eurorack::RackTopology topo;
        topo.modules = {
            makePlacement(QStringLiteral("clk_1"), QStringLiteral("clk"), 1, 0,
                          {{QStringLiteral("rate"), 0.32}, {QStringLiteral("pause"), 0.0}}),
            makePlacement(QStringLiteral("seq_1"), QStringLiteral("seq"), 1, 1,
                          {{QStringLiteral("step1"), 0.0},
                           {QStringLiteral("step2"), 0.25},
                           {QStringLiteral("step3"), 0.583},
                           {QStringLiteral("step4"), 0.833},
                           {QStringLiteral("step5"), 1.0},
                           {QStringLiteral("step6"), 0.583},
                           {QStringLiteral("step7"), 0.417},
                           {QStringLiteral("step8"), 0.25},
                           {QStringLiteral("gate1"), 1.0},
                           {QStringLiteral("gate2"), 1.0},
                           {QStringLiteral("gate3"), 1.0},
                           {QStringLiteral("gate4"), 1.0},
                           {QStringLiteral("gate5"), 1.0},
                           {QStringLiteral("gate6"), 0.0},
                           {QStringLiteral("gate7"), 1.0},
                           {QStringLiteral("gate8"), 1.0},
                           {QStringLiteral("length"), 8.0},
                           {QStringLiteral("range"), 0.0},
                           {QStringLiteral("direction"), 0.0}}),
            makePlacement(QStringLiteral("vco_1"), QStringLiteral("vco"), 1, 2,
                          {{QStringLiteral("coarse"), 0.34},
                           {QStringLiteral("fine"), 0.0},
                           {QStringLiteral("glide"), 12.0}}),
            makePlacement(QStringLiteral("vcf_1"), QStringLiteral("vcf"), 1, 3,
                          {{QStringLiteral("cutoff"), 0.36},
                           {QStringLiteral("resonance"), 0.42}}),
            makePlacement(QStringLiteral("adsr_1"), QStringLiteral("adsr"), 1, 4,
                          {{QStringLiteral("attack"), 0.05},
                           {QStringLiteral("decay"), 0.38},
                           {QStringLiteral("sustain"), 0.2},
                           {QStringLiteral("release"), 0.36}}),
            makePlacement(QStringLiteral("vca_1"), QStringLiteral("vca"), 1, 5,
                          {{QStringLiteral("ch1Gain"), 0.85},
                           {QStringLiteral("ch2Gain"), 0.8}}),
            makePlacement(QStringLiteral("out_1"), QStringLiteral("out"), 1, 6,
                          {{QStringLiteral("volume"), 0.78}}),
        };
        topo.cables = {
            makeCable(QStringLiteral("clk_1"), QStringLiteral("clock"), QStringLiteral("seq_1"), QStringLiteral("clock")),
            makeCable(QStringLiteral("seq_1"), QStringLiteral("cv"), QStringLiteral("vco_1"), QStringLiteral("vOct")),
            makeCable(QStringLiteral("seq_1"), QStringLiteral("gate"), QStringLiteral("adsr_1"), QStringLiteral("gate")),
            makeCable(QStringLiteral("vco_1"), QStringLiteral("ramp"), QStringLiteral("vcf_1"), QStringLiteral("audio")),
            makeCable(QStringLiteral("vcf_1"), QStringLiteral("lpf"), QStringLiteral("vca_1"), QStringLiteral("ch1In")),
            makeCable(QStringLiteral("adsr_1"), QStringLiteral("env"), QStringLiteral("vcf_1"), QStringLiteral("cutoffCV")),
            makeCable(QStringLiteral("adsr_1"), QStringLiteral("env"), QStringLiteral("vca_1"), QStringLiteral("ch1CV")),
            makeCable(QStringLiteral("vca_1"), QStringLiteral("ch1Out"), QStringLiteral("out_1"), QStringLiteral("L")),
            makeCable(QStringLiteral("vca_1"), QStringLiteral("ch1Out"), QStringLiteral("out_1"), QStringLiteral("R")),
        };
        m_factoryPatches.append({QStringLiteral("Sequenced Voice"),
                                 QStringLiteral("CLK → SEQ → VCO → VCF → VCA → OUT with ADSR modulation"),
                                 topo});
    }

    // 2. ADSR Pluck: direct port of eurorack-js Test - ADSR Envelope
    {
        eurorack::RackTopology topo;
        topo.modules = {
            makePlacement(QStringLiteral("clk"), QStringLiteral("clk"), 1, 0,
                          {{QStringLiteral("rate"), 0.24}, {QStringLiteral("pause"), 0.0}}),
            makePlacement(QStringLiteral("vco"), QStringLiteral("vco"), 1, 1,
                          {{QStringLiteral("coarse"), 0.4}, {QStringLiteral("fine"), 0.0}, {QStringLiteral("glide"), 5.0}}),
            makePlacement(QStringLiteral("adsr"), QStringLiteral("adsr"), 1, 2,
                          {{QStringLiteral("attack"), 0.073},
                           {QStringLiteral("decay"), 0.41},
                           {QStringLiteral("sustain"), 0.0},
                           {QStringLiteral("release"), 0.753}}),
            makePlacement(QStringLiteral("vca"), QStringLiteral("vca"), 1, 3,
                          {{QStringLiteral("ch1Gain"), 0.8}, {QStringLiteral("ch2Gain"), 0.8}}),
            makePlacement(QStringLiteral("out"), QStringLiteral("out"), 1, 4,
                          {{QStringLiteral("volume"), 0.65}}),
        };
        topo.cables = {
            makeCable(QStringLiteral("clk"), QStringLiteral("clock"), QStringLiteral("adsr"), QStringLiteral("gate")),
            makeCable(QStringLiteral("adsr"), QStringLiteral("env"), QStringLiteral("vca"), QStringLiteral("ch1CV")),
            makeCable(QStringLiteral("vco"), QStringLiteral("ramp"), QStringLiteral("vca"), QStringLiteral("ch1In")),
            makeCable(QStringLiteral("vca"), QStringLiteral("ch1Out"), QStringLiteral("out"), QStringLiteral("L")),
            makeCable(QStringLiteral("vca"), QStringLiteral("ch1Out"), QStringLiteral("out"), QStringLiteral("R")),
        };
        m_factoryPatches.append({QStringLiteral("ADSR Envelope"),
                                 QStringLiteral("Clocked ADSR shaping a raw VCO sawtooth through VCA"),
                                 topo});
    }

    // 3. Resonant Acid: pulse + ladder filter sweep with pendulum sequencer
    {
        eurorack::RackTopology topo;
        topo.modules = {
            makePlacement(QStringLiteral("clk_1"), QStringLiteral("clk"), 1, 0,
                          {{QStringLiteral("rate"), 0.35}, {QStringLiteral("pause"), 0.0}}),
            makePlacement(QStringLiteral("seq_1"), QStringLiteral("seq"), 1, 1,
                          {{QStringLiteral("step1"), 0.0},
                           {QStringLiteral("step2"), 0.167},
                           {QStringLiteral("step3"), 0.5},
                           {QStringLiteral("step4"), 0.75},
                           {QStringLiteral("step5"), 0.5},
                           {QStringLiteral("step6"), 0.25},
                           {QStringLiteral("length"), 6.0},
                           {QStringLiteral("range"), 1.0},
                           {QStringLiteral("direction"), 4.0}}),
            makePlacement(QStringLiteral("vco_1"), QStringLiteral("vco"), 1, 2,
                          {{QStringLiteral("coarse"), 0.28}, {QStringLiteral("fine"), 0.0}, {QStringLiteral("glide"), 24.0}}),
            makePlacement(QStringLiteral("vcf_1"), QStringLiteral("vcf"), 1, 3,
                          {{QStringLiteral("cutoff"), 0.28}, {QStringLiteral("resonance"), 0.78}}),
            makePlacement(QStringLiteral("adsr_1"), QStringLiteral("adsr"), 1, 4,
                          {{QStringLiteral("attack"), 0.02},
                           {QStringLiteral("decay"), 0.32},
                           {QStringLiteral("sustain"), 0.1},
                           {QStringLiteral("release"), 0.25}}),
            makePlacement(QStringLiteral("vca_1"), QStringLiteral("vca"), 1, 5,
                          {{QStringLiteral("ch1Gain"), 0.85}, {QStringLiteral("ch2Gain"), 0.8}}),
            makePlacement(QStringLiteral("out_1"), QStringLiteral("out"), 1, 6,
                          {{QStringLiteral("volume"), 0.75}}),
        };
        topo.cables = {
            makeCable(QStringLiteral("clk_1"), QStringLiteral("clock"), QStringLiteral("seq_1"), QStringLiteral("clock")),
            makeCable(QStringLiteral("seq_1"), QStringLiteral("cv"), QStringLiteral("vco_1"), QStringLiteral("vOct")),
            makeCable(QStringLiteral("seq_1"), QStringLiteral("gate"), QStringLiteral("adsr_1"), QStringLiteral("gate")),
            makeCable(QStringLiteral("vco_1"), QStringLiteral("pulse"), QStringLiteral("vcf_1"), QStringLiteral("audio")),
            makeCable(QStringLiteral("adsr_1"), QStringLiteral("env"), QStringLiteral("vcf_1"), QStringLiteral("cutoffCV")),
            makeCable(QStringLiteral("adsr_1"), QStringLiteral("env"), QStringLiteral("vca_1"), QStringLiteral("ch1CV")),
            makeCable(QStringLiteral("vcf_1"), QStringLiteral("lpf"), QStringLiteral("vca_1"), QStringLiteral("ch1In")),
            makeCable(QStringLiteral("vca_1"), QStringLiteral("ch1Out"), QStringLiteral("out_1"), QStringLiteral("L")),
            makeCable(QStringLiteral("vca_1"), QStringLiteral("ch1Out"), QStringLiteral("out_1"), QStringLiteral("R")),
        };
        m_factoryPatches.append({QStringLiteral("Resonant Acid"),
                                 QStringLiteral("Pendulum sequence driving a resonant ladder filter sweep"),
                                 topo});
    }

    // 4. MIDI Synth: play VCO -> VCF -> VCA -> OUT from a MIDI keyboard or virtual keys
    {
        eurorack::RackTopology topo;
        topo.modules = {
            makePlacement(QStringLiteral("midi_1"), QStringLiteral("midi-cv"), 1, 0,
                          {{QStringLiteral("channel"), 0.0},
                           {QStringLiteral("transpose"), 0.0},
                           {QStringLiteral("bendRange"), 2.0},
                           {QStringLiteral("legato"), 0.0}}),
            makePlacement(QStringLiteral("vco_1"), QStringLiteral("vco"), 1, 1,
                          {{QStringLiteral("coarse"), 0.48},
                           {QStringLiteral("fine"), 0.0},
                           {QStringLiteral("glide"), 6.0}}),
            makePlacement(QStringLiteral("vcf_1"), QStringLiteral("vcf"), 1, 2,
                          {{QStringLiteral("cutoff"), 0.34},
                           {QStringLiteral("resonance"), 0.38}}),
            makePlacement(QStringLiteral("adsr_1"), QStringLiteral("adsr"), 1, 3,
                          {{QStringLiteral("attack"), 0.03},
                           {QStringLiteral("decay"), 0.32},
                           {QStringLiteral("sustain"), 0.55},
                           {QStringLiteral("release"), 0.38}}),
            makePlacement(QStringLiteral("vca_1"), QStringLiteral("vca"), 1, 4,
                          {{QStringLiteral("ch1Gain"), 0.85},
                           {QStringLiteral("ch2Gain"), 0.8}}),
            makePlacement(QStringLiteral("out_1"), QStringLiteral("out"), 1, 5,
                          {{QStringLiteral("volume"), 0.78}}),
        };
        topo.cables = {
            makeCable(QStringLiteral("midi_1"), QStringLiteral("pitch"), QStringLiteral("vco_1"), QStringLiteral("vOct")),
            makeCable(QStringLiteral("midi_1"), QStringLiteral("gate"), QStringLiteral("adsr_1"), QStringLiteral("gate")),
            makeCable(QStringLiteral("vco_1"), QStringLiteral("ramp"), QStringLiteral("vcf_1"), QStringLiteral("audio")),
            makeCable(QStringLiteral("adsr_1"), QStringLiteral("env"), QStringLiteral("vcf_1"), QStringLiteral("cutoffCV")),
            makeCable(QStringLiteral("adsr_1"), QStringLiteral("env"), QStringLiteral("vca_1"), QStringLiteral("ch1CV")),
            makeCable(QStringLiteral("vcf_1"), QStringLiteral("lpf"), QStringLiteral("vca_1"), QStringLiteral("ch1In")),
            makeCable(QStringLiteral("vca_1"), QStringLiteral("ch1Out"), QStringLiteral("out_1"), QStringLiteral("L")),
            makeCable(QStringLiteral("vca_1"), QStringLiteral("ch1Out"), QStringLiteral("out_1"), QStringLiteral("R")),
        };
        m_factoryPatches.append({QStringLiteral("MIDI Synth"),
                                 QStringLiteral("Monophonic MIDI-CV voice for ALSA MIDI keyboards"),
                                 topo});
    }

    // 5. Empty Rack
    {
        eurorack::RackTopology topo;
        topo.modules = {
            makePlacement(QStringLiteral("out_1"), QStringLiteral("out"), 1, 0,
                          {{QStringLiteral("volume"), 0.8}}),
        };
        m_factoryPatches.append({QStringLiteral("Empty Rack"),
                                 QStringLiteral("Blank rack with stereo output module"),
                                 topo});
    }

    // 6. Studio Showcase: Euclid + Turing + Quant + Analog VCF + Shimmer + Scope + Spectrum + DB + Joystick
    {
        eurorack::RackTopology topo;
        topo.modules = {
            makePlacement(QStringLiteral("clk_1"), QStringLiteral("clk"), 1, 0,
                          {{QStringLiteral("rate"), 0.34}}),
            makePlacement(QStringLiteral("euclid_1"), QStringLiteral("euclid"), 1, 1,
                          {{QStringLiteral("length"), 8.0}, {QStringLiteral("hits"), 5.0}}),
            makePlacement(QStringLiteral("turing_1"), QStringLiteral("turing"), 1, 2,
                          {{QStringLiteral("lock"), 0.85}, {QStringLiteral("scale"), 0.4}}),
            makePlacement(QStringLiteral("quant_1"), QStringLiteral("quant"), 1, 3,
                          {{QStringLiteral("scale"), 11.0}}),
            makePlacement(QStringLiteral("vco_1"), QStringLiteral("vco"), 1, 4,
                          {{QStringLiteral("coarse"), 0.36}}),
            makePlacement(QStringLiteral("analog_vcf_1"), QStringLiteral("analog-vcf"), 1, 5,
                          {{QStringLiteral("cutoff"), 0.48}, {QStringLiteral("resonance"), 0.45}, {QStringLiteral("mode"), 1.0}}),
            makePlacement(QStringLiteral("lpg_1"), QStringLiteral("lpg"), 1, 6,
                          {{QStringLiteral("damp"), 0.35}, {QStringLiteral("tone"), 0.72}}),
            makePlacement(QStringLiteral("shimmer_1"), QStringLiteral("shimmer"), 1, 7,
                          {{QStringLiteral("decay"), 0.65}, {QStringLiteral("shimmer"), 0.4}, {QStringLiteral("mix"), 0.38}}),
            makePlacement(QStringLiteral("scope_1"), QStringLiteral("scope"), 2, 0, {}),
            makePlacement(QStringLiteral("spectrum_1"), QStringLiteral("spectrum"), 2, 1, {}),
            makePlacement(QStringLiteral("joystick_1"), QStringLiteral("joystick"), 2, 2,
                          {{QStringLiteral("x"), 0.25}, {QStringLiteral("y"), 0.4}}),
            makePlacement(QStringLiteral("db_1"), QStringLiteral("db"), 2, 3, {}),
            makePlacement(QStringLiteral("out_1"), QStringLiteral("out"), 2, 4,
                          {{QStringLiteral("volume"), 0.8}}),
        };
        topo.cables = {
            makeCable(QStringLiteral("clk_1"), QStringLiteral("clock"), QStringLiteral("euclid_1"), QStringLiteral("clock")),
            makeCable(QStringLiteral("clk_1"), QStringLiteral("clock"), QStringLiteral("turing_1"), QStringLiteral("clock")),
            makeCable(QStringLiteral("turing_1"), QStringLiteral("cv"), QStringLiteral("quant_1"), QStringLiteral("cv")),
            makeCable(QStringLiteral("quant_1"), QStringLiteral("cv"), QStringLiteral("vco_1"), QStringLiteral("vOct")),
            makeCable(QStringLiteral("vco_1"), QStringLiteral("ramp"), QStringLiteral("analog_vcf_1"), QStringLiteral("inL")),
            makeCable(QStringLiteral("joystick_1"), QStringLiteral("x"), QStringLiteral("analog_vcf_1"), QStringLiteral("cutoffCV")),
            makeCable(QStringLiteral("analog_vcf_1"), QStringLiteral("outL"), QStringLiteral("lpg_1"), QStringLiteral("audio")),
            makeCable(QStringLiteral("euclid_1"), QStringLiteral("trig"), QStringLiteral("lpg_1"), QStringLiteral("strike")),
            makeCable(QStringLiteral("lpg_1"), QStringLiteral("out"), QStringLiteral("shimmer_1"), QStringLiteral("inL")),
            makeCable(QStringLiteral("shimmer_1"), QStringLiteral("outL"), QStringLiteral("scope_1"), QStringLiteral("in1")),
            makeCable(QStringLiteral("shimmer_1"), QStringLiteral("outR"), QStringLiteral("scope_1"), QStringLiteral("in2")),
            makeCable(QStringLiteral("scope_1"), QStringLiteral("out1"), QStringLiteral("spectrum_1"), QStringLiteral("audio")),
            makeCable(QStringLiteral("spectrum_1"), QStringLiteral("out"), QStringLiteral("db_1"), QStringLiteral("L")),
            makeCable(QStringLiteral("scope_1"), QStringLiteral("out2"), QStringLiteral("db_1"), QStringLiteral("R")),
            makeCable(QStringLiteral("db_1"), QStringLiteral("outL"), QStringLiteral("out_1"), QStringLiteral("L")),
            makeCable(QStringLiteral("db_1"), QStringLiteral("outR"), QStringLiteral("out_1"), QStringLiteral("R")),
        };
        m_factoryPatches.append({QStringLiteral("Studio Showcase"),
                                 QStringLiteral("Euclid + Turing + Quant + Analog VCF + LPG + Shimmer + Scope + Spectrum + Joystick + DB"),
                                 topo,
                                 QStringLiteral("Starter")});
    }

    // Load all eurorack-js factory & module demo patches (excluding kaputt) from bundled JSON resource.
    QFile bundleFile(QStringLiteral(":/patches/eurorackjs_patches.json"));
    if (bundleFile.open(QIODevice::ReadOnly)) {
        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(bundleFile.readAll(), &parseErr);
        if (parseErr.error == QJsonParseError::NoError && doc.isArray()) {
            const QJsonArray arr = doc.array();
            for (const QJsonValue &val : arr) {
                if (!val.isObject())
                    continue;
                const QJsonObject obj = val.toObject();
                const QString name = obj.value(QStringLiteral("name")).toString();
                const QString category = obj.value(QStringLiteral("category")).toString(QStringLiteral("Module Demo"));
                const QString description = obj.value(QStringLiteral("description")).toString();
                const QJsonObject stateObj = obj.value(QStringLiteral("state")).toObject();
                eurorack::RackTopology topo;
                QString err;
                if (!parsePatchStateObject(stateObj, &topo, &err)) {
                    qWarning() << "Failed to load bundled patch" << name << ":" << err;
                    continue;
                }
                m_factoryPatches.append({name, description, topo, category});
            }
        } else {
            qWarning() << "Failed to parse bundled eurorackjs_patches.json:" << parseErr.errorString();
        }
    } else {
        qWarning() << "Could not open bundled resource :/patches/eurorackjs_patches.json";
    }
}

QVariantList Backend::catalog() const {
    QVariantList list;
    for (const eurorack::ModuleDefinition *def : m_registry.allModuleDefinitions()) {
        if (!def)
            continue;
        const QString pluginId = m_registry.pluginForModule(def->id);
        const eurorack::PluginManifest *plug = m_registry.plugin(pluginId);
        QVariantMap item;
        item.insert(QStringLiteral("id"), def->id);
        item.insert(QStringLiteral("name"), def->name);
        item.insert(QStringLiteral("hp"), def->hp);
        item.insert(QStringLiteral("category"), def->category);
        item.insert(QStringLiteral("colorToken"), def->colorToken);
        item.insert(QStringLiteral("pluginId"), pluginId);
        item.insert(QStringLiteral("pluginName"), plug ? plug->name : pluginId);
        item.insert(QStringLiteral("pluginVersion"), plug ? plug->version : QString());
        item.insert(QStringLiteral("inputCount"), def->ui.inputs.size());
        item.insert(QStringLiteral("outputCount"), def->ui.outputs.size());
        list.append(item);
    }
    return list;
}

QVariantList Backend::plugins() const {
    QVariantList list;
    for (const QString &pluginId : m_registry.pluginIds()) {
        const eurorack::PluginManifest *plug = m_registry.plugin(pluginId);
        if (!plug)
            continue;
        QStringList modNames;
        for (const eurorack::ModuleDefinition &m : plug->modules)
            modNames.append(m.name);
        QVariantMap item;
        item.insert(QStringLiteral("id"), plug->id);
        item.insert(QStringLiteral("name"), plug->name);
        item.insert(QStringLiteral("version"), plug->version);
        item.insert(QStringLiteral("apiVersion"), plug->apiVersion);
        item.insert(QStringLiteral("patchVersion"), plug->patchVersion);
        item.insert(QStringLiteral("moduleCount"), plug->modules.size());
        item.insert(QStringLiteral("modules"), modNames);
        list.append(item);
    }
    return list;
}

QVariantList Backend::modules() const {
    if (!m_modulesCacheDirty)
        return m_cachedModules;

    QVariantList list;
    list.reserve(m_topology.modules.size());
    QList<eurorack::ModulePlacement> sorted = m_topology.modules;
    std::sort(sorted.begin(), sorted.end(), [](const eurorack::ModulePlacement &a, const eurorack::ModulePlacement &b) {
        if (a.row != b.row)
            return a.row < b.row;
        if (a.index != b.index)
            return a.index < b.index;
        return a.id < b.id;
    });

    for (const eurorack::ModulePlacement &spec : sorted) {
        const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(spec.type);
        if (!def)
            continue;
        QVariantMap mod;
        mod.insert(QStringLiteral("id"), spec.id);
        mod.insert(QStringLiteral("type"), spec.type);
        mod.insert(QStringLiteral("name"), def->name);
        mod.insert(QStringLiteral("hp"), def->hp);
        mod.insert(QStringLiteral("category"), def->category);
        mod.insert(QStringLiteral("colorToken"), def->colorToken);
        mod.insert(QStringLiteral("pluginId"), m_registry.pluginForModule(def->id));
        mod.insert(QStringLiteral("row"), spec.row);
        mod.insert(QStringLiteral("index"), spec.index);
        mod.insert(QStringLiteral("isAudioOutput"), def->role == eurorack::ModuleRole::AudioOutput);
        mod.insert(QStringLiteral("staggeredSockets"), def->ui.staggeredSockets);
        mod.insert(QStringLiteral("staggeredKnobs"), def->ui.staggeredKnobs);
        mod.insert(QStringLiteral("leds"), def->ui.leds);

        QVariantList knobs, switches, buttons, inputs, outputs;
        QVariantMap params;
        for (const eurorack::ControlDef &k : def->ui.knobs) {
            knobs.append(controlToVariant(k));
            params.insert(k.param, spec.params.value(k.param, k.defaultValue));
        }
        for (const eurorack::ControlDef &s : def->ui.switches) {
            switches.append(controlToVariant(s));
            params.insert(s.param, spec.params.value(s.param, s.defaultValue));
        }
        for (const eurorack::ControlDef &b : def->ui.buttons) {
            buttons.append(controlToVariant(b));
            params.insert(b.param, spec.params.value(b.param, b.defaultValue));
        }
        for (const eurorack::PortDef &in : def->ui.inputs)
            inputs.append(portToVariant(in, true));
        for (const eurorack::PortDef &out : def->ui.outputs)
            outputs.append(portToVariant(out, false));

        mod.insert(QStringLiteral("knobs"), knobs);
        mod.insert(QStringLiteral("switches"), switches);
        mod.insert(QStringLiteral("buttons"), buttons);
        mod.insert(QStringLiteral("inputs"), inputs);
        mod.insert(QStringLiteral("outputs"), outputs);
        mod.insert(QStringLiteral("params"), params);
        list.append(mod);
    }
    m_cachedModules = list;
    m_modulesCacheDirty = false;
    return m_cachedModules;
}

QVariantList Backend::cables() const {
    if (!m_cablesCacheDirty)
        return m_cachedCables;

    QHash<QString, QString> typeById;
    typeById.reserve(m_topology.modules.size());
    for (const eurorack::ModulePlacement &m : m_topology.modules)
        typeById.insert(m.id, m.type);

    QVariantList list;
    list.reserve(m_topology.cables.size());
    for (int i = 0; i < m_topology.cables.size(); ++i) {
        const eurorack::CableConnection &c = m_topology.cables[i];
        QString signal = QStringLiteral("any");
        const auto typeIt = typeById.constFind(c.fromModule);
        if (typeIt != typeById.constEnd()) {
            if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(typeIt.value())) {
                for (const eurorack::PortDef &p : def->ui.outputs) {
                    if (p.port == c.fromPort) {
                        signal = eurorack::signalTypeName(p.signal);
                        break;
                    }
                }
            }
        }
        QVariantMap item;
        item.insert(QStringLiteral("id"),
                    QStringLiteral("%1.%2->%3.%4").arg(c.fromModule, c.fromPort, c.toModule, c.toPort));
        item.insert(QStringLiteral("fromModule"), c.fromModule);
        item.insert(QStringLiteral("fromPort"), c.fromPort);
        item.insert(QStringLiteral("toModule"), c.toModule);
        item.insert(QStringLiteral("toPort"), c.toPort);
        item.insert(QStringLiteral("signal"), signal);
        item.insert(QStringLiteral("colorIndex"), i % 6);
        list.append(item);
    }
    m_cachedCables = list;
    m_cablesCacheDirty = false;
    return m_cachedCables;
}

QVariantList Backend::factoryPatches() const {
    QVariantList list;
    list.reserve(m_factoryPatches.size());
    for (int i = 0; i < m_factoryPatches.size(); ++i) {
        const FactoryPatch &fp = m_factoryPatches[i];
        QStringList types;
        for (const eurorack::ModulePlacement &m : fp.topology.modules) {
            if (!types.contains(m.type))
                types.append(m.type);
        }
        QVariantMap item;
        item.insert(QStringLiteral("source"), QStringLiteral("factory"));
        item.insert(QStringLiteral("index"), i);
        item.insert(QStringLiteral("filePath"), QString());
        item.insert(QStringLiteral("name"), fp.name);
        item.insert(QStringLiteral("category"), fp.category);
        item.insert(QStringLiteral("description"), fp.description);
        item.insert(QStringLiteral("moduleCount"), fp.topology.modules.size());
        item.insert(QStringLiteral("cableCount"), fp.topology.cables.size());
        item.insert(QStringLiteral("moduleTypes"), types.join(QLatin1Char(' ')));
        list.append(item);
    }
    return list;
}

QVariantList Backend::patchLibraryDirs() const {
    QVariantList list;
    list.reserve(m_patchLibraryDirs.size());
    for (const QString &dirPath : m_patchLibraryDirs) {
        const QFileInfo fi(dirPath);
        QVariantMap entry;
        entry.insert(QStringLiteral("path"), dirPath);
        entry.insert(QStringLiteral("name"), fi.fileName().isEmpty() ? dirPath : fi.fileName());
        entry.insert(QStringLiteral("exists"), fi.exists() && fi.isDir());
        entry.insert(QStringLiteral("patchCount"), m_patchLibraryCounts.value(dirPath, 0));
        list.append(entry);
    }
    return list;
}

QVariantList Backend::allPatches() const {
    QVariantList list;
    list.reserve(m_userLibraryPatches.size() + m_factoryPatches.size());
    for (const UserLibraryPatch &up : m_userLibraryPatches) {
        QVariantMap item;
        item.insert(QStringLiteral("source"), QStringLiteral("library"));
        item.insert(QStringLiteral("index"), -1);
        item.insert(QStringLiteral("filePath"), up.filePath);
        item.insert(QStringLiteral("libraryDir"), up.libraryDir);
        item.insert(QStringLiteral("name"), up.name);
        item.insert(QStringLiteral("category"), up.category);
        item.insert(QStringLiteral("description"), up.description);
        item.insert(QStringLiteral("moduleCount"), up.moduleCount);
        item.insert(QStringLiteral("cableCount"), up.cableCount);
        item.insert(QStringLiteral("moduleTypes"), up.moduleTypes);
        list.append(item);
    }
    const QVariantList factory = factoryPatches();
    for (const QVariant &v : factory)
        list.append(v);
    return list;
}

void Backend::loadSettings() {
    if (m_settingsPath.isEmpty())
        return;
    QFile file(m_settingsPath);
    if (!file.open(QIODevice::ReadOnly))
        return;
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return;

    const QJsonArray dirs = doc.object().value(QStringLiteral("patchLibraryDirs")).toArray();
    m_patchLibraryDirs.clear();
    for (const QJsonValue &v : dirs) {
        const QString p = QDir::cleanPath(v.toString().trimmed());
        if (!p.isEmpty() && !m_patchLibraryDirs.contains(p))
            m_patchLibraryDirs.append(p);
    }
    updatePatchLibraryWatchers();
    scanPatchLibraries();
    emit patchLibrariesChanged();
}

bool Backend::saveSettings() const {
    if (m_settingsPath.isEmpty())
        return true;
    const QFileInfo fi(m_settingsPath);
    QDir().mkpath(fi.absolutePath());

    QJsonArray dirs;
    for (const QString &p : m_patchLibraryDirs)
        dirs.append(p);
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("patchLibraryDirs"), dirs);

    QSaveFile file(m_settingsPath);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return file.write(payload) == payload.size() && file.commit();
}

void Backend::updatePatchLibraryWatchers() {
    const QStringList existing = m_libraryWatcher.directories();
    if (!existing.isEmpty())
        m_libraryWatcher.removePaths(existing);
    for (const QString &dirPath : m_patchLibraryDirs) {
        if (QDir(dirPath).exists())
            m_libraryWatcher.addPath(dirPath);
    }
}

void Backend::scanPatchLibraries() {
    m_userLibraryPatches.clear();
    m_patchLibraryCounts.clear();

    static const QRegularExpression kJsModuleRe(QStringLiteral(R"(\.module\s*\(\s*['"]([^'"]+)['"]\s*,\s*['"]([^'"]+)['"])"));
    static const QRegularExpression kJsConnectRe(QStringLiteral(R"(\.connect\s*\()"));

    for (const QString &dirPath : m_patchLibraryDirs) {
        const QFileInfo dirInfo(dirPath);
        if (!dirInfo.exists() || !dirInfo.isDir()) {
            m_patchLibraryCounts.insert(dirPath, 0);
            continue;
        }
        const QString folderLabel = dirInfo.fileName().isEmpty() ? dirPath : dirInfo.fileName();
        QList<UserLibraryPatch> found;

        QDirIterator it(dirPath, {QStringLiteral("*.json"), QStringLiteral("*.js")},
                        QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString filePath = it.next();
            const QFileInfo fi(filePath);
            if (fi.fileName().compare(QStringLiteral("index.json"), Qt::CaseInsensitive) == 0)
                continue;

            const QString absPath = fi.absoluteFilePath();
            const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
            const qint64 fsize = fi.size();
            const auto cacheIt = m_libraryFileCache.constFind(absPath);
            if (cacheIt != m_libraryFileCache.constEnd()
                && cacheIt->mtimeMs == mtimeMs
                && cacheIt->size == fsize
                && cacheIt->libraryDir == dirPath
                && cacheIt->category == folderLabel) {
                if (cacheIt->valid)
                    found.append(cacheIt->patch);
                continue;
            }

            CachedLibraryFile cached;
            cached.mtimeMs = mtimeMs;
            cached.size = fsize;
            cached.libraryDir = dirPath;
            cached.category = folderLabel;
            cached.valid = false;

            QFile f(filePath);
            if (!f.open(QIODevice::ReadOnly)) {
                m_libraryFileCache.insert(absPath, cached);
                continue;
            }
            const QByteArray raw = f.readAll();
            if (raw.isEmpty()) {
                m_libraryFileCache.insert(absPath, cached);
                continue;
            }

            UserLibraryPatch entry;
            entry.filePath = absPath;
            entry.libraryDir = dirPath;
            entry.category = folderLabel;
            entry.name = fi.completeBaseName();

            if (fi.suffix().compare(QStringLiteral("json"), Qt::CaseInsensitive) == 0) {
                QJsonParseError err;
                const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
                if (err.error != QJsonParseError::NoError || !doc.isObject()) {
                    m_libraryFileCache.insert(absPath, cached);
                    continue;
                }
                const QJsonObject root = doc.object();
                const QJsonObject state = root.contains(QStringLiteral("state")) && root.value(QStringLiteral("state")).isObject()
                                              ? root.value(QStringLiteral("state")).toObject()
                                              : root;
                if (!state.value(QStringLiteral("modules")).isArray()) {
                    m_libraryFileCache.insert(absPath, cached);
                    continue;
                }

                const QString jsonName = root.value(QStringLiteral("name")).toString().trimmed();
                if (!jsonName.isEmpty())
                    entry.name = jsonName;
                const QJsonArray mods = state.value(QStringLiteral("modules")).toArray();
                const QJsonArray cables = state.value(QStringLiteral("cables")).toArray();
                entry.moduleCount = mods.size();
                entry.cableCount = cables.size();

                QStringList types;
                for (const QJsonValue &mv : mods) {
                    const QString t = mv.toObject().value(QStringLiteral("type")).toString();
                    if (!t.isEmpty() && !types.contains(t))
                        types.append(t);
                }
                entry.moduleTypes = types.join(QLatin1Char(' '));
                const QString desc = root.value(QStringLiteral("description")).toString().trimmed();
                if (!desc.isEmpty()) {
                    entry.description = desc;
                } else {
                    const QString rel = QDir(dirPath).relativeFilePath(filePath);
                    entry.description = types.isEmpty()
                                            ? rel
                                            : types.mid(0, 6).join(QStringLiteral(" · "));
                }
                cached.valid = true;
                cached.patch = entry;
                m_libraryFileCache.insert(absPath, cached);
                found.append(entry);
            } else {
                const QString text = QString::fromUtf8(raw);
                if (!text.contains(QStringLiteral("patch(")) && !text.contains(QStringLiteral(".module("))) {
                    m_libraryFileCache.insert(absPath, cached);
                    continue;
                }
                QStringList types;
                int modCount = 0;
                auto mit = kJsModuleRe.globalMatch(text);
                while (mit.hasNext()) {
                    const auto m = mit.next();
                    ++modCount;
                    const QString t = m.captured(1);
                    if (!t.isEmpty() && !types.contains(t))
                        types.append(t);
                }
                int cabCount = 0;
                auto cit = kJsConnectRe.globalMatch(text);
                while (cit.hasNext()) {
                    cit.next();
                    ++cabCount;
                }
                entry.moduleCount = modCount;
                entry.cableCount = cabCount;
                entry.moduleTypes = types.join(QLatin1Char(' '));
                entry.description = types.isEmpty()
                                        ? QDir(dirPath).relativeFilePath(filePath)
                                        : types.mid(0, 6).join(QStringLiteral(" · "));
                cached.valid = true;
                cached.patch = entry;
                m_libraryFileCache.insert(absPath, cached);
                found.append(entry);
            }
        }

        std::sort(found.begin(), found.end(), [](const UserLibraryPatch &a, const UserLibraryPatch &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
        m_patchLibraryCounts.insert(dirPath, found.size());
        m_userLibraryPatches.append(found);
    }
}

void Backend::requestAddPatchLibraryDir() {
    if (!m_filePicker) {
        setError(tr("File picker is not available."));
        return;
    }
    m_filePicker->openFolder();
}

bool Backend::addPatchLibraryDir(const QString &dirPath) {
    const QFileInfo fi(dirPath.trimmed());
    if (!fi.exists() || !fi.isDir()) {
        setError(tr("Patch library folder does not exist."));
        return false;
    }
    const QString canonical = fi.canonicalFilePath().isEmpty() ? fi.absoluteFilePath() : fi.canonicalFilePath();
    if (!m_patchLibraryDirs.contains(canonical)) {
        m_patchLibraryDirs.append(canonical);
        if (!saveSettings()) {
            setError(tr("Could not save patch library settings."));
            return false;
        }
        updatePatchLibraryWatchers();
    }
    scanPatchLibraries();
    clearError();
    emit patchLibrariesChanged();
    return true;
}

bool Backend::removePatchLibraryDir(const QString &dirPath) {
    const int idx = m_patchLibraryDirs.indexOf(dirPath);
    if (idx < 0)
        return false;
    m_patchLibraryDirs.removeAt(idx);
    saveSettings();
    updatePatchLibraryWatchers();
    scanPatchLibraries();
    emit patchLibrariesChanged();
    return true;
}

void Backend::refreshPatchLibraries() {
    scanPatchLibraries();
    emit patchLibrariesChanged();
}

void Backend::setPatchName(const QString &name) {
    const QString trimmed = name.trimmed().isEmpty() ? QStringLiteral("Untitled") : name.trimmed();
    if (m_patchName == trimmed)
        return;
    m_patchName = trimmed;
    emit patchMetaChanged();
}

QString Backend::patchCode() const {
    return eurorack::formatPatchScript(m_topology, m_registry);
}

void Backend::addRackRow() {
    if (m_rowCount >= eurorack::kMaxRackRows)
        return;
    ++m_rowCount;
    notifyRackChanged();
}

void Backend::removeRackRow() {
    if (m_rowCount <= 1)
        return;
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.row >= m_rowCount) {
            setError(tr("Remove modules from the bottom row before removing it."));
            return;
        }
    }
    --m_rowCount;
    clearError();
    notifyRackChanged();
}

void Backend::setSelectedModuleId(const QString &moduleId) {
    QStringList nextIds;
    if (!moduleId.isEmpty())
        nextIds.append(moduleId);
    if (m_selectedModuleId == moduleId && m_selectedModuleIds == nextIds)
        return;
    m_selectedModuleId = moduleId;
    m_selectedModuleIds = nextIds;
    m_selectionAnchorId = moduleId;
    if (!moduleId.isEmpty()) {
        for (const eurorack::ModulePlacement &m : m_topology.modules) {
            if (m.id == moduleId) {
                m_activePasteRow = m.row;
                break;
            }
        }
    }
    emit selectionChanged();
}

void Backend::setActivePasteRow(int row) {
    const int clamped = std::clamp(row, 1, std::max(1, m_rowCount));
    if (m_activePasteRow == clamped)
        return;
    m_activePasteRow = clamped;
    emit selectionChanged();
}

void Backend::selectModule(const QString &moduleId, bool shiftHeld, bool ctrlHeld) {
    if (moduleId.isEmpty()) {
        clearSelection();
        return;
    }

    // Build rack-ordered list of module IDs (row asc, index asc) for Shift-click ranges.
    QList<eurorack::ModulePlacement> ordered = m_topology.modules;
    std::sort(ordered.begin(), ordered.end(), [](const eurorack::ModulePlacement &a,
                                                 const eurorack::ModulePlacement &b) {
        if (a.row != b.row)
            return a.row < b.row;
        if (a.index != b.index)
            return a.index < b.index;
        return a.id < b.id;
    });
    QStringList orderedIds;
    int clickedRow = 1;
    bool exists = false;
    for (const eurorack::ModulePlacement &m : ordered) {
        orderedIds.append(m.id);
        if (m.id == moduleId) {
            clickedRow = m.row;
            exists = true;
        }
    }
    if (!exists)
        return;

    if (shiftHeld && !m_selectionAnchorId.isEmpty() && orderedIds.contains(m_selectionAnchorId)) {
        const int start = static_cast<int>(orderedIds.indexOf(m_selectionAnchorId));
        const int end = static_cast<int>(orderedIds.indexOf(moduleId));
        const int lo = std::min(start, end);
        const int hi = std::max(start, end);
        QStringList next = ctrlHeld ? m_selectedModuleIds : QStringList{};
        for (int i = lo; i <= hi; ++i) {
            if (!next.contains(orderedIds[i]))
                next.append(orderedIds[i]);
        }
        m_selectedModuleIds = next;
        m_selectedModuleId = moduleId;
    } else if (ctrlHeld) {
        if (m_selectedModuleIds.contains(moduleId)) {
            m_selectedModuleIds.removeAll(moduleId);
            if (m_selectionAnchorId == moduleId)
                m_selectionAnchorId = m_selectedModuleIds.isEmpty() ? QString() : m_selectedModuleIds.last();
            m_selectedModuleId = m_selectedModuleIds.isEmpty() ? QString() : m_selectedModuleIds.last();
        } else {
            m_selectedModuleIds.append(moduleId);
            m_selectionAnchorId = moduleId;
            m_selectedModuleId = moduleId;
        }
    } else {
        m_selectedModuleIds = {moduleId};
        m_selectionAnchorId = moduleId;
        m_selectedModuleId = moduleId;
    }

    m_activePasteRow = clickedRow;
    emit selectionChanged();
}

void Backend::clearSelection(int targetRow) {
    const int nextRow = targetRow > 0 ? std::clamp(targetRow, 1, std::max(1, m_rowCount)) : m_activePasteRow;
    if (m_selectedModuleIds.isEmpty() && m_selectedModuleId.isEmpty() && m_activePasteRow == nextRow)
        return;
    m_selectedModuleIds.clear();
    m_selectedModuleId.clear();
    m_selectionAnchorId.clear();
    m_activePasteRow = nextRow;
    emit selectionChanged();
}

bool Backend::removeSelectedModules() {
    if (m_selectedModuleIds.isEmpty()) {
        if (!m_selectedModuleId.isEmpty())
            return removeModule(m_selectedModuleId);
        return false;
    }
    if (m_selectedModuleIds.size() == 1)
        return removeModule(m_selectedModuleIds.first());

    const QSet<QString> toRemove(m_selectedModuleIds.begin(), m_selectedModuleIds.end());
    eurorack::RackTopology next = m_topology;
    next.modules.removeIf([&](const eurorack::ModulePlacement &m) { return toRemove.contains(m.id); });
    next.cables.removeIf([&](const eurorack::CableConnection &c) {
        return toRemove.contains(c.fromModule) || toRemove.contains(c.toModule);
    });
    for (auto it = next.midiMappings.begin(); it != next.midiMappings.end();) {
        if (toRemove.contains(it.value().moduleId))
            it = next.midiMappings.erase(it);
        else
            ++it;
    }
    normalizeRowIndices(next);

    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    rebuildModuleParamsCache();
    clearError();
    clearSelection();
    pushHistorySnapshot();
    notifyRackChanged();
    emit paramsChanged();
    emit midiChanged();
    updateDirtyState();
    return true;
}

bool Backend::copySelectedModules() {
    if (m_selectedModuleIds.isEmpty())
        return false;

    const QSet<QString> sel(m_selectedModuleIds.begin(), m_selectedModuleIds.end());
    QList<eurorack::ModulePlacement> picked;
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (sel.contains(m.id))
            picked.append(m);
    }
    if (picked.isEmpty())
        return false;

    std::sort(picked.begin(), picked.end(), [](const eurorack::ModulePlacement &a,
                                               const eurorack::ModulePlacement &b) {
        if (a.row != b.row)
            return a.row < b.row;
        if (a.index != b.index)
            return a.index < b.index;
        return a.id < b.id;
    });

    QJsonArray modsArr;
    QJsonObject paramsObj;
    for (const eurorack::ModulePlacement &m : picked) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), m.id);
        obj.insert(QStringLiteral("type"), m.type);
        obj.insert(QStringLiteral("row"), m.row);
        obj.insert(QStringLiteral("index"), m.index);
        modsArr.append(obj);

        QJsonObject mp;
        for (auto it = m.params.constBegin(); it != m.params.constEnd(); ++it)
            mp.insert(it.key(), it.value());
        for (auto it = m.stateParams.constBegin(); it != m.stateParams.constEnd(); ++it)
            mp.insert(it.key(), it.value());
        paramsObj.insert(m.id, mp);
    }

    QJsonArray cablesArr;
    for (const eurorack::CableConnection &c : m_topology.cables) {
        if (sel.contains(c.fromModule) && sel.contains(c.toModule)) {
            QJsonObject obj;
            obj.insert(QStringLiteral("fromModule"), c.fromModule);
            obj.insert(QStringLiteral("fromPort"), c.fromPort);
            obj.insert(QStringLiteral("toModule"), c.toModule);
            obj.insert(QStringLiteral("toPort"), c.toPort);
            cablesArr.append(obj);
        }
    }

    QJsonObject patchObj;
    patchObj.insert(QStringLiteral("modules"), modsArr);
    patchObj.insert(QStringLiteral("cables"), cablesArr);
    patchObj.insert(QStringLiteral("params"), paramsObj);

    QJsonObject envelope;
    envelope.insert(QStringLiteral("schema"), QStringLiteral("eurorack-js/module-selection"));
    envelope.insert(QStringLiteral("version"), 1);
    envelope.insert(QStringLiteral("patch"), patchObj);

    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(QString::fromUtf8(QJsonDocument(envelope).toJson(QJsonDocument::Compact)));
    setStatus(tr("Copied %Ln modules.", "", static_cast<int>(picked.size())));
    return true;
}

bool Backend::pasteModules() {
    QClipboard *cb = QGuiApplication::clipboard();
    if (!cb)
        return false;
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(cb->text().toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("schema")).toString() != QStringLiteral("eurorack-js/module-selection")
        || root.value(QStringLiteral("version")).toInt() != 1) {
        return false;
    }

    const QJsonObject patchObj = root.value(QStringLiteral("patch")).toObject();
    const QJsonArray modsArr = patchObj.value(QStringLiteral("modules")).toArray();
    if (modsArr.isEmpty())
        return false;

    const QJsonObject paramsObj = patchObj.value(QStringLiteral("params")).toObject();
    const QJsonArray cablesArr = patchObj.value(QStringLiteral("cables")).toArray();

    eurorack::RackTopology next = m_topology;
    normalizeRowIndices(next);

    // Determine target row & insertion index (right after the last selected module, or activePasteRow).
    int targetRow = std::clamp(m_activePasteRow, 1, std::max(1, m_rowCount));
    int insertIndex = -1;
    if (!m_selectedModuleIds.isEmpty()) {
        const QSet<QString> sel(m_selectedModuleIds.begin(), m_selectedModuleIds.end());
        for (int r = 1; r <= m_rowCount; ++r) {
            int maxIdx = -1;
            for (const eurorack::ModulePlacement &m : next.modules) {
                if (m.row == r && sel.contains(m.id))
                    maxIdx = std::max(maxIdx, m.index);
            }
            if (maxIdx >= 0) {
                targetRow = r;
                insertIndex = maxIdx + 1;
                break;
            }
        }
    }

    QSet<QString> existingIds;
    for (const eurorack::ModulePlacement &m : next.modules)
        existingIds.insert(m.id);

    auto nextUniqueId = [&](const QString &typeId) {
        int n = 1;
        while (true) {
            QString candidate = QStringLiteral("%1_%2").arg(typeId).arg(n++);
            if (!existingIds.contains(candidate)) {
                existingIds.insert(candidate);
                return candidate;
            }
        }
    };

    auto rowHp = [&](int r) {
        int hp = 0;
        for (const eurorack::ModulePlacement &m : next.modules) {
            if (m.row == r) {
                if (const eurorack::ModuleDefinition *d = m_registry.moduleDefinition(m.type))
                    hp += d->hp;
            }
        }
        return hp;
    };

    QHash<QString, QString> idRemap;
    QStringList pastedIds;
    int curRow = targetRow;

    for (const QJsonValue &mv : modsArr) {
        const QJsonObject mObj = mv.toObject();
        const QString origId = mObj.value(QStringLiteral("id")).toString();
        const QString type = mObj.value(QStringLiteral("type")).toString();
        const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(type);
        if (!def)
            continue;

        // Find a row starting from curRow with enough free HP (auto-expanding up to kMaxRackRows).
        int placedRow = -1;
        for (int r = curRow; r <= eurorack::kMaxRackRows; ++r) {
            if (rowHp(r) + def->hp <= eurorack::kMaxHpPerRow) {
                placedRow = r;
                break;
            }
        }
        if (placedRow < 0) {
            setError(tr("Not enough rack space to paste all selected modules."));
            return false;
        }
        if (placedRow != curRow) {
            curRow = placedRow;
            insertIndex = -1;
        }
        if (placedRow > m_rowCount)
            m_rowCount = placedRow;

        eurorack::ModulePlacement placement;
        placement.id = nextUniqueId(type);
        placement.type = type;
        placement.row = placedRow;

        // Default params + copied overrides
        for (const eurorack::ControlDef &k : def->ui.knobs)
            placement.params.insert(k.param, k.defaultValue);
        for (const eurorack::ControlDef &s : def->ui.switches)
            placement.params.insert(s.param, s.defaultValue);
        for (const eurorack::ControlDef &b : def->ui.buttons)
            placement.params.insert(b.param, b.defaultValue);
        for (const eurorack::StateDef &st : def->ui.state)
            placement.stateParams.insert(st.param, st.defaultValue);
        const QJsonObject savedP = paramsObj.value(origId).toObject();
        for (auto it = savedP.constBegin(); it != savedP.constEnd(); ++it) {
            if (m_registry.isStateParam(type, it.key()))
                placement.stateParams.insert(it.key(), it.value());
            else if (it.value().isDouble())
                placement.params.insert(it.key(), it.value().toDouble());
        }

        if (insertIndex >= 0) {
            for (eurorack::ModulePlacement &existing : next.modules) {
                if (existing.row == placedRow && existing.index >= insertIndex)
                    existing.index += 1;
            }
            placement.index = insertIndex++;
        } else {
            int maxIdx = -1;
            for (const eurorack::ModulePlacement &existing : next.modules) {
                if (existing.row == placedRow)
                    maxIdx = std::max(maxIdx, existing.index);
            }
            placement.index = maxIdx + 1;
        }

        next.modules.append(placement);
        idRemap.insert(origId, placement.id);
        pastedIds.append(placement.id);
    }

    if (pastedIds.isEmpty())
        return false;

    for (const QJsonValue &cv : cablesArr) {
        const QJsonObject cObj = cv.toObject();
        const QString fromOld = cObj.value(QStringLiteral("fromModule")).toString();
        const QString toOld = cObj.value(QStringLiteral("toModule")).toString();
        if (idRemap.contains(fromOld) && idRemap.contains(toOld)) {
            next.cables.append({idRemap.value(fromOld),
                                cObj.value(QStringLiteral("fromPort")).toString(),
                                idRemap.value(toOld),
                                cObj.value(QStringLiteral("toPort")).toString()});
        }
    }

    normalizeRowIndices(next);
    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }

    m_topology = next;
    rebuildModuleParamsCache();
    clearError();
    m_selectedModuleIds = pastedIds;
    m_selectedModuleId = pastedIds.first();
    m_selectionAnchorId = pastedIds.first();
    m_activePasteRow = curRow;
    pushHistorySnapshot();
    notifyRackChanged();
    emit paramsChanged();
    emit selectionChanged();
    updateDirtyState();
    return true;
}

void Backend::setCablesDimmed(bool dimmed) {
    if (m_cablesDimmed == dimmed)
        return;
    m_cablesDimmed = dimmed;
    emit cablesDimmedChanged();
}

void Backend::setWindowActive(bool active) {
    if (m_windowActive == active)
        return;
    m_windowActive = active;
    emit windowActiveChanged();
    updateTelemetryTimer();
}

void Backend::updateTelemetryTimer() {
    if (m_playing && (m_windowActive || m_hasBackgroundIoModules)) {
        if (!m_telemetryTimer.isActive())
            m_telemetryTimer.start();
    } else {
        m_telemetryTimer.stop();
    }
}

void Backend::togglePlayback() {
    if (m_playing)
        stopAudio();
    else
        startAudio();
}

bool Backend::startAudio() {
    if (m_playing)
        return true;

    QString err;
    if (!m_audio.start(m_engine.sampleRate(), &err)) {
        setError(err.isEmpty() ? tr("Failed to start audio output.") : err);
        return false;
    }

    clearError();
    m_playing = true;
    emit playingChanged();
    emit audioConfigChanged();
    updateTelemetryTimer();
    return true;
}

void Backend::stopAudio() {
    if (m_analysisRunning)
        cancelAudioAnalysis();
    m_audio.stop();
    m_engine.flushBackgroundIo();
    if (m_playing) {
        m_playing = false;
        emit playingChanged();
    }
    updateTelemetryTimer();
    m_masterPeakL = 0.0;
    m_masterPeakR = 0.0;
    for (int i = 0; i < m_masterWave.size(); ++i)
        m_masterWave[i] = 0.0;
    emit telemetryChanged();
}

bool Backend::setSampleRate(int sampleRate) {
    if (sampleRate == m_engine.sampleRate())
        return true;
    const bool wasPlaying = m_playing;
    if (wasPlaying)
        stopAudio();

    QString err;
    if (!m_engine.setSampleRate(sampleRate, m_topology, &err)) {
        setError(err);
        if (wasPlaying)
            startAudio();
        return false;
    }

    clearError();
    emit audioConfigChanged();
    if (wasPlaying)
        return startAudio();
    return true;
}

void Backend::resetRack() {
    m_engine.resetAll();
    refreshTelemetryNow();
}

QString Backend::generateModuleId(const QString &typeId) const {
    int n = 1;
    while (true) {
        const QString candidate = QStringLiteral("%1_%2").arg(typeId).arg(n);
        bool exists = false;
        for (const eurorack::ModulePlacement &m : m_topology.modules) {
            if (m.id == candidate) {
                exists = true;
                break;
            }
        }
        if (!exists)
            return candidate;
        ++n;
    }
}

void Backend::normalizeRowIndices(eurorack::RackTopology &topology) const {
    int maxRow = m_rowCount;
    for (const eurorack::ModulePlacement &m : topology.modules)
        maxRow = std::max(maxRow, m.row);
    for (int row = 1; row <= maxRow; ++row) {
        QList<int> positions;
        for (int i = 0; i < topology.modules.size(); ++i) {
            if (topology.modules[i].row == row)
                positions.append(i);
        }
        std::sort(positions.begin(), positions.end(), [&](int a, int b) {
            if (topology.modules[a].index != topology.modules[b].index)
                return topology.modules[a].index < topology.modules[b].index;
            return topology.modules[a].id < topology.modules[b].id;
        });
        for (int idx = 0; idx < positions.size(); ++idx)
            topology.modules[positions[idx]].index = idx;
    }
}

QString Backend::addModule(const QString &typeId, int row) {
    const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(typeId);
    if (!def) {
        setError(tr("Module type is not registered."));
        return {};
    }

    int targetRow = row;
    if (targetRow <= 0) {
        // Place in the first row with room inside 84 HP, matching eurorack-js.
        targetRow = 1;
        for (int r = 1; r <= m_rowCount; ++r) {
            int usedHp = 0;
            for (const eurorack::ModulePlacement &m : m_topology.modules) {
                if (m.row == r) {
                    if (const auto *d = m_registry.moduleDefinition(m.type))
                        usedHp += d->hp;
                }
            }
            if (usedHp + def->hp <= eurorack::kMaxHpPerRow) {
                targetRow = r;
                break;
            }
            targetRow = r + 1;
        }
    }
    targetRow = std::clamp(targetRow, 1, eurorack::kMaxRackRows);
    if (targetRow > m_rowCount)
        m_rowCount = targetRow;

    eurorack::RackTopology next = m_topology;
    eurorack::ModulePlacement placement;
    placement.id = generateModuleId(typeId);
    placement.type = typeId;
    placement.row = targetRow;
    placement.index = next.modules.size();
    for (const eurorack::ControlDef &k : def->ui.knobs)
        placement.params.insert(k.param, k.defaultValue);
    for (const eurorack::ControlDef &s : def->ui.switches)
        placement.params.insert(s.param, s.defaultValue);
    for (const eurorack::ControlDef &b : def->ui.buttons)
        placement.params.insert(b.param, b.defaultValue);
    for (const eurorack::StateDef &st : def->ui.state)
        placement.stateParams.insert(st.param, st.defaultValue);

    next.modules.append(placement);
    normalizeRowIndices(next);

    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return {};
    }
    m_topology = next;
    rebuildModuleParamsCache();
    clearError();
    pushHistorySnapshot();
    setSelectedModuleId(placement.id);
    notifyRackChanged();
    emit paramsChanged();
    updateDirtyState();
    return placement.id;
}

bool Backend::removeModule(const QString &moduleId) {
    eurorack::RackTopology next = m_topology;
    int removedIdx = -1;
    for (int i = 0; i < next.modules.size(); ++i) {
        if (next.modules[i].id == moduleId) {
            removedIdx = i;
            break;
        }
    }
    if (removedIdx < 0)
        return false;

    next.modules.removeAt(removedIdx);
    next.cables.removeIf([&](const eurorack::CableConnection &c) {
        return c.fromModule == moduleId || c.toModule == moduleId;
    });
    bool midiChangedFlag = false;
    for (auto it = next.midiMappings.begin(); it != next.midiMappings.end();) {
        if (it.value().moduleId == moduleId) {
            it = next.midiMappings.erase(it);
            midiChangedFlag = true;
        } else {
            ++it;
        }
    }
    normalizeRowIndices(next);

    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    rebuildModuleParamsCache();
    clearError();
    if (m_selectedModuleIds.contains(moduleId) || m_selectedModuleId == moduleId) {
        m_selectedModuleIds.removeAll(moduleId);
        if (m_selectedModuleId == moduleId)
            m_selectedModuleId = m_selectedModuleIds.isEmpty() ? QString() : m_selectedModuleIds.last();
        if (m_selectionAnchorId == moduleId)
            m_selectionAnchorId = m_selectedModuleId;
        emit selectionChanged();
    }
    pushHistorySnapshot();
    notifyRackChanged();
    emit paramsChanged();
    if (midiChangedFlag)
        emit midiChanged();
    updateDirtyState();
    return true;
}

bool Backend::moveModule(const QString &moduleId, int delta) {
    if (delta == 0)
        return false;
    eurorack::RackTopology next = m_topology;
    normalizeRowIndices(next);

    int targetRow = 1;
    int targetIndex = -1;
    for (const eurorack::ModulePlacement &m : next.modules) {
        if (m.id == moduleId) {
            targetRow = m.row;
            targetIndex = m.index;
            break;
        }
    }
    if (targetIndex < 0)
        return false;

    const int swapIndex = targetIndex + (delta > 0 ? 1 : -1);
    int idxA = -1;
    int idxB = -1;
    for (int i = 0; i < next.modules.size(); ++i) {
        if (next.modules[i].row == targetRow && next.modules[i].index == targetIndex)
            idxA = i;
        if (next.modules[i].row == targetRow && next.modules[i].index == swapIndex)
            idxB = i;
    }
    if (idxA < 0 || idxB < 0)
        return false;

    std::swap(next.modules[idxA].index, next.modules[idxB].index);
    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

bool Backend::moveModuleToRow(const QString &moduleId, int targetRow) {
    const int clampedRow = std::clamp(targetRow, 1, eurorack::kMaxRackRows);
    eurorack::RackTopology next = m_topology;
    bool found = false;
    for (eurorack::ModulePlacement &m : next.modules) {
        if (m.id == moduleId) {
            if (m.row == clampedRow)
                return false;
            m.row = clampedRow;
            m.index = next.modules.size();
            found = true;
            break;
        }
    }
    if (!found)
        return false;
    if (clampedRow > m_rowCount)
        m_rowCount = clampedRow;
    normalizeRowIndices(next);
    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

int Backend::rowUsedHp(int row, const QString &excludeModuleId) const {
    int hp = 0;
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.row != row || m.id == excludeModuleId)
            continue;
        if (m.type == QStringLiteral("spacer")) {
            hp += std::clamp(static_cast<int>(std::llround(m.params.value(QStringLiteral("hp"), 4.0))), 1, 84);
        } else if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(m.type)) {
            hp += def->hp;
        }
    }
    return hp;
}

bool Backend::moveModuleTo(const QString &moduleId, int targetRow, int targetIndex) {
    const int clampedRow = std::clamp(targetRow, 1, std::max(m_rowCount, 1));
    eurorack::RackTopology next = m_topology;
    normalizeRowIndices(next);

    int movedPos = -1;
    int oldRow = 1;
    int oldIndex = 0;
    int moduleHp = 0;
    QString moduleName = moduleId;
    for (int i = 0; i < next.modules.size(); ++i) {
        if (next.modules[i].id == moduleId) {
            movedPos = i;
            oldRow = next.modules[i].row;
            oldIndex = next.modules[i].index;
            if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(next.modules[i].type)) {
                moduleHp = def->hp;
                moduleName = def->name;
            }
            break;
        }
    }
    if (movedPos < 0)
        return false;

    QList<int> targetOrder;
    int usedHp = 0;
    for (int i = 0; i < next.modules.size(); ++i) {
        if (i == movedPos || next.modules[i].row != clampedRow)
            continue;
        targetOrder.append(i);
        if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(next.modules[i].type))
            usedHp += def->hp;
    }
    std::sort(targetOrder.begin(), targetOrder.end(), [&](int a, int b) {
        return next.modules[a].index < next.modules[b].index;
    });

    if (usedHp + moduleHp > eurorack::kMaxHpPerRow) {
        setError(tr("Row %1 does not have enough space for %2.").arg(clampedRow).arg(moduleName));
        return false;
    }

    const int clampedIdx = std::clamp(targetIndex, 0, static_cast<int>(targetOrder.size()));
    if (oldRow == clampedRow && oldIndex == clampedIdx)
        return true;

    next.modules[movedPos].row = clampedRow;
    targetOrder.insert(clampedIdx, movedPos);
    for (int i = 0; i < targetOrder.size(); ++i)
        next.modules[targetOrder[i]].index = i;

    if (oldRow != clampedRow) {
        QList<int> oldOrder;
        for (int i = 0; i < next.modules.size(); ++i) {
            if (next.modules[i].row == oldRow)
                oldOrder.append(i);
        }
        std::sort(oldOrder.begin(), oldOrder.end(), [&](int a, int b) {
            return next.modules[a].index < next.modules[b].index;
        });
        for (int i = 0; i < oldOrder.size(); ++i)
            next.modules[oldOrder[i]].index = i;
    }

    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

bool Backend::applyPatchScript(const QString &source) {
    const eurorack::PatchScriptResult res = eurorack::evaluatePatchScript(source, m_registry);
    if (!res.ok) {
        m_scriptHasError = true;
        m_scriptStatus = res.error;
        m_scriptDiagnostics = res.error;
        emit scriptStatusChanged();
        setError(res.error);
        return false;
    }

    QString err;
    if (!m_engine.applyTopology(res.topology, &err)) {
        m_scriptHasError = true;
        m_scriptStatus = err;
        m_scriptDiagnostics = err;
        emit scriptStatusChanged();
        setError(err);
        return false;
    }

    int maxRow = 2;
    for (const eurorack::ModulePlacement &m : res.topology.modules)
        maxRow = std::max(maxRow, m.row);
    m_rowCount = std::clamp(maxRow, 2, eurorack::kMaxRackRows);
    m_topology = res.topology;
    normalizeRowIndices(m_topology);
    rebuildModuleParamsCache();
    clearError();
    pushHistorySnapshot();
    setSelectedModuleId(m_topology.modules.isEmpty() ? QString() : m_topology.modules.first().id);

    m_scriptHasError = false;
    m_scriptStatus = tr("Applied patch script.");
    m_scriptDiagnostics = QStringLiteral("Order: %1")
                              .arg(res.processOrder.isEmpty() ? QStringLiteral("(empty)")
                                                              : res.processOrder.join(QStringLiteral(" -> ")));
    emit scriptStatusChanged();
    notifyRackChanged();
    emit paramsChanged();
    updateDirtyState();
    refreshTelemetryNow();
    return true;
}

void Backend::copyPatchCodeToClipboard() {
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(patchCode());
    m_scriptHasError = false;
    m_scriptStatus = tr("Copied patch code to clipboard.");
    emit scriptStatusChanged();
}

QString Backend::clipboardText() const {
    if (QClipboard *cb = QGuiApplication::clipboard())
        return cb->text();
    return {};
}

bool Backend::setModuleParam(const QString &moduleId, const QString &paramId, double value,
                             bool recordUndo) {
    for (eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.id != moduleId)
            continue;
        QString err;
        if (!m_registry.validateModuleParam(m.type, paramId, value, &err)) {
            setError(err);
            return false;
        }
        const double current = m.params.value(paramId, std::numeric_limits<double>::quiet_NaN());
        if (std::isfinite(current) && std::abs(current - value) < 1e-9)
            return true;
        m.params.insert(paramId, value);
        m_engine.setParam(moduleId, paramId, value);
        if (m.type == QLatin1String("rec") && paramId == QLatin1String("record")
            && value < 0.5 && !m_playing) {
            // Audio thread isn't running while paused; finalize any open WAV immediately.
            m_engine.setStateParam(moduleId, QStringLiteral("record"), false);
            m_engine.flushBackgroundIo();
        }

        // Update only the live params map so QML controls update in place without
        // recreating module panels mid-drag.
        QVariantMap modMap = m_moduleParams.value(moduleId).toMap();
        modMap.insert(paramId, value);
        m_moduleParams.insert(moduleId, modMap);
        m_modulesCacheDirty = true;

        if (recordUndo) {
            pushHistorySnapshot();
            emit patchCodeChanged();
        }
        emit paramsChanged();
        updateDirtyState();
        return true;
    }
    return false;
}

void Backend::commitHistory() {
    pushHistorySnapshot();
    emit patchCodeChanged();
}

void Backend::rebuildModuleParamsCache() {
    QVariantMap all;
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        QVariantMap modMap;
        if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(m.type)) {
            for (const eurorack::ControlDef &k : def->ui.knobs)
                modMap.insert(k.param, m.params.value(k.param, k.defaultValue));
            for (const eurorack::ControlDef &s : def->ui.switches)
                modMap.insert(s.param, m.params.value(s.param, s.defaultValue));
            for (const eurorack::ControlDef &b : def->ui.buttons)
                modMap.insert(b.param, m.params.value(b.param, b.defaultValue));
            for (const eurorack::StateDef &st : def->ui.state)
                modMap.insert(st.param, m.stateParams.value(st.param, st.defaultValue).toVariant());
        }
        all.insert(m.id, modMap);
    }
    m_moduleParams = all;
}

QVariantList Backend::midiPorts() const {
    QVariantList list;
    for (const eurorack::MidiPortInfo &p : m_midi.listInputPorts()) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), p.id);
        item.insert(QStringLiteral("name"), p.name);
        list.append(item);
    }
    return list;
}

void Backend::setMidiLearnActive(bool active) {
    if (m_midiLearnActive == active)
        return;
    m_midiLearnActive = active;
    if (!active)
        m_midiLearnTarget.clear();
    emit midiChanged();
}

void Backend::setMidiLearnTarget(const QString &target) {
    if (m_midiLearnTarget == target)
        return;
    m_midiLearnTarget = target;
    emit midiChanged();
}

QVariantMap Backend::midiMappings() const {
    QVariantMap out;
    for (auto it = m_topology.midiMappings.constBegin(); it != m_topology.midiMappings.constEnd(); ++it) {
        QVariantMap entry;
        entry.insert(QStringLiteral("moduleId"), it.value().moduleId);
        entry.insert(QStringLiteral("paramId"), it.value().paramId);
        out.insert(it.key(), entry);
    }
    return out;
}

void Backend::refreshMidiPorts() {
    emit midiChanged();
}

bool Backend::connectMidiPort(const QString &portId) {
    QString err;
    if (!m_midi.connectInputPort(portId, &err)) {
        setError(err);
        return false;
    }
    clearError();
    emit midiChanged();
    return true;
}

void Backend::clearMidiMapping(const QString &moduleId, const QString &paramId) {
    QStringList toRemove;
    for (auto it = m_topology.midiMappings.constBegin(); it != m_topology.midiMappings.constEnd(); ++it) {
        if (it.value().moduleId == moduleId && it.value().paramId == paramId)
            toRemove.append(it.key());
    }
    if (toRemove.isEmpty())
        return;
    for (const QString &k : toRemove)
        m_topology.midiMappings.remove(k);
    pushHistorySnapshot();
    emit midiChanged();
    emit patchCodeChanged();
    updateDirtyState();
}

void Backend::triggerTestNote(int note, bool on) {
    if (on)
        m_midi.injectNoteOn(0, note, 110);
    else
        m_midi.injectNoteOff(0, note);
}

void Backend::handleMidiControlChange(int channel, int controller, int value) {
    const QString key = QStringLiteral("%1:%2").arg(channel).arg(controller);
    m_lastMidiActivity = QStringLiteral("Ch %1 · CC %2 = %3").arg(channel + 1).arg(controller).arg(value);

    if (m_midiLearnActive && !m_midiLearnTarget.isEmpty()) {
        const qsizetype dot = m_midiLearnTarget.indexOf(QLatin1Char('.'));
        if (dot > 0) {
            const QString modId = m_midiLearnTarget.left(dot);
            const QString paramId = m_midiLearnTarget.mid(dot + 1);
            m_topology.midiMappings.insert(key, {modId, paramId});
            m_midiLearnTarget.clear();
            m_midiLearnActive = false;
            pushHistorySnapshot();
            emit patchCodeChanged();
            updateDirtyState();
        }
    }

    auto mapIt = m_topology.midiMappings.constFind(key);
    if (mapIt != m_topology.midiMappings.constEnd()) {
        const QString &modId = mapIt.value().moduleId;
        const QString &paramId = mapIt.value().paramId;
        for (const eurorack::ModulePlacement &m : m_topology.modules) {
            if (m.id != modId)
                continue;
            if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(m.type)) {
                auto applyControlList = [&](const QList<eurorack::ControlDef> &ctrls) -> bool {
                    for (const eurorack::ControlDef &c : ctrls) {
                        if (c.param != paramId)
                            continue;
                        const double norm = static_cast<double>(value) / 127.0;
                        double scaled = c.min + norm * (c.max - c.min);
                        if (c.step > 0.0)
                            scaled = std::round((scaled - c.min) / c.step) * c.step + c.min;
                        scaled = eurorack::clampVal(scaled, c.min, c.max);
                        setModuleParam(modId, paramId, scaled, false);
                        return true;
                    }
                    return false;
                };
                if (!applyControlList(def->ui.knobs)) {
                    if (!applyControlList(def->ui.switches))
                        applyControlList(def->ui.buttons);
                }
            }
            break;
        }
    }
    emit midiChanged();
}

void Backend::handleMidiNoteActivity(int channel, int note, int velocity, bool isNoteOn) {
    static const char *kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int octave = (note / 12) - 1;
    const QString name = QStringLiteral("%1%2").arg(QLatin1String(kNoteNames[note % 12])).arg(octave);
    m_lastMidiActivity = isNoteOn
                             ? QStringLiteral("Ch %1 · %2 (vel %3)").arg(channel + 1).arg(name).arg(velocity)
                             : QStringLiteral("Ch %1 · %2 off").arg(channel + 1).arg(name);
    emit midiChanged();
}

bool Backend::connectCable(const QString &fromModule, const QString &fromPort,
                           const QString &toModule, const QString &toPort) {
    eurorack::RackTopology next = m_topology;
    for (const eurorack::CableConnection &c : next.cables) {
        if (c.toModule == toModule && c.toPort == toPort) {
            setError(tr("That input jack already has a cable."));
            return false;
        }
    }
    next.cables.append({fromModule, fromPort, toModule, toPort});
    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

bool Backend::moveCable(const QString &oldToModule, const QString &oldToPort,
                        const QString &fromModule, const QString &fromPort,
                        const QString &newToModule, const QString &newToPort) {
    eurorack::RackTopology next = m_topology;
    int existingIdx = -1;
    for (int i = 0; i < next.cables.size(); ++i) {
        const eurorack::CableConnection &c = next.cables[i];
        if (c.toModule == oldToModule && c.toPort == oldToPort) {
            existingIdx = i;
            break;
        }
    }
    if (existingIdx < 0)
        return false;

    const eurorack::CableConnection &orig = next.cables[existingIdx];
    if (orig.fromModule == fromModule && orig.fromPort == fromPort
        && oldToModule == newToModule && oldToPort == newToPort) {
        return true;
    }

    // Reject moving onto an already occupied destination input (other than the cable itself).
    for (int i = 0; i < next.cables.size(); ++i) {
        if (i == existingIdx)
            continue;
        const eurorack::CableConnection &c = next.cables[i];
        if (c.toModule == newToModule && c.toPort == newToPort) {
            setError(tr("That input jack already has a cable."));
            return false;
        }
    }

    next.cables[existingIdx] = {fromModule, fromPort, newToModule, newToPort};
    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

bool Backend::disconnectCable(const QString &toModule, const QString &toPort) {
    eurorack::RackTopology next = m_topology;
    const qsizetype before = next.cables.size();
    next.cables.removeIf([&](const eurorack::CableConnection &c) {
        return c.toModule == toModule && c.toPort == toPort;
    });
    if (next.cables.size() == before)
        return false;

    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

bool Backend::disconnectPort(const QString &moduleId, const QString &portId, bool isOutput) {
    eurorack::RackTopology next = m_topology;
    const qsizetype before = next.cables.size();
    next.cables.removeIf([&](const eurorack::CableConnection &c) {
        return isOutput ? (c.fromModule == moduleId && c.fromPort == portId)
                        : (c.toModule == moduleId && c.toPort == portId);
    });
    if (next.cables.size() == before)
        return false;

    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return false;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
    return true;
}

void Backend::clearCables() {
    if (m_topology.cables.isEmpty())
        return;
    eurorack::RackTopology next = m_topology;
    next.cables.clear();
    QString err;
    if (!m_engine.applyTopology(next, &err)) {
        setError(err);
        return;
    }
    m_topology = next;
    clearError();
    pushHistorySnapshot();
    notifyRackChanged();
    updateDirtyState();
}

void Backend::newRack() {
    clearHoveredJack();
    eurorack::RackTopology empty;
    QString err;
    if (!m_engine.applyTopology(empty, &err, true)) {
        setError(err);
        return;
    }
    m_rowCount = 2;
    m_topology = empty;
    rebuildModuleParamsCache();
    m_patchName = tr("Untitled");
    m_currentFilePath.clear();
    m_history.clear();
    m_history.append(m_topology);
    m_historyIndex = 0;
    m_savedCanonicalJson = serializePatchJson();
    clearError();
    clearSelection(1);
    notifyRackChanged();
    emit paramsChanged();
    emit historyChanged();
    emit patchMetaChanged();
    emit patchLoaded();
    if (m_dirty) {
        m_dirty = false;
        emit dirtyChanged();
    }
}

bool Backend::loadFactoryPatch(int index) {
    if (index < 0 || index >= m_factoryPatches.size())
        return false;
    clearHoveredJack();
    const FactoryPatch &patch = m_factoryPatches[index];
    QString err;
    if (!m_engine.applyTopology(patch.topology, &err, true)) {
        setError(err);
        return false;
    }
    int maxRow = 2;
    for (const eurorack::ModulePlacement &m : patch.topology.modules)
        maxRow = std::max(maxRow, m.row);
    m_rowCount = std::clamp(maxRow, 2, eurorack::kMaxRackRows);
    m_topology = patch.topology;
    normalizeRowIndices(m_topology);
    rebuildModuleParamsCache();
    m_patchName = patch.name;
    m_currentFilePath.clear();
    m_history.clear();
    m_history.append(m_topology);
    m_historyIndex = 0;
    m_savedCanonicalJson = serializePatchJson();
    clearError();
    setSelectedModuleId(m_topology.modules.isEmpty() ? QString() : m_topology.modules.first().id);
    notifyRackChanged();
    emit paramsChanged();
    emit historyChanged();
    emit patchMetaChanged();
    emit patchLoaded();
    if (m_dirty) {
        m_dirty = false;
        emit dirtyChanged();
    }
    refreshTelemetryNow();
    return true;
}

void Backend::requestOpenPatch() {
    if (!m_filePicker) {
        setError(tr("File picker is not available."));
        return;
    }
    m_filePicker->openPatch();
}

void Backend::requestSavePatch() {
    if (!m_filePicker) {
        setError(tr("File picker is not available."));
        return;
    }
    const QUrl suggested = m_currentFilePath.isEmpty()
                               ? QUrl::fromLocalFile(QDir::homePath() + QStringLiteral("/patch.json"))
                               : QUrl::fromLocalFile(m_currentFilePath);
    m_filePicker->savePatch(suggested);
}

QByteArray Backend::serializePatchJson() const {
    QStringList types;
    for (const eurorack::ModulePlacement &m : m_topology.modules)
        types.append(m.type);
    const QHash<QString, int> deps = m_registry.patchDependencies(types);

    QJsonObject pluginsObj;
    QStringList pluginKeys = deps.keys();
    std::sort(pluginKeys.begin(), pluginKeys.end());
    for (const QString &k : pluginKeys)
        pluginsObj.insert(k, deps.value(k));

    QList<eurorack::ModulePlacement> sortedMods = m_topology.modules;
    std::sort(sortedMods.begin(), sortedMods.end(),
              [](const eurorack::ModulePlacement &a, const eurorack::ModulePlacement &b) {
                  if (a.row != b.row)
                      return a.row < b.row;
                  if (a.index != b.index)
                      return a.index < b.index;
                  return a.id < b.id;
              });

    QJsonArray modulesArr;
    QJsonObject paramsObj;
    for (const eurorack::ModulePlacement &m : sortedMods) {
        QJsonObject mObj;
        mObj.insert(QStringLiteral("id"), m.id);
        mObj.insert(QStringLiteral("type"), m.type);
        mObj.insert(QStringLiteral("row"), m.row);
        mObj.insert(QStringLiteral("index"), m.index);
        modulesArr.append(mObj);

        QJsonObject pObj;
        QStringList pKeys = m.params.keys();
        std::sort(pKeys.begin(), pKeys.end());
        for (const QString &pk : pKeys)
            pObj.insert(pk, m.params.value(pk));
        QStringList sKeys = m.stateParams.keys();
        std::sort(sKeys.begin(), sKeys.end());
        for (const QString &sk : sKeys)
            pObj.insert(sk, m.stateParams.value(sk));
        paramsObj.insert(m.id, pObj);
    }

    QJsonArray cablesArr;
    for (const eurorack::CableConnection &c : m_topology.cables) {
        QJsonObject cObj;
        cObj.insert(QStringLiteral("fromModule"), c.fromModule);
        cObj.insert(QStringLiteral("fromPort"), c.fromPort);
        cObj.insert(QStringLiteral("toModule"), c.toModule);
        cObj.insert(QStringLiteral("toPort"), c.toPort);
        cablesArr.append(cObj);
    }

    QJsonObject midiObj;
    QStringList midiKeys = m_topology.midiMappings.keys();
    std::sort(midiKeys.begin(), midiKeys.end());
    for (const QString &mk : midiKeys) {
        const eurorack::MidiMapping &mm = m_topology.midiMappings.value(mk);
        QJsonObject entry;
        entry.insert(QStringLiteral("moduleId"), mm.moduleId);
        entry.insert(QStringLiteral("paramId"), mm.paramId);
        midiObj.insert(mk, entry);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 3);
    root.insert(QStringLiteral("plugins"), pluginsObj);
    root.insert(QStringLiteral("modules"), modulesArr);
    root.insert(QStringLiteral("params"), paramsObj);
    root.insert(QStringLiteral("cables"), cablesArr);
    root.insert(QStringLiteral("midiMappings"), midiObj);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool Backend::parsePatchStateObject(const QJsonObject &rootObj, eurorack::RackTopology *outTopology,
                                    QString *errorOut) const {
    auto fail = [&](const QString &msg) {
        if (errorOut)
            *errorOut = msg;
        return false;
    };

    QJsonObject root = rootObj;
    if (root.contains(QStringLiteral("state")) && root.value(QStringLiteral("state")).isObject())
        root = root.value(QStringLiteral("state")).toObject();

    if (root.value(QStringLiteral("version")).toInt() != 3)
        return fail(tr("Only patch schema version 3 is supported."));

    const QJsonObject pluginsObj = root.value(QStringLiteral("plugins")).toObject();
    if (pluginsObj.isEmpty())
        return fail(tr("Patch is missing plugin declarations."));

    QHash<QString, int> requiredPlugins;
    for (auto it = pluginsObj.begin(); it != pluginsObj.end(); ++it) {
        if (!it.value().isDouble())
            return fail(tr("Invalid plugin version in patch."));
        requiredPlugins.insert(it.key(), it.value().toInt());
    }
    QString depErr;
    if (!m_registry.validatePatchDependencies(requiredPlugins, &depErr))
        return fail(depErr);

    eurorack::RackTopology topo;
    const QJsonArray modsArr = root.value(QStringLiteral("modules")).toArray();
    const QJsonObject paramsObj = root.value(QStringLiteral("params")).toObject();
    QHash<QString, QString> modTypes;

    for (const QJsonValue &mv : modsArr) {
        if (!mv.isObject())
            return fail(tr("Invalid module entry in patch."));
        const QJsonObject mObj = mv.toObject();
        eurorack::ModulePlacement p;
        p.id = mObj.value(QStringLiteral("id")).toString();
        p.type = mObj.value(QStringLiteral("type")).toString();
        p.row = std::clamp(mObj.value(QStringLiteral("row")).toInt(1), 1, eurorack::kMaxRackRows);
        p.index = std::max(0, mObj.value(QStringLiteral("index")).toInt(topo.modules.size()));

        const QString owner = m_registry.pluginForModule(p.type);
        if (owner.isEmpty() || !requiredPlugins.contains(owner))
            return fail(tr("Module belongs to an undeclared or missing plugin."));

        const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(p.type);
        if (def) {
            for (const eurorack::ControlDef &k : def->ui.knobs)
                p.params.insert(k.param, k.defaultValue);
            for (const eurorack::ControlDef &s : def->ui.switches)
                p.params.insert(s.param, s.defaultValue);
            for (const eurorack::ControlDef &b : def->ui.buttons)
                p.params.insert(b.param, b.defaultValue);
            for (const eurorack::StateDef &st : def->ui.state)
                p.stateParams.insert(st.param, st.defaultValue);
        }

        const QJsonObject modParams = paramsObj.value(p.id).toObject();
        for (auto pit = modParams.begin(); pit != modParams.end(); ++pit) {
            if (m_registry.isStateParam(p.type, pit.key())) {
                QString sErr;
                if (!m_registry.validateModuleStateParam(p.type, pit.key(), pit.value(), &sErr))
                    return fail(sErr);
                p.stateParams.insert(pit.key(), pit.value());
                continue;
            }
            if (p.type == QStringLiteral("spacer") && pit.key() == QStringLiteral("style") && pit.value().isString()) {
                const QString s = pit.value().toString().trimmed().toLower();
                double styleIdx = 0.0;
                if (s == QStringLiteral("orbit")) styleIdx = 1.0;
                else if (s == QStringLiteral("weave") || s == QStringLiteral("grid")) styleIdx = 2.0;
                else if (s == QStringLiteral("dunes") || s == QStringLiteral("flat")) styleIdx = 3.0;
                else if (s == QStringLiteral("prism")) styleIdx = 4.0;
                else if (s == QStringLiteral("pulse")) styleIdx = 5.0;
                p.params.insert(pit.key(), styleIdx);
                continue;
            }
            if (!pit.value().isDouble())
                return fail(tr("Invalid parameter value in patch."));
            const double val = pit.value().toDouble();
            QString pErr;
            if (!m_registry.validateModuleParam(p.type, pit.key(), val, &pErr))
                return fail(pErr);
            p.params.insert(pit.key(), val);
        }

        modTypes.insert(p.id, p.type);
        topo.modules.append(p);
    }

    for (auto pit = paramsObj.begin(); pit != paramsObj.end(); ++pit) {
        if (!modTypes.contains(pit.key()))
            return fail(tr("Patch parameters reference an unknown module."));
    }

    const QJsonArray cablesArr = root.value(QStringLiteral("cables")).toArray();
    for (const QJsonValue &cv : cablesArr) {
        if (!cv.isObject())
            return fail(tr("Invalid cable entry in patch."));
        const QJsonObject cObj = cv.toObject();
        topo.cables.append({cObj.value(QStringLiteral("fromModule")).toString(),
                            cObj.value(QStringLiteral("fromPort")).toString(),
                            cObj.value(QStringLiteral("toModule")).toString(),
                            cObj.value(QStringLiteral("toPort")).toString()});
    }

    const QJsonObject midiObj = root.value(QStringLiteral("midiMappings")).toObject();
    for (auto mit = midiObj.begin(); mit != midiObj.end(); ++mit) {
        if (!mit.value().isObject())
            continue;
        const QJsonObject entry = mit.value().toObject();
        const QString modId = entry.value(QStringLiteral("moduleId")).toString();
        const QString paramId = entry.value(QStringLiteral("paramId")).toString();
        if (!modId.isEmpty() && !paramId.isEmpty() && modTypes.contains(modId))
            topo.midiMappings.insert(mit.key(), {modId, paramId});
    }

    if (outTopology)
        *outTopology = topo;
    return true;
}

bool Backend::loadPatchJson(const QByteArray &jsonBytes, const QString &displayName,
                            const QString &filePath, QString *errorOut) {
    auto fail = [&](const QString &msg) {
        setError(msg);
        if (errorOut)
            *errorOut = msg;
        return false;
    };

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return fail(tr("Patch file is not valid JSON."));

    eurorack::RackTopology topo;
    QString parseErr;
    if (!parsePatchStateObject(doc.object(), &topo, &parseErr))
        return fail(parseErr);

    clearHoveredJack();
    QString engineErr;
    if (!m_engine.applyTopology(topo, &engineErr, true))
        return fail(engineErr);

    int maxRow = 2;
    for (const eurorack::ModulePlacement &m : topo.modules)
        maxRow = std::max(maxRow, m.row);
    m_rowCount = std::clamp(maxRow, 2, eurorack::kMaxRackRows);
    m_topology = topo;
    normalizeRowIndices(m_topology);
    rebuildModuleParamsCache();
    m_patchName = displayName.isEmpty() ? QStringLiteral("Custom Patch") : displayName;
    m_currentFilePath = filePath;
    m_history.clear();
    m_history.append(m_topology);
    m_historyIndex = 0;
    m_savedCanonicalJson = serializePatchJson();
    clearError();
    setSelectedModuleId(m_topology.modules.isEmpty() ? QString() : m_topology.modules.first().id);
    notifyRackChanged();
    emit paramsChanged();
    emit historyChanged();
    emit patchMetaChanged();
    emit patchLoaded();
    if (m_dirty) {
        m_dirty = false;
        emit dirtyChanged();
    }
    refreshTelemetryNow();
    return true;
}

bool Backend::loadPatchFromFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(tr("Could not open patch file."));
        return false;
    }
    const QByteArray raw = file.readAll();
    const QFileInfo info(path);
    const QByteArray trimmed = raw.trimmed();
    if (info.suffix().compare(QStringLiteral("js"), Qt::CaseInsensitive) == 0
        || (!trimmed.startsWith('{') && trimmed.contains("patch("))) {
        if (!applyPatchScript(QString::fromUtf8(raw)))
            return false;
        m_patchName = info.completeBaseName();
        m_currentFilePath = info.absoluteFilePath();
        m_savedCanonicalJson = serializePatchJson();
        emit patchMetaChanged();
        if (m_dirty) {
            m_dirty = false;
            emit dirtyChanged();
        }
        return true;
    }
    return loadPatchJson(raw, info.completeBaseName(), info.absoluteFilePath());
}

bool Backend::savePatchToFile(const QString &path) {
    if (path.isEmpty())
        return false;
    const QByteArray payload = serializePatchJson();
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) {
        setError(tr("Could not save patch file."));
        return false;
    }
    if (file.write(payload) != payload.size() || !file.commit()) {
        setError(tr("Could not save patch file."));
        return false;
    }
    const QFileInfo info(path);
    m_currentFilePath = info.absoluteFilePath();
    m_patchName = info.completeBaseName();
    m_savedCanonicalJson = payload;
    clearError();
    emit patchMetaChanged();
    updateDirtyState();
    return true;
}

void Backend::invalidateTopologyCaches() {
    m_modulesCacheDirty = true;
    m_cablesCacheDirty = true;
    m_diagnosticsDirty = true;
    m_hasAnalyzerModules = false;
    m_hasBackgroundIoModules = false;
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.type == QLatin1String("scope") || m.type == QLatin1String("spectrum")
            || m.type == QLatin1String("spectrogram") || m.type == QLatin1String("plot")) {
            m_hasAnalyzerModules = true;
        } else if (m.type == QLatin1String("rec") || m.type == QLatin1String("midi-out")) {
            m_hasBackgroundIoModules = true;
        }
    }
}

void Backend::notifyRackChanged() {
    invalidateTopologyCaches();
    updateTelemetryTimer();
    emit rackChanged();
}

void Backend::pushHistorySnapshot() {
    if (m_historyIndex + 1 < m_history.size())
        m_history.erase(m_history.begin() + m_historyIndex + 1, m_history.end());
    m_history.append(m_topology);
    if (m_history.size() > kMaxHistory)
        m_history.removeFirst();
    m_historyIndex = m_history.size() - 1;
    emit historyChanged();
}

void Backend::restoreTopology(const eurorack::RackTopology &topology) {
    QString err;
    if (!m_engine.applyTopology(topology, &err)) {
        setError(err);
        return;
    }
    m_topology = topology;
    rebuildModuleParamsCache();
    clearError();
    notifyRackChanged();
    emit paramsChanged();
    updateDirtyState();
}

bool Backend::undo() {
    if (!canUndo())
        return false;
    --m_historyIndex;
    restoreTopology(m_history[m_historyIndex]);
    emit historyChanged();
    return true;
}

bool Backend::redo() {
    if (!canRedo())
        return false;
    ++m_historyIndex;
    restoreTopology(m_history[m_historyIndex]);
    emit historyChanged();
    return true;
}

void Backend::updateDirtyState() {
    const bool nextDirty = serializePatchJson() != m_savedCanonicalJson;
    if (m_dirty == nextDirty)
        return;
    m_dirty = nextDirty;
    emit dirtyChanged();
}

void Backend::setError(const QString &message) {
    if (m_errorMessage == message)
        return;
    m_errorMessage = message;
    emit statusChanged();
}

void Backend::setStatus(const QString &message) {
    if (m_statusMessage == message)
        return;
    m_statusMessage = message;
    emit statusChanged();
}

void Backend::clearError() {
    if (m_errorMessage.isEmpty())
        return;
    m_errorMessage.clear();
    emit statusChanged();
}

bool Backend::setModuleStateParam(const QString &moduleId, const QString &paramId,
                                  const QVariant &value, bool commitHistory) {
    eurorack::ModulePlacement *target = nullptr;
    for (eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.id == moduleId) {
            target = &m;
            break;
        }
    }
    if (!target)
        return false;

    QJsonValue jsonVal;
    if (value.metaType().id() == QMetaType::QString) {
        const QByteArray raw = value.toString().trimmed().toUtf8();
        if (raw.startsWith('[') || raw.startsWith('{')) {
            QJsonParseError pe;
            const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
            if (pe.error == QJsonParseError::NoError) {
                jsonVal = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
            } else {
                jsonVal = QJsonValue(value.toString());
            }
        } else {
            jsonVal = QJsonValue(value.toString());
        }
    } else {
        jsonVal = QJsonValue::fromVariant(value);
    }
    QString err;
    if (!m_registry.validateModuleStateParam(target->type, paramId, jsonVal, &err)) {
        setError(err);
        return false;
    }

    target->stateParams.insert(paramId, jsonVal);
    m_engine.setStateParam(moduleId, paramId, jsonVal);

    QVariantMap modMap = m_moduleParams.value(moduleId).toMap();
    modMap.insert(paramId, jsonVal.toVariant());
    m_moduleParams.insert(moduleId, modMap);
    m_modulesCacheDirty = true;

    if (commitHistory)
        pushHistorySnapshot();
    ++m_rackRevision;
    emit rackRevisionChanged();
    emit paramsChanged();
    emit patchCodeChanged();
    updateDirtyState();
    return true;
}

bool Backend::editGateVelocity(const QString &moduleId, int track, int step, double velocity) {
    if (!m_engine.setGateVelocity(moduleId, track, step, velocity))
        return false;
    // Also persist into topology pattern state so UI, Save JSON, Patch Code, and Undo stay synced.
    for (eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.id == moduleId && m.type == QStringLiteral("gate-seq")) {
            QJsonArray pat = m.stateParams.value(QStringLiteral("pattern")).toArray();
            if (pat.isEmpty()) {
                if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(m.type)) {
                    for (const eurorack::StateDef &st : def->ui.state) {
                        if (st.param == QStringLiteral("pattern"))
                            pat = st.defaultValue.toArray();
                    }
                }
            }
            if (track >= 0 && track < pat.size() && step >= 0 && step < 64) {
                QJsonObject trk = pat.at(track).toObject();
                const double clampedVel = std::clamp(velocity, 0.0, 10.0);
                QJsonArray cells = trk.value(QStringLiteral("cells")).toArray();
                while (cells.size() <= step)
                    cells.append(-1);
                const int prevMag = std::max(1, std::abs(cells.at(step).toInt(-1)));
                cells[step] = clampedVel > 0.0 ? prevMag : -prevMag;
                trk.insert(QStringLiteral("cells"), cells);
                QJsonArray vels = trk.value(QStringLiteral("velocities")).toArray();
                while (vels.size() <= step)
                    vels.append(10.0);
                vels[step] = clampedVel;
                trk.insert(QStringLiteral("velocities"), vels);
                pat[track] = trk;
                m.stateParams.insert(QStringLiteral("pattern"), pat);
                m_engine.setStateParam(moduleId, QStringLiteral("pattern"), pat);
                QVariantMap modMap = m_moduleParams.value(moduleId).toMap();
                modMap.insert(QStringLiteral("pattern"), pat.toVariantList());
                m_moduleParams.insert(moduleId, modMap);
            }
            break;
        }
    }
    ++m_rackRevision;
    emit rackRevisionChanged();
    emit paramsChanged();
    emit patchCodeChanged();
    updateDirtyState();
    return true;
}

QVariantMap Backend::editSpacer(const QString &action, const QString &moduleId,
                                int row, int hp, int style) {
    QVariantMap res;
    if (action == QStringLiteral("remove")) {
        if (moduleId.isEmpty() || !removeModule(moduleId)) {
            res.insert(QStringLiteral("error"), QStringLiteral("Spacer module not found."));
            return res;
        }
        res.insert(QStringLiteral("action"), action);
        res.insert(QStringLiteral("moduleId"), moduleId);
        res.insert(QStringLiteral("revision"), m_rackRevision);
        return res;
    }

    if (action == QStringLiteral("add")) {
        const int targetRow = std::clamp(row > 0 ? row : 1, 1, std::max(m_rowCount, 1));
        const int freeHp = std::max(0, 84 - rowUsedHp(targetRow));
        const int desiredHp = (hp <= 0) ? freeHp : std::clamp(hp, 1, 84);
        if (desiredHp < 1 || desiredHp > freeHp) {
            res.insert(QStringLiteral("error"), QStringLiteral("Not enough free HP on row %1.").arg(targetRow));
            return res;
        }
        const QString created = addModule(QStringLiteral("spacer"), targetRow);
        if (created.isEmpty()) {
            res.insert(QStringLiteral("error"), QStringLiteral("Could not add spacer."));
            return res;
        }
        setModuleParam(created, QStringLiteral("hp"), static_cast<double>(desiredHp), true);
        if (style >= 0 && style <= 5)
            setModuleParam(created, QStringLiteral("style"), static_cast<double>(style), true);
        res.insert(QStringLiteral("action"), action);
        res.insert(QStringLiteral("moduleId"), created);
        res.insert(QStringLiteral("row"), targetRow);
        res.insert(QStringLiteral("hp"), desiredHp);
        res.insert(QStringLiteral("revision"), m_rackRevision);
        return res;
    }

    // resize / restyle existing spacer
    const eurorack::ModulePlacement *found = nullptr;
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.id == moduleId && m.type == QStringLiteral("spacer")) {
            found = &m;
            break;
        }
    }
    if (!found) {
        res.insert(QStringLiteral("error"), QStringLiteral("Spacer module not found."));
        return res;
    }
    if (action == QStringLiteral("resize")) {
        const int freeHp = std::max(0, 84 - rowUsedHp(found->row, found->id));
        const int desiredHp = (hp <= 0) ? freeHp : std::clamp(hp, 1, 84);
        if (desiredHp < 1 || desiredHp > freeHp) {
            res.insert(QStringLiteral("error"), QStringLiteral("Not enough free HP on row %1.").arg(found->row));
            return res;
        }
        setModuleParam(moduleId, QStringLiteral("hp"), static_cast<double>(desiredHp), true);
        res.insert(QStringLiteral("hp"), desiredHp);
    }
    if (style >= 0 && style <= 5) {
        setModuleParam(moduleId, QStringLiteral("style"), static_cast<double>(style), true);
        res.insert(QStringLiteral("style"), style);
    }
    res.insert(QStringLiteral("action"), action);
    res.insert(QStringLiteral("moduleId"), moduleId);
    res.insert(QStringLiteral("revision"), m_rackRevision);
    return res;
}

void Backend::renderOfflineFrames(float *stereoOut, int frameCount) {
    if (!m_hasBackgroundIoModules) {
        m_engine.renderInterleaved(stereoOut, frameCount);
        return;
    }
    // Chunk renders well below RecModule's ring capacity so offline recording never drops frames.
    constexpr int kChunkFrames = 32768;
    int rendered = 0;
    while (rendered < frameCount) {
        const int n = std::min(kChunkFrames, frameCount - rendered);
        m_engine.renderInterleaved(stereoOut + static_cast<size_t>(rendered) * 2, n);
        m_engine.flushBackgroundIo();
        rendered += n;
    }
}

void Backend::flushBackgroundIo() {
    m_engine.flushBackgroundIo();
}

bool Backend::setRecorderOutputPath(const QString &moduleId, const QString &filePath) {
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.id == moduleId && m.type == QLatin1String("rec"))
            return m_engine.setStateParam(moduleId, QStringLiteral("outputPath"), filePath);
    }
    return false;
}

void Backend::setSocketTooltipsEnabled(bool enabled) {
    if (m_socketTooltipsEnabled == enabled)
        return;
    m_socketTooltipsEnabled = enabled;
    if (!enabled) {
        m_engine.clearHoverProbe();
        m_socketProbeText.clear();
        m_socketProbeClipping = false;
    } else if (!m_hoveredModId.isEmpty()) {
        setHoveredJack(m_hoveredModId, m_hoveredPortId, m_hoveredIsOutput);
    }
    emit socketProbeChanged();
}

void Backend::setHoveredJack(const QString &moduleId, const QString &portId, bool isOutput) {
    m_hoveredModId = moduleId;
    m_hoveredPortId = portId;
    m_hoveredIsOutput = isOutput;
    m_probeHasHold = false;
    m_probeClipAt = 0;
    m_probeClipReason.clear();
    m_socketProbeClipping = false;

    QString specLine = QStringLiteral("%1.%2").arg(moduleId, portId);
    m_hoveredSignalType = QStringLiteral("any");
    for (const eurorack::ModulePlacement &m : m_topology.modules) {
        if (m.id != moduleId)
            continue;
        if (const eurorack::ModuleDefinition *def = m_registry.moduleDefinition(m.type)) {
            const auto &ports = isOutput ? def->ui.outputs : def->ui.inputs;
            for (const eurorack::PortDef &raw : ports) {
                if (raw.port == portId) {
                    const eurorack::PortDef p = eurorack::PluginRegistry::normalizePort(raw, !isOutput);
                    m_hoveredSignalType = eurorack::signalTypeName(p.signal);
                    const QString maxStr = p.maxVoltage > 0.0
                                               ? QStringLiteral("+%1").arg(p.maxVoltage, 0, 'f', 0)
                                               : QString::number(p.maxVoltage, 'f', 0);
                    specLine = QStringLiteral("%1.%2 · %3 · %4..%5V")
                                   .arg(moduleId, portId, m_hoveredSignalType)
                                   .arg(p.minVoltage, 0, 'f', 0)
                                   .arg(maxStr);
                    break;
                }
            }
        }
        break;
    }
    m_hoveredSpecLine = specLine;

    if (m_socketTooltipsEnabled) {
        m_engine.setHoverProbe(moduleId, portId, isOutput);
        m_socketProbeText = m_hoveredSpecLine;
    } else {
        m_engine.clearHoverProbe();
        m_socketProbeText.clear();
    }
    emit socketProbeChanged();
}

void Backend::clearHoveredJack() {
    m_hoveredModId.clear();
    m_hoveredPortId.clear();
    m_hoveredSpecLine.clear();
    m_probeHasHold = false;
    m_probeClipAt = 0;
    m_probeClipReason.clear();
    m_engine.clearHoverProbe();
    if (!m_socketProbeText.isEmpty() || m_socketProbeClipping) {
        m_socketProbeText.clear();
        m_socketProbeClipping = false;
        emit socketProbeChanged();
    }
}

void Backend::applySocketInspectionReport(const QJsonObject &report) {
    int clippedCount = 0;
    m_socketDiagnostics = buildSocketDiagnosticRows(report, &clippedCount);
    m_socketClippedCount = clippedCount;
    m_socketScanCompleted = true;
    m_socketScanStale = false;
    const int portCount = report.value(QStringLiteral("portCount")).toInt();
    const int inCount = report.value(QStringLiteral("inputPortCount")).toInt();
    const int outCount = report.value(QStringLiteral("outputPortCount")).toInt();
    const double dur = report.value(QStringLiteral("durationSeconds")).toDouble();
    if (m_socketDiagnostics.isEmpty()) {
        m_socketScanStatus = tr("0 clipped · %1 sockets (%2 in / %3 out) scanned over %4 s — all signals within rails.")
                                 .arg(portCount).arg(inCount).arg(outCount).arg(dur, 0, 'f', 1);
    } else {
        m_socketScanStatus = tr("%1 issue(s) (%2 clipped) across %3 sockets (%4 in / %5 out · %6 s).")
                                 .arg(m_socketDiagnostics.size()).arg(clippedCount)
                                 .arg(portCount).arg(inCount).arg(outCount).arg(dur, 0, 'f', 1);
    }
    emit socketDiagnosticsChanged();
}

void Backend::runSocketDiagnostics(double durationSeconds) {
    if (m_topology.modules.isEmpty()) {
        m_socketDiagnostics.clear();
        m_socketClippedCount = 0;
        m_socketScanCompleted = false;
        m_socketScanStale = false;
        m_socketScanStatus = tr("Add modules before scanning sockets.");
        emit socketDiagnosticsChanged();
        return;
    }
    if (m_socketScanThread) {
        if (m_socketScanThread->isRunning())
            return;
        m_socketScanThread->wait();
        delete m_socketScanThread;
        m_socketScanThread = nullptr;
    }

    const double clampedDur = eurorack::clampVal(durationSeconds, 1.0, 16.0);
    const quint64 gen = ++m_socketScanGeneration;
    const eurorack::RackTopology snapshot = m_topology;
    const int sr = m_engine.sampleRate();
    eurorack::PluginRegistry *reg = &m_registry;
    QPointer<Backend> self(this);

    m_socketScanRunning = true;
    m_socketScanStale = false;
    m_socketScanStatus = tr("Scanning all IN/OUT sockets (%1 s offline pass)...").arg(clampedDur, 0, 'f', 1);
    emit socketDiagnosticsChanged();

    QThread *thread = QThread::create([self, reg, snapshot, sr, clampedDur, gen]() {
        // Never share live MidiService across threads during offline scan.
        const QJsonObject rep = eurorack::RackEngine::inspectAllModules(
            reg, nullptr, snapshot, sr, clampedDur, 2);
        QMetaObject::invokeMethod(
            self.data(),
            [self, rep, gen]() {
                if (!self || gen != self->m_socketScanGeneration)
                    return;
                self->m_socketScanRunning = false;
                if (rep.contains(QStringLiteral("error"))) {
                    self->m_socketScanStatus = rep.value(QStringLiteral("message")).toString();
                    emit self->socketDiagnosticsChanged();
                    return;
                }
                self->applySocketInspectionReport(rep);
            },
            Qt::QueuedConnection);
    });
    m_socketScanThread = thread;
    connect(thread, &QThread::finished, this, [this, thread]() {
        if (m_socketScanThread == thread)
            m_socketScanThread = nullptr;
        thread->deleteLater();
    });
    thread->start();
}

eurorack::DiagnosticReport Backend::diagnosticReport() const {
    if (m_diagnosticsDirty) {
        m_cachedDiagnostics = eurorack::analyseRackConnections(m_topology, m_registry);
        m_diagnosticsDirty = false;
    }
    return m_cachedDiagnostics;
}

QVariantList Backend::debugIssues() const {
    return diagnosticReport().issuesToVariantList();
}

int Backend::debugIssueCount() const {
    return static_cast<int>(diagnosticReport().issues.size());
}

QVariantMap Backend::debugReportMap() const {
    return diagnosticReport().toJson().toVariantMap();
}

bool Backend::startAudioAnalysis(double durationSeconds) {
    if (!m_playing) {
        m_analysisStatus = tr("Press Start before measuring live audio.");
        emit analysisChanged();
        return false;
    }
    const double clampedSec = eurorack::clampVal(durationSeconds, 0.5, 10.0);
    const int targetFrames = static_cast<int>(std::round(clampedSec * m_engine.sampleRate()));
    if (!m_engine.startCapture(targetFrames))
        return false;
    m_analysisRunning = true;
    m_analysisProgress = 0.0;
    m_analysisStatus = tr("Capturing %1 s of stereo output...").arg(clampedSec, 0, 'f', 1);
    emit analysisChanged();
    return true;
}

void Backend::cancelAudioAnalysis() {
    m_engine.cancelCapture();
    if (m_analysisRunning) {
        m_analysisRunning = false;
        m_analysisProgress = 0.0;
        m_analysisStatus = tr("Measurement cancelled.");
        emit analysisChanged();
    }
}

void Backend::copyAnalysisJsonToClipboard() {
    if (m_analysisJson.isEmpty())
        return;
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(m_analysisJson);
    m_analysisStatus = tr("Copied analysis JSON to clipboard.");
    emit analysisChanged();
}

QVariantMap Backend::analyzeOfflineAudio(double durationSeconds) {
    const double clampedSec = eurorack::clampVal(durationSeconds, 0.25, 10.0);
    const int frames = static_cast<int>(std::round(clampedSec * m_engine.sampleRate()));
    std::vector<float> interleaved(static_cast<size_t>(frames) * 2, 0.0f);
    if (m_playing) {
        // Never race with the active RT audio callback or live MidiService.
        eurorack::RackEngine offline(&m_registry, nullptr, m_engine.sampleRate(), m_engine.blockSize());
        QString err;
        if (offline.applyTopology(m_topology, &err, true))
            offline.renderInterleaved(interleaved.data(), frames);
    } else {
        m_engine.renderInterleaved(interleaved.data(), frames);
    }
    std::vector<float> left(static_cast<size_t>(frames));
    std::vector<float> right(static_cast<size_t>(frames));
    for (int i = 0; i < frames; ++i) {
        left[static_cast<size_t>(i)] = interleaved[static_cast<size_t>(i * 2)];
        right[static_cast<size_t>(i)] = interleaved[static_cast<size_t>(i * 2 + 1)];
    }
    const eurorack::AudioAnalysisReport rep =
        eurorack::analyzeStereoAudio(left.data(), right.data(), frames, m_engine.sampleRate());
    applyAudioAnalysisReport(rep);
    return m_analysisReport;
}

void Backend::applyAudioAnalysisReport(const eurorack::AudioAnalysisReport &rep) {
    m_analysisReport = rep.toVariantMap();
    m_analysisJson = QString::fromUtf8(QJsonDocument(rep.toJson()).toJson(QJsonDocument::Indented));
    m_analysisStatus = tr("Measured %1 s (%2 kHz).").arg(rep.durationSeconds, 0, 'f', 1).arg(rep.sampleRate / 1000.0, 0, 'f', 0);
    emit analysisChanged();
}

void Backend::recordAgentActivity(const QString &tool, const QString &status,
                                  const QVariantMap &summary, int durationMs) {
    QVariantMap entry;
    entry.insert(QStringLiteral("tool"), tool);
    entry.insert(QStringLiteral("status"), status);
    entry.insert(QStringLiteral("durationMs"), durationMs);
    entry.insert(QStringLiteral("timestamp"), QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")));
    entry.insert(QStringLiteral("summary"), summary);
    m_agentActivity.prepend(entry);
    while (m_agentActivity.size() > 50)
        m_agentActivity.removeLast();
    emit agentActivityChanged();
}

void Backend::setAgentPresentation(const QString &caption, const QString &moduleId) {
    m_agentCaption = caption;
    m_agentHighlightModuleId = moduleId;
    emit agentCaptionChanged();
}

void Backend::clearAgentPresentation() {
    if (m_agentCaption.isEmpty() && m_agentHighlightModuleId.isEmpty())
        return;
    m_agentCaption.clear();
    m_agentHighlightModuleId.clear();
    emit agentCaptionChanged();
}

void Backend::refreshTelemetryNow() {
    m_engine.flushBackgroundIo();
    const eurorack::TelemetrySnapshot snap = m_engine.telemetry();

    // Quantize LED levels to 0.02 steps and only emit ledsChanged() when at least one LED changes.
    QVariantMap nextLeds;
    for (auto it = snap.leds.constBegin(); it != snap.leds.constEnd(); ++it) {
        QVariantMap modMap;
        for (auto lit = it.value().constBegin(); lit != it.value().constEnd(); ++lit)
            modMap.insert(lit.key(), std::round(lit.value() * 50.0) / 50.0);
        nextLeds.insert(it.key(), modMap);
    }
    if (nextLeds != m_leds) {
        m_leds = std::move(nextLeds);
        emit ledsChanged();
    }

    // Only build/emit analyzer traces when the rack actually contains scope/spectrum/spectrogram/plot.
    if (m_hasAnalyzerModules) {
        m_moduleTraces = m_engine.moduleTraces();
        emit moduleTracesChanged();
    } else if (!m_moduleTraces.isEmpty()) {
        m_moduleTraces.clear();
        emit moduleTracesChanged();
    }

    const double peakL = std::round(snap.masterPeakL * 100.0) / 100.0;
    const double peakR = std::round(snap.masterPeakR * 100.0) / 100.0;
    m_audio.adaptLatencyIfNeeded();
    const int loadPct = m_audio.renderLoadPercent();
    const int xruns = m_audio.xrunCount();
    const bool metaChanged = (peakL != m_masterPeakL || peakR != m_masterPeakR
                              || loadPct != m_lastRenderLoadPercent || xruns != m_lastXrunCount);
    m_masterPeakL = peakL;
    m_masterPeakR = peakR;
    m_lastRenderLoadPercent = loadPct;
    m_lastXrunCount = xruns;
    for (int i = 0; i < static_cast<int>(snap.masterWave.size()) && i < m_masterWave.size(); ++i)
        m_masterWave[i] = static_cast<double>(snap.masterWave[static_cast<size_t>(i)]);

    // Update live hovered-socket voltage probe readout with 400 ms peak hold.
    if (m_socketTooltipsEnabled && !m_hoveredModId.isEmpty()) {
        const eurorack::SocketProbeReading rd = m_engine.hoverProbeReading();
        if (rd.valid && rd.samples > 0) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            constexpr qint64 kHoldMs = 400;
            if (!m_probeHasHold) {
                m_probeHoldMin = rd.minV;
                m_probeHoldMax = rd.maxV;
                m_probeHoldMinAt = nowMs;
                m_probeHoldMaxAt = nowMs;
                m_probeHasHold = true;
            } else {
                if (rd.minV <= m_probeHoldMin || nowMs - m_probeHoldMinAt >= kHoldMs) {
                    m_probeHoldMin = rd.minV;
                    m_probeHoldMinAt = nowMs;
                }
                if (rd.maxV >= m_probeHoldMax || nowMs - m_probeHoldMaxAt >= kHoldMs) {
                    m_probeHoldMax = rd.maxV;
                    m_probeHoldMaxAt = nowMs;
                }
            }
            if (rd.clipped) {
                m_probeClipAt = nowMs;
                m_probeClipReason = rd.clipReason;
            }
            const bool clipActive = (m_probeClipAt > 0 && (nowMs - m_probeClipAt) < kProbeClipHoldMs);
            if (!clipActive)
                m_probeClipReason.clear();

            QString live = QStringLiteral("now %1 · min %2 · max %3")
                               .arg(formatSignedVolts(rd.currentV),
                                    formatSignedVolts(m_probeHoldMin),
                                    formatSignedVolts(m_probeHoldMax));
            if (m_hoveredSignalType == QStringLiteral("audio") || m_hoveredSignalType == QStringLiteral("any")) {
                live += QStringLiteral(" · RMS %1V").arg(rd.rmsV, 0, 'f', 2);
                const double holdPeak = std::max(std::abs(m_probeHoldMin), std::abs(m_probeHoldMax));
                const double rail = std::max(std::abs(rd.limitMinV), std::abs(rd.limitMaxV));
                if (rail > 1e-6 && holdPeak > 1e-4) {
                    const double hdrDb = eurorack::clampVal(20.0 * std::log10(rail / holdPeak), -60.0, 99.0);
                    live += QStringLiteral(" · HDR %1%2 dB")
                                .arg(hdrDb >= 0.0 ? QStringLiteral("+") : QString())
                                .arg(hdrDb, 0, 'f', 1);
                }
            }
            if (clipActive)
                live += QStringLiteral(" · CLIP (%1)").arg(m_probeClipReason);

            const QString nextText = m_hoveredSpecLine + QStringLiteral("   |   ") + live;
            if (nextText != m_socketProbeText || clipActive != m_socketProbeClipping) {
                m_socketProbeText = nextText;
                m_socketProbeClipping = clipActive;
                emit socketProbeChanged();
            }
        }
    }

    // Poll live stereo capture progress and run native C++ Audio Analysis upon completion.
    if (m_analysisRunning) {
        if (m_engine.isCaptureReady()) {
            std::vector<float> left, right;
            if (m_engine.takeCapture(left, right)) {
                const eurorack::AudioAnalysisReport rep =
                    eurorack::analyzeStereoAudio(left.data(), right.data(),
                                                 static_cast<int>(left.size()), m_engine.sampleRate());
                m_analysisReport = rep.toVariantMap();
                m_analysisJson = QString::fromUtf8(QJsonDocument(rep.toJson()).toJson(QJsonDocument::Indented));
                m_analysisStatus = tr("Measured %1 s (%2 kHz).")
                                       .arg(rep.durationSeconds, 0, 'f', 1)
                                       .arg(rep.sampleRate / 1000.0, 0, 'f', 0);
            }
            m_analysisRunning = false;
            m_analysisProgress = 1.0;
            emit analysisChanged();
        } else if (m_engine.isCaptureActive()) {
            m_analysisProgress = m_engine.captureProgress();
            emit analysisChanged();
        } else {
            m_analysisRunning = false;
            m_analysisProgress = 0.0;
            emit analysisChanged();
        }
    }

    if (metaChanged)
        emit telemetryChanged();
}
