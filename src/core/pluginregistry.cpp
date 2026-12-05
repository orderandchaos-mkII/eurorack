#include "pluginregistry.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QLibrary>
#include <QRegularExpression>
#include <QSet>

#include <limits>

namespace eurorack {

namespace {

bool isValidSlug(const QString &id) {
    static const QRegularExpression re(QStringLiteral("^[a-z0-9]+(?:-[a-z0-9]+)*$"));
    return re.match(id).hasMatch();
}

bool isValidColorToken(const QString &token) {
    static const QSet<QString> tokens{
        QStringLiteral("module-color-one"),   QStringLiteral("module-color-two"),
        QStringLiteral("module-color-three"), QStringLiteral("module-color-four"),
        QStringLiteral("module-color-five"),  QStringLiteral("module-color-six"),
        QStringLiteral("module-color-seven"), QStringLiteral("module-color-eight"),
        QStringLiteral("module-color-nine"),  QStringLiteral("module-color-ten"),
        QStringLiteral("module-color-eleven"), QStringLiteral("module-color-twelve"),
    };
    return tokens.contains(token);
}

QList<ControlDef> allControls(const UiContract &ui) {
    QList<ControlDef> all;
    all.reserve(ui.knobs.size() + ui.switches.size() + ui.buttons.size());
    all.append(ui.knobs);
    all.append(ui.switches);
    all.append(ui.buttons);
    return all;
}

bool isValueLegalForControl(const ControlDef &ctrl, double value) {
    if (!std::isfinite(value))
        return false;
    if (!ctrl.values.isEmpty()) {
        for (double allowed : ctrl.values) {
            if (std::abs(allowed - value) < 1e-9)
                return true;
        }
        return false;
    }
    if (ctrl.kind == ControlKind::Switch)
        return value == 0.0 || value == 1.0;
    if (ctrl.kind == ControlKind::Button)
        return value == 0.0 || value == 1.0;
    return value >= ctrl.min - 1e-9 && value <= ctrl.max + 1e-9;
}

} // namespace

PluginRegistry::PluginRegistry(int sampleRate, int blockSize, QObject *parent)
    : QObject(parent),
      m_sampleRate(sampleRate > 0 ? sampleRate : 44100),
      m_blockSize(blockSize > 0 ? blockSize : kDefaultBlockSize) {}

const QStringList &PluginRegistry::categoryOrder() {
    static const QStringList order{
        QStringLiteral("midi"),       QStringLiteral("clock"),      QStringLiteral("sequencer"),
        QStringLiteral("quantizer"),  QStringLiteral("source"),     QStringLiteral("voice"),
        QStringLiteral("filter"),     QStringLiteral("modulation"), QStringLiteral("effect"),
        QStringLiteral("utility"),    QStringLiteral("output"),     QStringLiteral("other"),
    };
    return order;
}

const QList<int> &PluginRegistry::validHpWidths() {
    static const QList<int> widths{2, 3, 4, 6, 8, 10, 12, 14, 16};
    return widths;
}

PortDef PluginRegistry::normalizePort(const PortDef &port, bool isInput) {
    PortDef out = port;
    if (out.port.isEmpty())
        out.port = out.id;
    if (!out.hasExplicitVoltage) {
        switch (out.signal) {
        case SignalType::Audio:
        case SignalType::Cv:
            out.minVoltage = -5.0;
            out.maxVoltage = 5.0;
            out.normalVoltage = 0.0;
            break;
        case SignalType::Gate:
        case SignalType::Trigger:
            out.minVoltage = 0.0;
            out.maxVoltage = 10.0;
            out.normalVoltage = 0.0;
            break;
        case SignalType::OctoLink:
            out.minVoltage = 0.0;
            out.maxVoltage = 0.0;
            out.normalVoltage = 0.0;
            break;
        case SignalType::Any:
            out.minVoltage = -10.0;
            out.maxVoltage = 10.0;
            out.normalVoltage = 0.0;
            break;
        }
    }
    if (!isInput)
        out.normalVoltage = 0.0;
    return out;
}

bool PluginRegistry::validateManifest(const PluginManifest &manifest, QString *error) const {
    auto fail = [&](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };

    if (!isValidSlug(manifest.id))
        return fail(QStringLiteral("Plugin manifest has an invalid id: \"%1\"").arg(manifest.id));
    if (manifest.name.trimmed().isEmpty())
        return fail(QStringLiteral("Plugin \"%1\" has an invalid name").arg(manifest.id));
    if (manifest.version.trimmed().isEmpty())
        return fail(QStringLiteral("Plugin \"%1\" has an invalid version").arg(manifest.id));
    if (manifest.apiVersion != kPluginApiVersion) {
        return fail(QStringLiteral("Plugin \"%1\" requires API %2; host provides %3")
                        .arg(manifest.id)
                        .arg(manifest.apiVersion)
                        .arg(kPluginApiVersion));
    }
    if (manifest.patchVersion < 1)
        return fail(QStringLiteral("Plugin \"%1\" has an invalid patchVersion").arg(manifest.id));
    if (manifest.modules.isEmpty())
        return fail(QStringLiteral("Plugin \"%1\" must provide at least one module").arg(manifest.id));
    return true;
}

bool PluginRegistry::validateModule(const ModuleDefinition &def, QString *error) const {
    auto fail = [&](const QString &msg) {
        if (error)
            *error = msg;
        return false;
    };

    if (!isValidSlug(def.id))
        return fail(QStringLiteral("Module \"%1\" has an invalid id").arg(def.id));
    if (def.name.trimmed().isEmpty())
        return fail(QStringLiteral("Module \"%1\" has an invalid name").arg(def.id));
    if (!validHpWidths().contains(def.hp))
        return fail(QStringLiteral("Module \"%1\" has invalid hp: %2").arg(def.id).arg(def.hp));
    if (!categoryOrder().contains(def.category))
        return fail(QStringLiteral("Module \"%1\" has invalid category: %2").arg(def.id, def.category));
    if (!isValidColorToken(def.colorToken))
        return fail(QStringLiteral("Module \"%1\" has invalid color token: %2").arg(def.id, def.colorToken));
    if (!def.createDsp)
        return fail(QStringLiteral("Module \"%1\" is missing createDsp factory").arg(def.id));

    QSet<QString> seenParams;
    for (const ControlDef &ctrl : allControls(def.ui)) {
        if (ctrl.param.isEmpty())
            return fail(QStringLiteral("Module \"%1\" has control missing param").arg(def.id));
        if (seenParams.contains(ctrl.param))
            return fail(QStringLiteral("Module \"%1\" has duplicate control parameter \"%2\"").arg(def.id, ctrl.param));
        seenParams.insert(ctrl.param);

        if (ctrl.kind == ControlKind::Knob) {
            if (!std::isfinite(ctrl.min) || !std::isfinite(ctrl.max) || ctrl.min >= ctrl.max)
                return fail(QStringLiteral("Module \"%1\" knob \"%2\" has an invalid range").arg(def.id, ctrl.param));
        }
        if (!isValueLegalForControl(ctrl, ctrl.defaultValue))
            return fail(QStringLiteral("Module \"%1\" control \"%2\" has an invalid default").arg(def.id, ctrl.param));
    }

    QSet<QString> seenLeds;
    for (const QString &led : def.ui.leds) {
        if (led.isEmpty() || seenLeds.contains(led))
            return fail(QStringLiteral("Module \"%1\" has invalid or duplicate LED \"%2\"").arg(def.id, led));
        seenLeds.insert(led);
    }

    auto validatePorts = [&](const QList<PortDef> &ports, bool isInput) -> bool {
        QSet<QString> seenPorts;
        for (const PortDef &raw : ports) {
            const PortDef port = normalizePort(raw, isInput);
            if (port.id.isEmpty() || port.port.isEmpty())
                return fail(QStringLiteral("Module \"%1\" has port missing id/port").arg(def.id));
            if (seenPorts.contains(port.port)) {
                return fail(QStringLiteral("Module \"%1\" has duplicate %2 port \"%3\"")
                                .arg(def.id, isInput ? QStringLiteral("input") : QStringLiteral("output"), port.port));
            }
            seenPorts.insert(port.port);
            if (!std::isfinite(port.minVoltage) || !std::isfinite(port.maxVoltage)
                || port.minVoltage > port.maxVoltage) {
                return fail(QStringLiteral("Module \"%1\" port \"%2\" has invalid voltage range").arg(def.id, port.port));
            }
            if (isInput && (port.normalVoltage < port.minVoltage || port.normalVoltage > port.maxVoltage)) {
                return fail(QStringLiteral("Module \"%1\" input \"%2\" has normal voltage outside range")
                                .arg(def.id, port.port));
            }
        }
        return true;
    };

    if (!validatePorts(def.ui.inputs, true) || !validatePorts(def.ui.outputs, false))
        return false;

    // Instantiate DSP and verify the port/parameter/buffer contract at registration time.
    std::unique_ptr<DspModule> dsp = def.createDsp(m_sampleRate, m_blockSize);
    if (!dsp)
        return fail(QStringLiteral("Module \"%1\" createDsp returned null").arg(def.id));

    for (const ControlDef &ctrl : allControls(def.ui)) {
        if (!dsp->hasParam(ctrl.param))
            return fail(QStringLiteral("Module \"%1\" DSP is missing parameter \"%2\"").arg(def.id, ctrl.param));
    }
    for (const PortDef &raw : def.ui.inputs) {
        const PortDef port = normalizePort(raw, true);
        if (!dsp->inputBuffer(port.port) || dsp->inputBufferLength(port.port) != m_blockSize) {
            return fail(QStringLiteral("Module \"%1\" DSP input \"%2\" missing or wrong block size")
                            .arg(def.id, port.port));
        }
    }
    for (const PortDef &raw : def.ui.outputs) {
        const PortDef port = normalizePort(raw, false);
        if (!dsp->outputBuffer(port.port) || dsp->outputBufferLength(port.port) != m_blockSize) {
            return fail(QStringLiteral("Module \"%1\" DSP output \"%2\" missing or wrong block size")
                            .arg(def.id, port.port));
        }
    }

    return true;
}

bool PluginRegistry::registerPlugin(const PluginManifest &manifest, QString *error) {
    if (!validateManifest(manifest, error))
        return false;

    if (m_plugins.contains(manifest.id)) {
        const PluginManifest &existing = m_plugins[manifest.id];
        if (existing.version == manifest.version && existing.apiVersion == manifest.apiVersion
            && existing.patchVersion == manifest.patchVersion) {
            return true;
        }
        if (error)
            *error = QStringLiteral("Plugin \"%1\" is already registered").arg(manifest.id);
        return false;
    }

    // Atomic validation across every module before mutating registry state.
    QSet<QString> seenInManifest;
    for (const ModuleDefinition &def : manifest.modules) {
        if (seenInManifest.contains(def.id)) {
            if (error)
                *error = QStringLiteral("Plugin \"%1\" declares duplicate module \"%2\"").arg(manifest.id, def.id);
            return false;
        }
        seenInManifest.insert(def.id);
        if (m_modules.contains(def.id)) {
            if (error) {
                *error = QStringLiteral("Module \"%1\" is already registered by plugin \"%2\"")
                             .arg(def.id, m_moduleOwners.value(def.id));
            }
            return false;
        }
        if (!validateModule(def, error))
            return false;
    }

    m_plugins.insert(manifest.id, manifest);
    QStringList registeredModules;
    for (const ModuleDefinition &def : manifest.modules) {
        m_modules.insert(def.id, def);
        m_moduleOwners.insert(def.id, manifest.id);
        m_moduleOrder.insert(def.id, m_nextOrder++);
        registeredModules.append(def.id);
    }

    emit pluginRegistered(manifest.id, registeredModules);
    return true;
}

bool PluginRegistry::unregisterPlugin(const QString &pluginId, const QStringList &activeModuleTypes,
                                      QString *error) {
    auto it = m_plugins.find(pluginId);
    if (it == m_plugins.end())
        return false;

    QSet<QString> ownedTypes;
    for (const ModuleDefinition &def : it.value().modules)
        ownedTypes.insert(def.id);

    for (const QString &active : activeModuleTypes) {
        if (ownedTypes.contains(active)) {
            if (error) {
                *error = QStringLiteral("Cannot unregister plugin \"%1\" while module \"%2\" is in use")
                             .arg(pluginId, active);
            }
            return false;
        }
    }

    QStringList removed;
    for (const ModuleDefinition &def : it.value().modules) {
        m_modules.remove(def.id);
        m_moduleOwners.remove(def.id);
        m_moduleOrder.remove(def.id);
        removed.append(def.id);
    }
    m_plugins.erase(it);
    emit pluginUnregistered(pluginId, removed);
    return true;
}

int PluginRegistry::loadPluginsFromDirectory(const QString &directoryPath, QStringList *errors) {
    QDir dir(directoryPath);
    if (!dir.exists())
        return 0;

    int loaded = 0;
    const QStringList entries = dir.entryList({QStringLiteral("*.so")}, QDir::Files | QDir::Readable, QDir::Name);
    for (const QString &fileName : entries) {
        const QString filePath = dir.absoluteFilePath(fileName);
        auto *lib = new QLibrary(filePath, this);
        if (!lib->load()) {
            if (errors)
                errors->append(QStringLiteral("%1: %2").arg(fileName, lib->errorString()));
            lib->deleteLater();
            continue;
        }
        auto entry = reinterpret_cast<PluginEntryFn>(lib->resolve(kPluginEntrySymbol));
        if (!entry) {
            if (errors)
                errors->append(QStringLiteral("%1: missing symbol %2").arg(fileName, QString::fromLatin1(kPluginEntrySymbol)));
            lib->unload();
            lib->deleteLater();
            continue;
        }
        const PluginManifest *manifest = entry();
        if (!manifest) {
            if (errors)
                errors->append(QStringLiteral("%1: plugin entry returned null").arg(fileName));
            lib->unload();
            lib->deleteLater();
            continue;
        }
        PluginManifest resolved = *manifest;
        if (resolved.translationDirectory.isEmpty() && !resolved.id.isEmpty()) {
            const QString siblingI18n = dir.absoluteFilePath(resolved.id + QStringLiteral(".i18n"));
            if (QDir(siblingI18n).exists())
                resolved.translationDirectory = siblingI18n;
        }
        QString regError;
        if (!registerPlugin(resolved, &regError)) {
            if (errors)
                errors->append(QStringLiteral("%1: %2").arg(fileName, regError));
            lib->unload();
            lib->deleteLater();
            continue;
        }
        ++loaded;
    }
    return loaded;
}

bool PluginRegistry::hasModule(const QString &moduleId) const {
    return m_modules.contains(moduleId);
}

const ModuleDefinition *PluginRegistry::moduleDefinition(const QString &moduleId) const {
    auto it = m_modules.constFind(moduleId);
    return it == m_modules.constEnd() ? nullptr : &it.value();
}

QList<const ModuleDefinition *> PluginRegistry::allModuleDefinitions() const {
    QList<const ModuleDefinition *> list;
    list.reserve(m_modules.size());
    for (auto it = m_modules.constBegin(); it != m_modules.constEnd(); ++it)
        list.append(&it.value());
    std::sort(list.begin(), list.end(), [this](const ModuleDefinition *a, const ModuleDefinition *b) {
        return moduleOrder(a->id) < moduleOrder(b->id);
    });
    return list;
}

QStringList PluginRegistry::allModuleIds() const {
    QStringList ids;
    for (const ModuleDefinition *def : allModuleDefinitions())
        ids.append(def->id);
    return ids;
}

QString PluginRegistry::pluginForModule(const QString &moduleId) const {
    return m_moduleOwners.value(moduleId);
}

const PluginManifest *PluginRegistry::plugin(const QString &pluginId) const {
    auto it = m_plugins.constFind(pluginId);
    return it == m_plugins.constEnd() ? nullptr : &it.value();
}

QStringList PluginRegistry::pluginIds() const {
    QStringList ids = m_plugins.keys();
    ids.sort();
    return ids;
}

int PluginRegistry::moduleOrder(const QString &moduleId) const {
    return m_moduleOrder.value(moduleId, std::numeric_limits<int>::max());
}

QHash<QString, int> PluginRegistry::patchDependencies(const QStringList &moduleTypes) const {
    QHash<QString, int> deps;
    for (const QString &type : moduleTypes) {
        const QString pluginId = m_moduleOwners.value(type);
        if (pluginId.isEmpty())
            continue;
        if (const PluginManifest *p = plugin(pluginId))
            deps.insert(pluginId, p->patchVersion);
    }
    return deps;
}

bool PluginRegistry::validatePatchDependencies(const QHash<QString, int> &requiredPlugins,
                                               QString *error) const {
    for (auto it = requiredPlugins.constBegin(); it != requiredPlugins.constEnd(); ++it) {
        const PluginManifest *p = plugin(it.key());
        if (!p) {
            if (error)
                *error = QStringLiteral("Missing required plugin \"%1\"").arg(it.key());
            return false;
        }
        if (p->patchVersion != it.value()) {
            if (error) {
                *error = QStringLiteral("Plugin \"%1\" patch contract v%2 does not match patch v%3")
                             .arg(it.key())
                             .arg(p->patchVersion)
                             .arg(it.value());
            }
            return false;
        }
    }
    return true;
}

bool PluginRegistry::validateModuleParam(const QString &moduleId, const QString &param, double value,
                                         QString *error) const {
    const ModuleDefinition *def = moduleDefinition(moduleId);
    if (!def) {
        if (error)
            *error = QStringLiteral("Unknown module type \"%1\"").arg(moduleId);
        return false;
    }
    for (const ControlDef &ctrl : allControls(def->ui)) {
        if (ctrl.param == param) {
            if (!isValueLegalForControl(ctrl, value)) {
                if (error) {
                    *error = QStringLiteral("Module \"%1\" parameter \"%2\" value %3 is out of range")
                                 .arg(moduleId, param)
                                 .arg(value);
                }
                return false;
            }
            return true;
        }
    }
    if (error)
        *error = QStringLiteral("Module \"%1\" has no parameter \"%2\"").arg(moduleId, param);
    return false;
}

namespace {

bool hasOnlyFiniteJsonLeaves(const QJsonValue &value, int depth = 0) {
    if (depth > 32)
        return false;
    if (value.isDouble())
        return std::isfinite(value.toDouble());
    if (value.isArray()) {
        const QJsonArray arr = value.toArray();
        for (const QJsonValue &item : arr) {
            if (!hasOnlyFiniteJsonLeaves(item, depth + 1))
                return false;
        }
        return true;
    }
    if (value.isObject()) {
        const QJsonObject obj = value.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!hasOnlyFiniteJsonLeaves(it.value(), depth + 1))
                return false;
        }
        return true;
    }
    return true;
}

} // namespace

