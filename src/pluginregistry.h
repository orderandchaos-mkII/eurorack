#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace eurorack {

class MidiService;

constexpr int kPluginApiVersion = 1;
constexpr int kDefaultBlockSize = 256;
constexpr double kDefaultSampleRate = 44100.0;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

inline double finiteOr(double v, double fallback = 0.0) {
    return std::isfinite(v) ? v : fallback;
}

inline double clampVal(double v, double lo = 0.0, double hi = 1.0) {
    if (!std::isfinite(v))
        return lo;
    return std::min(hi, std::max(lo, v));
}

inline double expMap(double norm, double minVal, double maxVal) {
    return minVal * std::pow(maxVal / minVal, clampVal(norm));
}

inline double wrapPhase(double phase) {
    if (!std::isfinite(phase))
        return 0.0;
    double wrapped = phase - std::floor(phase);
    return wrapped >= 1.0 ? 0.0 : wrapped;
}

inline double polyBlep(double phase, double phaseIncrement) {
    if (!std::isfinite(phaseIncrement) || phaseIncrement <= 0.0)
        return 0.0;
    if (phase < phaseIncrement) {
        double x = phase / phaseIncrement;
        return x + x - x * x - 1.0;
    }
    if (phase > 1.0 - phaseIncrement) {
        double x = (phase - 1.0) / phaseIncrement;
        return x * x + x + x + 1.0;
    }
    return 0.0;
}

inline double softLimitVoltage(double value, double limit, double kneeRatio = 0.96) {
    if (!std::isfinite(value))
        return 0.0;
    double safeLimit = std::max(0.0, finiteOr(limit));
    if (safeLimit == 0.0)
        return 0.0;
    double ratio = std::min(0.999999, std::max(0.0, finiteOr(kneeRatio, 0.96)));
    double knee = safeLimit * ratio;
    double amount = std::abs(value);
    if (amount <= knee)
        return value;
    double width = safeLimit - knee;
    double limited = knee + width * (1.0 - std::exp(-(amount - knee) / width));
    return (value < 0.0 ? -1.0 : 1.0) * std::min(safeLimit, limited);
}

inline double quietVal(double v) {
    return std::abs(v) < 1e-24 ? 0.0 : v;
}

class SlewFilter {
public:
    explicit SlewFilter(double sampleRate = kDefaultSampleRate, double timeMs = 5.0)
        : m_sampleRate(sampleRate) {
        setTimeMs(timeMs);
    }

    void setTimeMs(double ms) {
        m_coeff = 1.0 - std::exp(-1000.0 / (m_sampleRate * std::max(0.1, ms)));
    }

    double process(double input) {
        if (!std::isfinite(input))
            return m_state;
        m_state += m_coeff * (input - m_state);
        if (std::abs(m_state) < 1e-15 && std::abs(input) < 1e-15)
            m_state = 0.0;
        return m_state;
    }

    void reset(double value = 0.0) { m_state = finiteOr(value); }

private:
    double m_sampleRate = kDefaultSampleRate;
    double m_coeff = 1.0;
    double m_state = 0.0;
};

enum class SignalType {
    Audio,
    Cv,
    Gate,
    Trigger,
    Any
};

inline QString signalTypeName(SignalType type) {
    switch (type) {
    case SignalType::Audio: return QStringLiteral("audio");
    case SignalType::Cv: return QStringLiteral("cv");
    case SignalType::Gate: return QStringLiteral("gate");
    case SignalType::Trigger: return QStringLiteral("trigger");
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
};

struct SocketColumn {
    QString label;
    int columns = 1;
    QStringList ports;
};

struct UiContract {
    QStringList leds;
    QList<ControlDef> knobs;
    QList<ControlDef> switches;
    QList<ControlDef> buttons;
    QList<PortDef> inputs;
    QList<PortDef> outputs;
    QList<SocketColumn> socketColumns;
    bool staggeredSockets = false;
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

    virtual void setParam(const QString &id, double value) = 0;
    virtual double param(const QString &id) const = 0;
    virtual bool hasParam(const QString &id) const = 0;
    virtual QHash<QString, double> allParams() const = 0;

    virtual float *inputBuffer(const QString &port) = 0;
    virtual int inputBufferLength(const QString &port) const = 0;
    virtual const float *outputBuffer(const QString &port) const = 0;
    virtual int outputBufferLength(const QString &port) const = 0;

    virtual QHash<QString, double> leds() const { return {}; }

    int sampleRate() const { return m_sampleRate; }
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
    bool validateCablePorts(const QString &fromType, const QString &fromPort,
                            const QString &toType, const QString &toPort,
                            PortDef *outDestinationPort = nullptr,
                            QString *error = nullptr) const;

    static const QStringList &categoryOrder();
    static const QList<int> &validHpWidths();
    static PortDef normalizePort(const PortDef &port, bool isInput);

    int sampleRate() const { return m_sampleRate; }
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
