#include "patchscript.h"

#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace eurorack {

namespace {

QString quoteJson(const QString &value) {
    return QString::fromUtf8(
        QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact).mid(1).chopped(1));
}

QString formatNumber(double value) {
    if (!std::isfinite(value))
        return QStringLiteral("0");
    double rounded = std::round(value * 100000.0) / 100000.0;
    if (std::abs(rounded) < 1e-12)
        rounded = 0.0;
    QString s = QString::number(rounded, 'f', 5);
    while (s.contains(QLatin1Char('.')) && (s.endsWith(QLatin1Char('0')) || s.endsWith(QLatin1Char('.'))))
        s.chop(1);
    if (s == QStringLiteral("-0"))
        s = QStringLiteral("0");
    return s;
}

QString formatJsonInline(const QJsonValue &val) {
    if (val.isDouble())
        return formatNumber(val.toDouble());
    if (val.isBool())
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (val.isNull() || val.isUndefined())
        return QStringLiteral("null");
    if (val.isString())
        return quoteJson(val.toString());
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        QStringList items;
        items.reserve(arr.size());
        for (const QJsonValue &item : arr)
            items.append(formatJsonInline(item));
        return QStringLiteral("[%1]").arg(items.join(QStringLiteral(", ")));
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QStringList keys = obj.keys();
        std::sort(keys.begin(), keys.end());
        QStringList pairs;
        pairs.reserve(keys.size());
        for (const QString &k : keys)
            pairs.append(QStringLiteral("%1: %2").arg(quoteJson(k), formatJsonInline(obj.value(k))));
        return pairs.isEmpty()
                   ? QStringLiteral("{}")
                   : QStringLiteral("{ %1 }").arg(pairs.join(QStringLiteral(", ")));
    }
    return QStringLiteral("null");
}

QHash<QString, double> defaultParamsFor(const ModuleDefinition *def) {
    QHash<QString, double> defaults;
    if (!def)
        return defaults;
    for (const ControlDef &k : def->ui.knobs)
        defaults.insert(k.param, k.defaultValue);
    for (const ControlDef &s : def->ui.switches)
        defaults.insert(s.param, s.defaultValue);
    for (const ControlDef &b : def->ui.buttons)
        defaults.insert(b.param, b.defaultValue);
    return defaults;
}

QHash<QString, QJsonValue> defaultStateParamsFor(const ModuleDefinition *def) {
    QHash<QString, QJsonValue> defaults;
    if (!def)
        return defaults;
    for (const StateDef &st : def->ui.state)
        defaults.insert(st.param, st.defaultValue);
    return defaults;
}

bool mapSpacerStyleString(const QString &styleStr, double *outVal) {
    const QString s = styleStr.trimmed().toLower();
    if (s == QStringLiteral("contour") || s == QStringLiteral("topo") || s == QStringLiteral("waves")) {
        *outVal = 0.0;
        return true;
    }
    if (s == QStringLiteral("orbit")) {
        *outVal = 1.0;
        return true;
    }
    if (s == QStringLiteral("weave") || s == QStringLiteral("grid") || s == QStringLiteral("blueprint")
        || s == QStringLiteral("dots")) {
        *outVal = 2.0;
        return true;
    }
    if (s == QStringLiteral("dunes") || s == QStringLiteral("flat") || s == QStringLiteral("plain")
        || s == QStringLiteral("solid")) {
        *outVal = 3.0;
        return true;
    }
    if (s == QStringLiteral("prism")) {
        *outVal = 4.0;
        return true;
    }
    if (s == QStringLiteral("pulse")) {
        *outVal = 5.0;
        return true;
    }
    if (!s.isEmpty()) {
        *outVal = 0.0;
        return true;
    }
    return false;
}

QString formatEndpoint(const QString &moduleId, const QString &port) {
    if (!moduleId.contains(QLatin1Char('.')) && !port.contains(QLatin1Char('.')))
        return quoteJson(moduleId + QLatin1Char('.') + port);
    return QStringLiteral("{ module: %1, port: %2 }").arg(quoteJson(moduleId), quoteJson(port));
}