bool PluginRegistry::isStateParam(const QString &moduleId, const QString &param) const {
    const ModuleDefinition *def = moduleDefinition(moduleId);
    if (!def)
        return false;
    for (const StateDef &st : def->ui.state) {
        if (st.param == param)
            return true;
    }
    return false;
}

bool PluginRegistry::validateModuleStateParam(const QString &moduleId, const QString &param,
                                              const QJsonValue &value, QString *error) const {
    const ModuleDefinition *def = moduleDefinition(moduleId);
    if (!def) {
        if (error)
            *error = QStringLiteral("Unknown module type \"%1\"").arg(moduleId);
        return false;
    }
    for (const StateDef &st : def->ui.state) {
        if (st.param == param) {
            if (!hasOnlyFiniteJsonLeaves(value)) {
                if (error)
                    *error = QStringLiteral("Module \"%1\" state parameter \"%2\" contains non-finite numbers.")
                                 .arg(moduleId, param);
                return false;
            }
            if (!st.allowedValues.isEmpty()) {
                if (!value.isString() || !st.allowedValues.contains(value.toString())) {
                    if (error)
                        *error = QStringLiteral("Module \"%1\" state parameter \"%2\" has invalid value.")
                                     .arg(moduleId, param);
                    return false;
                }
            }
            return true;
        }
    }
    if (error)
        *error = QStringLiteral("Module \"%1\" has no state parameter \"%2\"").arg(moduleId, param);
    return false;
}

