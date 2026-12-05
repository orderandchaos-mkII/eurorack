#pragma once

#include "dsp_math.h"

#include <QHash>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <vector>

namespace eurorack {

class MidiService;

enum class SignalType {
    Audio,
    Cv,
    Gate,
    Trigger,
    Any,
    OctoLink
};

inline QString signalTypeName(SignalType type) {
    switch (type) {
    case SignalType::Audio: return QStringLiteral("audio");
    case SignalType::Cv: return QStringLiteral("cv");
    case SignalType::Gate: return QStringLiteral("gate");
    case SignalType::Trigger: return QStringLiteral("trigger");
    case SignalType::OctoLink: return QStringLiteral("octo-link");
    case SignalType::Any: return QStringLiteral("any");
    }
    return QStringLiteral("any");
}

struct PortDef {
    QString id;
    QString label;
    QString port;
    SignalType signal = SignalType::Any;
    double minVoltage = -5.0;
    double maxVoltage = 5.0;
    double normalVoltage = 0.0;
    bool hasExplicitVoltage = false;
};

enum class ControlKind {
    Knob,
    Switch,
    Button
};

struct ControlDef {
    QString id;
    QString label;
    QString param;
    ControlKind kind = ControlKind::Knob;
    double min = 0.0;
    double max = 1.0;
    double defaultValue = 0.0;
    double step = 0.0;
    QList<double> values;
    QStringList positions;
    bool small = false;
    bool momentary = false;
};

struct SocketColumn {
    QString label;
    int columns = 1;
    QStringList ports;
};

struct StateDef {
    QString param;
    QJsonValue defaultValue;
    QStringList allowedValues;
};

struct UiContract {
    QStringList leds;
    QList<ControlDef> knobs;
    QList<ControlDef> switches;
    QList<ControlDef> buttons;
    QList<StateDef> state;
    QList<PortDef> inputs;
    QList<PortDef> outputs;
    QList<SocketColumn> socketColumns;
    bool staggeredSockets = false;
    bool staggeredKnobs = false;
};

class DspModule {
public:
    virtual ~DspModule() = default;

    virtual QString typeId() const = 0;
    virtual bool isAudioOutput() const { return false; }
    virtual void process() = 0;
    virtual void reset() = 0;

    virtual void onInputConnected(const QString &port) { Q_UNUSED(port); }
    virtual void onInputDisconnected(const QString &port) { Q_UNUSED(port); }
    virtual void setMidiService(MidiService *midi) { Q_UNUSED(midi); }
    virtual bool setGateVelocity(int track, int step, double velocity) {
        Q_UNUSED(track);
        Q_UNUSED(step);
        Q_UNUSED(velocity);
        return false;
    }
    // Optional lock-free visual trace (up to 64 normalized floats) for Scope/Spectrum/Spectro/Plot.
    virtual int copyDisplayTrace(float *outBuf, int maxSamples) const {
        Q_UNUSED(outBuf);
        Q_UNUSED(maxSamples);
        return 0;
    }
    // Optional non-RT background flush (called from GUI timer, e.g., libsndfile WAV writer).
    virtual void flushBackgroundIo() {}

    virtual void setParam(const QString &id, double value) = 0;
    virtual void setStateParam(const QString &id, const QJsonValue &value) {
        Q_UNUSED(id);
        Q_UNUSED(value);
    }
    virtual double param(const QString &id) const = 0;
    virtual bool hasParam(const QString &id) const = 0;
    virtual QHash<QString, double> allParams() const = 0;
    // Optional zero-lookup pointer accessors for RT audio thread (must remain valid for module lifetime).
    virtual const double *paramPointer(const QString &id) const { Q_UNUSED(id); return nullptr; }
    virtual const double *ledPointer(const QString &ledId) const { Q_UNUSED(ledId); return nullptr; }

    virtual float *inputBuffer(const QString &port) = 0;
    virtual int inputBufferLength(const QString &port) const = 0;
    virtual const float *outputBuffer(const QString &port) const = 0;
    virtual int outputBufferLength(const QString &port) const = 0;

    virtual QHash<QString, double> leds() const { return {}; }
    virtual double ledValue(const QString &ledId) const { return leds().value(ledId, 0.0); }

    int sampleRate() const { return m_sampleRate; }
    void setSampleRate(int sr) { m_sampleRate = sr > 0 ? sr : static_cast<int>(kDefaultSampleRate); }
    int blockSize() const { return m_blockSize; }

protected:
    DspModule(int sampleRate, int blockSize)
        : m_sampleRate(sampleRate), m_blockSize(blockSize) {}