// Isolated eurorack-js PatchScriptBuilder runtime evaluated inside QJSEngine.
// Mirrors src/js/patch-script/builder.js from OrderAndCh4oS/eurorack-js.
const char *kBuilderBootstrapJs = R"JS(
(function () {
    "use strict";

    function isPlainObject(value) {
        return !!value && typeof value === "object" && !Array.isArray(value);
    }

    function cloneValue(value) {
        return JSON.parse(JSON.stringify(value));
    }

    function assertText(value, label) {
        if (typeof value !== "string" || !value.trim()) {
            throw new Error(label + " must be a non-empty string");
        }
        return value;
    }

    function PatchScriptBuilder() {
        this.modules = [];
        this.moduleById = Object.create(null);
        this.connections = [];
        this.midiMappings = {};
        this.typeCounters = Object.create(null);
    }

    PatchScriptBuilder.prototype.reserveId = function (type, id) {
        var prefix = type + "_";
        if (id.indexOf(prefix) === 0) {
            var tail = id.slice(prefix.length);
            if (/^\d+$/.test(tail)) {
                var num = Number(tail);
                this.typeCounters[type] = Math.max(this.typeCounters[type] || 0, num);
            }
        }
    };

    PatchScriptBuilder.prototype.nextId = function (type) {
        var id;
        do {
            this.typeCounters[type] = (this.typeCounters[type] || 0) + 1;
            id = type + "_" + this.typeCounters[type];
        } while (Object.prototype.hasOwnProperty.call(this.moduleById, id));
        return id;
    };

    PatchScriptBuilder.prototype.declareModule = function (id, type, params, placement) {
        assertText(id, "Module instance ID");
        assertText(type, "Module type");
        params = params === undefined ? {} : params;
        placement = placement === undefined ? {} : placement;
        if (!isPlainObject(params)) throw new Error("Module \"" + id + "\" params must be an object");
        if (!isPlainObject(placement)) throw new Error("Module \"" + id + "\" placement must be an object");
        if (Object.prototype.hasOwnProperty.call(this.moduleById, id)) {
            throw new Error("Module instance \"" + id + "\" is declared more than once");
        }
        var mod = {
            id: id,
            type: type,
            params: cloneValue(params),
            placement: cloneValue(placement)
        };
        this.modules.push(mod);
        this.moduleById[id] = mod;
        this.reserveId(type, id);
        return id;
    };

    PatchScriptBuilder.prototype.resolveModuleName = function (type, options) {
        var name = options.name !== undefined ? options.name : null;
        var id = options.id !== undefined ? options.id : null;
        if (name !== null && id !== null && name !== id) {
            throw new Error("Module \"" + type + "\" options cannot declare different name and id values");
        }
        var explicitName = name !== null ? name : id;
        return explicitName === null ? this.nextId(type) : assertText(explicitName, "Module instance name");
    };

    PatchScriptBuilder.prototype.module = function (type, nameOrParams, paramsOrOptions, namedPlacement) {
        assertText(type, "Module type");
        var named = typeof nameOrParams === "string";
        var params = named ? (paramsOrOptions === undefined ? {} : paramsOrOptions)
                           : (nameOrParams === undefined ? {} : nameOrParams);
        var options;
        if (named) {
            var basePlacement = namedPlacement === undefined ? {} : namedPlacement;
            if (!isPlainObject(basePlacement)) throw new Error("Module \"" + type + "\" placement must be an object");
            options = cloneValue(basePlacement);
            options.name = nameOrParams;
        } else {
            options = paramsOrOptions === undefined ? {} : paramsOrOptions;
        }
        if (!isPlainObject(params)) throw new Error("Module \"" + type + "\" params must be an object");
        if (!isPlainObject(options)) throw new Error("Module \"" + type + "\" options must be an object");
        var placement = {};
        if (options.row !== undefined) placement.row = options.row;
        if (options.index !== undefined) placement.index = options.index;
        this.declareModule(this.resolveModuleName(type, options), type, params, placement);
        return this;
    };

    PatchScriptBuilder.prototype.add = function (type, params, options) {
        assertText(type, "Module type");
        params = params === undefined ? {} : params;
        options = options === undefined ? {} : options;
        if (!isPlainObject(options)) throw new Error("Module \"" + type + "\" options must be an object");
        var placement = {};
        if (options.row !== undefined) placement.row = options.row;
        if (options.index !== undefined) placement.index = options.index;
        return this.declareModule(this.resolveModuleName(type, options), type, params, placement);
    };

    PatchScriptBuilder.prototype.port = function (moduleId, portId) {
        return {
            module: assertText(moduleId, "Module instance ID"),
            port: assertText(portId, "Port ID")
        };
    };

    PatchScriptBuilder.prototype.set = function (id, paramOrValues, value) {
        assertText(id, "Module instance ID");
        if (!Object.prototype.hasOwnProperty.call(this.moduleById, id)) {
            throw new Error("Module instance \"" + id + "\" must be declared before set()");
        }
        var mod = this.moduleById[id];
        if (isPlainObject(paramOrValues) && arguments.length === 2) {
            var copy = cloneValue(paramOrValues);
            var keys = Object.keys(copy);
            for (var i = 0; i < keys.length; ++i) {
                mod.params[keys[i]] = copy[keys[i]];
            }
            return this;
        }
        assertText(paramOrValues, "Parameter ID");
        mod.params[paramOrValues] = cloneValue(value);
        return this;
    };

    PatchScriptBuilder.prototype.connect = function (from, to) {
        this.connections.push({ from: cloneValue(from), to: cloneValue(to) });
        return this;
    };

    PatchScriptBuilder.prototype.midi = function (key, mapping) {
        assertText(key, "MIDI mapping key");
        if (!isPlainObject(mapping)) throw new Error("MIDI mapping \"" + key + "\" must be an object");
        this.midiMappings[key] = cloneValue(mapping);
        return this;
    };

    PatchScriptBuilder.prototype.describe = function () {
        return {
            modules: cloneValue(this.modules),
            connections: cloneValue(this.connections),
            midiMappings: cloneValue(this.midiMappings)
        };
    };

    return function runPatchSource(source) {
        var builders = [];
        function patch() {
            var b = new PatchScriptBuilder();
            builders.push(b);
            if (builders.length > 1) {
                throw new Error("A patch script must create exactly one patch() builder");
            }
            return b;
        }
        var fn = new Function("patch", "\"use strict\";\n" + source);
        fn(patch);
        if (builders.length === 0) {
            throw new Error("A patch script must call patch() exactly once");
        }
        return JSON.stringify(builders[0].describe());
    };
})()
)JS";