bool PluginRegistry::validateCablePorts(const QString &fromType, const QString &fromPort,
                                        const QString &toType, const QString &toPort,
                                        PortDef *outDestinationPort, QString *error) const {
    const ModuleDefinition *srcDef = moduleDefinition(fromType);
    const ModuleDefinition *dstDef = moduleDefinition(toType);
    if (!srcDef || !dstDef) {
        if (error)
            *error = QStringLiteral("Cable references unregistered module type");
        return false;
    }
    bool foundOut = false;
    SignalType srcSig = SignalType::Any;
    for (const PortDef &raw : srcDef->ui.outputs) {
        const PortDef norm = normalizePort(raw, false);
        if (norm.port == fromPort) {
            foundOut = true;
            srcSig = norm.signal;
            break;
        }
    }
    if (!foundOut) {
        if (error)
            *error = QStringLiteral("Module \"%1\" has no output port \"%2\"").arg(fromType, fromPort);
        return false;
    }
    for (const PortDef &raw : dstDef->ui.inputs) {
        PortDef normalized = normalizePort(raw, true);
        if (normalized.port == toPort) {
            if ((srcSig == SignalType::OctoLink) != (normalized.signal == SignalType::OctoLink)) {
                if (error)
                    *error = QStringLiteral("OCTO LINK jacks can only connect to other OCTO LINK jacks.");
                return false;
            }
            if (outDestinationPort)
                *outDestinationPort = normalized;
            return true;
        }
    }
    if (error)
        *error = QStringLiteral("Module \"%1\" has no input port \"%2\"").arg(toType, toPort);
    return false;
}

} // namespace eurorack