    int m_sampleRate;
    int m_blockSize;
};

enum class ModuleRole {
    Normal,
    AudioOutput
};

using CreateDspFn = std::function<std::unique_ptr<DspModule>(int sampleRate, int blockSize)>;

struct ModuleDefinition {
    QString id;
    QString name;
    int hp = 4;
    QString colorToken = QStringLiteral("module-color-one");
    QString category = QStringLiteral("utility");
    ModuleRole role = ModuleRole::Normal;
    UiContract ui;
    CreateDspFn createDsp;
};

struct PluginManifest {
    QString id;
    QString name;
    QString version = QStringLiteral("1.0.0");
    int apiVersion = kPluginApiVersion;
    int patchVersion = 1;
    QList<ModuleDefinition> modules;
    // Optional inline translation catalogs keyed by Omarchy language code (e.g. "da", "de", "pt-BR")
    // mapping English source strings -> localized strings.
    QHash<QString, QHash<QString, QString>> translations;
    // Optional directory containing external <code>.json translation catalogs (auto-discovered
    // from <pluginDir>/<pluginId>.i18n when loading shared-library plugins).
    QString translationDirectory;
};

// External shared-library plugins export a C symbol returning a PluginManifest*:
// extern "C" const eurorack::PluginManifest *eurorack_plugin_manifest_v1();
using PluginEntryFn = const PluginManifest *(*)();
constexpr const char *kPluginEntrySymbol = "eurorack_plugin_manifest_v1";

// Authoritative plugin and module contract registry modeled on eurorack-js.
class PluginRegistry : public QObject {
    Q_OBJECT

public:
    explicit PluginRegistry(int sampleRate = 44100, int blockSize = kDefaultBlockSize,
                            QObject *parent = nullptr);

    bool registerPlugin(const PluginManifest &manifest, QString *error = nullptr);
    bool unregisterPlugin(const QString &pluginId, const QStringList &activeModuleTypes = {},
                          QString *error = nullptr);
    int loadPluginsFromDirectory(const QString &directoryPath, QStringList *errors = nullptr);

    bool hasModule(const QString &moduleId) const;
    const ModuleDefinition *moduleDefinition(const QString &moduleId) const;
    QList<const ModuleDefinition *> allModuleDefinitions() const;
    QStringList allModuleIds() const;
    QString pluginForModule(const QString &moduleId) const;
    const PluginManifest *plugin(const QString &pluginId) const;
    QStringList pluginIds() const;
    int moduleOrder(const QString &moduleId) const;

    QHash<QString, int> patchDependencies(const QStringList &moduleTypes) const;
    bool validatePatchDependencies(const QHash<QString, int> &requiredPlugins,
                                   QString *error = nullptr) const;
    bool validateModuleParam(const QString &moduleId, const QString &param, double value,
                             QString *error = nullptr) const;
    bool isStateParam(const QString &moduleId, const QString &param) const;
    bool validateModuleStateParam(const QString &moduleId, const QString &param,
                                  const QJsonValue &value, QString *error = nullptr) const;
    bool validateCablePorts(const QString &fromType, const QString &fromPort,
                            const QString &toType, const QString &toPort,
                            PortDef *outDestinationPort = nullptr,
                            QString *error = nullptr) const;

    static const QStringList &categoryOrder();
    static const QList<int> &validHpWidths();
    static PortDef normalizePort(const PortDef &port, bool isInput);

    int sampleRate() const { return m_sampleRate; }
    void setSampleRate(int sr) { m_sampleRate = sr > 0 ? sr : static_cast<int>(kDefaultSampleRate); }
    int blockSize() const { return m_blockSize; }

signals:
    void pluginRegistered(const QString &pluginId, const QStringList &moduleIds);
    void pluginUnregistered(const QString &pluginId, const QStringList &moduleIds);

private:
    bool validateManifest(const PluginManifest &manifest, QString *error) const;
    bool validateModule(const ModuleDefinition &def, QString *error) const;

    int m_sampleRate;
    int m_blockSize;
    QHash<QString, PluginManifest> m_plugins;
    QHash<QString, ModuleDefinition> m_modules;
    QHash<QString, QString> m_moduleOwners;
    QHash<QString, int> m_moduleOrder;
    int m_nextOrder = 0;
};

} // namespace eurorack