bool parseEndpoint(const QJsonValue &val, const QString &label, QString *outMod, QString *outPort,
                   QString *error) {
    if (val.isString()) {
        const QString text = val.toString();
        const qsizetype sep = text.lastIndexOf(QLatin1Char('.'));
        if (sep <= 0 || sep == text.size() - 1) {
            if (error)
                *error = QStringLiteral("%1 endpoint \"%2\" must use \"module.port\"").arg(label, text);
            return false;
        }
        *outMod = text.left(sep);
        *outPort = text.mid(sep + 1);
        return true;
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        const QString mod = obj.value(QStringLiteral("module")).toString();
        const QString port = obj.value(QStringLiteral("port")).toString();
        if (!mod.isEmpty() && !port.isEmpty()) {
            *outMod = mod;
            *outPort = port;
            return true;
        }
    }
    if (error)
        *error = QStringLiteral("%1 endpoint must be a \"module.port\" string or { module, port } object").arg(label);
    return false;
}

} // namespace

QString formatPatchScript(const RackTopology &topology, const PluginRegistry &registry) {
    QList<ModulePlacement> sortedMods = topology.modules;
    std::sort(sortedMods.begin(), sortedMods.end(),
              [](const ModulePlacement &a, const ModulePlacement &b) {
                  if (a.row != b.row)
                      return a.row < b.row;
                  if (a.index != b.index)
                      return a.index < b.index;
                  return a.id < b.id;
              });

    const bool chained = (sortedMods.size() + topology.cables.size()) <= 256;
    QStringList lines;
    lines.append(chained ? QStringLiteral("patch()") : QStringLiteral("const rack = patch()"));
    const QString receiver = chained ? QStringLiteral("  ") : QStringLiteral("rack");

    for (const ModulePlacement &mod : sortedMods) {
        const ModuleDefinition *def = registry.moduleDefinition(mod.type);
        const QHash<QString, double> defaults = defaultParamsFor(def);
        const QHash<QString, QJsonValue> stateDefaults = defaultStateParamsFor(def);

        QStringList paramKeys = mod.params.keys();
        std::sort(paramKeys.begin(), paramKeys.end());
        QStringList paramPairs;
        for (const QString &key : paramKeys) {
            const double val = mod.params.value(key);
            const double defVal = defaults.value(key, std::numeric_limits<double>::quiet_NaN());
            if (std::isfinite(defVal) && std::abs(val - defVal) < 1e-6)
                continue;
            paramPairs.append(QStringLiteral("%1: %2").arg(quoteJson(key), formatNumber(val)));
        }
        QStringList stateKeys = mod.stateParams.keys();
        std::sort(stateKeys.begin(), stateKeys.end());
        for (const QString &key : stateKeys) {
            const QJsonValue val = mod.stateParams.value(key);
            if (stateDefaults.contains(key) && formatJsonInline(val) == formatJsonInline(stateDefaults.value(key)))
                continue;
            paramPairs.append(QStringLiteral("%1: %2").arg(quoteJson(key), formatJsonInline(val)));
        }

        const QString paramsStr = paramPairs.isEmpty()
                                      ? QStringLiteral("{}")
                                      : QStringLiteral("{ %1 }").arg(paramPairs.join(QStringLiteral(", ")));
        const QString placementStr = QStringLiteral("{ row: %1, index: %2 }").arg(mod.row).arg(mod.index);

        lines.append(QStringLiteral("%1.module(%2, %3, %4, %5)")
                         .arg(receiver, quoteJson(mod.type), quoteJson(mod.id), paramsStr, placementStr));
    }

    for (const CableConnection &cable : topology.cables) {
        lines.append(QStringLiteral("%1.connect(%2, %3)")
                         .arg(receiver, formatEndpoint(cable.fromModule, cable.fromPort),
                              formatEndpoint(cable.toModule, cable.toPort)));
    }

    QStringList midiKeys = topology.midiMappings.keys();
    std::sort(midiKeys.begin(), midiKeys.end());
    for (const QString &key : midiKeys) {
        const MidiMapping &m = topology.midiMappings.value(key);
        lines.append(QStringLiteral("%1.midi(%2, { \"moduleId\": %3, \"paramId\": %4 })")
                         .arg(receiver, quoteJson(key), quoteJson(m.moduleId), quoteJson(m.paramId)));
    }

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

PatchScriptResult evaluatePatchScript(const QString &source, const PluginRegistry &registry) {
    PatchScriptResult result;
    if (source.trimmed().isEmpty()) {
        result.error = QStringLiteral("Patch script is empty.");
        return result;
    }

    QJSEngine js;
    QJSValue runner = js.evaluate(QString::fromUtf8(kBuilderBootstrapJs));
    if (runner.isError() || !runner.isCallable()) {
        result.error = QStringLiteral("Failed to initialize patch script runtime.");
        return result;
    }

    QJSValue callResult = runner.call(QJSValueList{source});
    if (callResult.isError()) {
        const int line = callResult.property(QStringLiteral("lineNumber")).toInt();
        const QString msg = callResult.property(QStringLiteral("message")).toString();
        result.error = line > 0
                           ? QStringLiteral("Line %1: %2").arg(line).arg(msg)
                           : (msg.isEmpty() ? callResult.toString() : msg);
        return result;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(callResult.toString().toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        result.error = QStringLiteral("Patch script did not return a valid patch description.");
        return result;
    }

    const QJsonObject desc = doc.object();
    const QJsonArray modArr = desc.value(QStringLiteral("modules")).toArray();
    const QJsonArray connArr = desc.value(QStringLiteral("connections")).toArray();

    // Track per-row HP usage so omitted placements pack left-to-right up to 84 HP like eurorack-js.
    QHash<int, int> rowHp;
    QHash<int, int> rowCount;
    QHash<QString, QString> modTypes;

    for (const QJsonValue &mv : modArr) {
        const QJsonObject mObj = mv.toObject();
        const QString id = mObj.value(QStringLiteral("id")).toString();
        const QString type = mObj.value(QStringLiteral("type")).toString();
        const ModuleDefinition *def = registry.moduleDefinition(type);
        if (!def) {
            result.error = QStringLiteral("Module type \"%1\" is not registered by any loaded plugin.").arg(type);
            return result;
        }

        const QJsonObject placementObj = mObj.value(QStringLiteral("placement")).toObject();
        int row = 0;
        if (placementObj.contains(QStringLiteral("row"))) {
            const double rawRow = placementObj.value(QStringLiteral("row")).toDouble(-1);
            if (rawRow < 1 || rawRow > kMaxRackRows || std::floor(rawRow) != rawRow) {
                result.error = QStringLiteral("Module \"%1\" row must be an integer between 1 and %2.")
                                   .arg(id)
                                   .arg(kMaxRackRows);
                return result;
            }
            row = static_cast<int>(rawRow);
        } else {
            // Find first row with room within 84 HP.
            row = 1;
            while (row <= kMaxRackRows && rowHp.value(row, 0) + def->hp > kMaxHpPerRow)
                ++row;
            if (row > kMaxRackRows) {
                result.error = QStringLiteral("Patch exceeds %1 rack rows.").arg(kMaxRackRows);
                return result;
            }
        }

        int index = rowCount.value(row, 0);
        if (placementObj.contains(QStringLiteral("index"))) {
            const double rawIdx = placementObj.value(QStringLiteral("index")).toDouble(-1);
            if (rawIdx < 0 || std::floor(rawIdx) != rawIdx) {
                result.error = QStringLiteral("Module \"%1\" index must be a non-negative integer.").arg(id);
                return result;
            }
            index = static_cast<int>(rawIdx);
        }

        rowHp[row] = rowHp.value(row, 0) + def->hp;
        rowCount[row] = rowCount.value(row, 0) + 1;

        ModulePlacement placement;
        placement.id = id;
        placement.type = type;
        placement.row = row;
        placement.index = index;
        placement.params = defaultParamsFor(def);
        placement.stateParams = defaultStateParamsFor(def);

        const QJsonObject pObj = mObj.value(QStringLiteral("params")).toObject();
        for (auto it = pObj.begin(); it != pObj.end(); ++it) {
            if (registry.isStateParam(type, it.key())) {
                QString stateErr;
                if (!registry.validateModuleStateParam(type, it.key(), it.value(), &stateErr)) {
                    result.error = stateErr;
                    return result;
                }
                placement.stateParams.insert(it.key(), it.value());
                continue;
            }
            if (type == QStringLiteral("spacer") && it.key() == QStringLiteral("style") && it.value().isString()) {
                double mapped = 0.0;
                if (mapSpacerStyleString(it.value().toString(), &mapped)) {
                    placement.params.insert(it.key(), mapped);
                    continue;
                }
            }
            if (!it.value().isDouble()) {
                result.error = QStringLiteral("Module \"%1\" parameter \"%2\" must be a finite number.")
                                   .arg(id, it.key());
                return result;
            }
            const double val = it.value().toDouble();
            QString paramErr;
            if (!registry.validateModuleParam(type, it.key(), val, &paramErr)) {
                result.error = paramErr;
                return result;
            }
            placement.params.insert(it.key(), val);
        }

        modTypes.insert(id, type);
        result.topology.modules.append(placement);
    }

    QSet<QString> usedDestinations;
    for (int i = 0; i < connArr.size(); ++i) {
        const QJsonObject cObj = connArr.at(i).toObject();
        QString fromMod, fromPort, toMod, toPort;
        QString epErr;
        if (!parseEndpoint(cObj.value(QStringLiteral("from")),
                           QStringLiteral("Connection %1 source").arg(i + 1),
                           &fromMod, &fromPort, &epErr)) {
            result.error = epErr;
            return result;
        }
        if (!parseEndpoint(cObj.value(QStringLiteral("to")),
                           QStringLiteral("Connection %1 destination").arg(i + 1),
                           &toMod, &toPort, &epErr)) {
            result.error = epErr;
            return result;
        }
        if (!modTypes.contains(fromMod)) {
            result.error = QStringLiteral("Connection %1 references missing module \"%2\".").arg(i + 1).arg(fromMod);
            return result;
        }
        if (!modTypes.contains(toMod)) {
            result.error = QStringLiteral("Connection %1 references missing module \"%2\".").arg(i + 1).arg(toMod);
            return result;
        }
        QString portErr;
        if (!registry.validateCablePorts(modTypes.value(fromMod), fromPort,
                                         modTypes.value(toMod), toPort, nullptr, &portErr)) {
            result.error = portErr;
            return result;
        }
        const QString destKey = toMod + QChar('\0') + toPort;
        if (usedDestinations.contains(destKey)) {
            result.error = QStringLiteral("Input \"%1.%2\" has more than one source.").arg(toMod, toPort);
            return result;
        }
        usedDestinations.insert(destKey);
        result.topology.cables.append({fromMod, fromPort, toMod, toPort});
    }

    // Parse optional MIDI CC mappings declared via .midi("ch:cc", { moduleId, paramId }).
    const QJsonObject midiObj = desc.value(QStringLiteral("midiMappings")).toObject();
    for (auto it = midiObj.begin(); it != midiObj.end(); ++it) {
        if (!it.value().isObject()) {
            result.error = QStringLiteral("MIDI mapping \"%1\" must be an object.").arg(it.key());
            return result;
        }
        const QJsonObject mObj = it.value().toObject();
        const QString modId = mObj.value(QStringLiteral("moduleId")).toString();
        const QString paramId = mObj.value(QStringLiteral("paramId")).toString();
        if (modId.isEmpty() && paramId.isEmpty())
            continue;
        if (!modTypes.contains(modId)) {
            result.error = QStringLiteral("MIDI mapping \"%1\" references missing module \"%2\".").arg(it.key(), modId);
            return result;
        }
        const ModuleDefinition *def = registry.moduleDefinition(modTypes.value(modId));
        bool foundParam = false;
        if (def) {
            for (const ControlDef &c : def->ui.knobs)
                if (c.param == paramId) foundParam = true;
            for (const ControlDef &c : def->ui.switches)
                if (c.param == paramId) foundParam = true;
            for (const ControlDef &c : def->ui.buttons)
                if (c.param == paramId) foundParam = true;
        }
        if (!foundParam) {
            result.error = QStringLiteral("MIDI mapping \"%1\" references unknown parameter \"%2.%3\".").arg(it.key(), modId, paramId);
            return result;
        }
        result.topology.midiMappings.insert(it.key(), {modId, paramId});
    }

    // Dry-run compile the signal graph to verify topology & collect process order.
    RackEngine dryEngine(const_cast<PluginRegistry *>(&registry), nullptr, registry.sampleRate(), registry.blockSize());
    QString graphErr;
    if (!dryEngine.applyTopology(result.topology, &graphErr)) {
        result.error = graphErr;
        return result;
    }

    result.processOrder = dryEngine.processOrder();
    result.ok = true;
    return result;
}

} // namespace eurorack
