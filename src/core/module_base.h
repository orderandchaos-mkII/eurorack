#pragma once

#include "pluginregistry.h"

#include <map>

namespace eurorack {

// Shared base implementing the DspModule buffer/param/LED contract for built-in and plugin modules.
// Established RT performance pattern:
//   - Params live in a pointer-stable std::vector<double> sized once in the constructor.
//   - LEDs live in a pointer-stable std::map<QString, double> (references never invalidate).
//   - Inputs/outputs are pre-allocated fixed-size std::vector<float> buffers.
//   - Subclasses bind raw pointers once in their constructor via bindParam/bindInput/bindOutput/bindLed
//     so process() executes with ZERO QHash lookups and ZERO heap allocations on the RT audio thread.
class CoreModuleBase : public DspModule {
public:
    CoreModuleBase(const QString &typeId, const UiContract &ui, bool audioOutput, int sampleRate, int blockSize)
        : DspModule(sampleRate, blockSize),
          m_typeId(typeId),
          m_ui(ui),
          m_audioOutput(audioOutput) {
        const qsizetype totalParams = m_ui.knobs.size() + m_ui.switches.size() + m_ui.buttons.size();
        m_paramSlots.reserve(static_cast<size_t>(totalParams));
        m_paramMeta.reserve(static_cast<size_t>(totalParams));
        m_paramNames.reserve(static_cast<size_t>(totalParams));

        auto registerControls = [&](const QList<ControlDef> &list) {
            for (const ControlDef &p : list) {
                const auto existing = m_paramIndex.constFind(p.param);
                if (existing != m_paramIndex.constEnd()) {
                    const size_t idx = static_cast<size_t>(existing.value());
                    m_paramSlots[idx] = p.defaultValue;
                    m_paramMeta[idx] = {p.min, p.max, p.step, p.defaultValue};
                    continue;
                }
                const int idx = static_cast<int>(m_paramSlots.size());
                m_paramIndex.insert(p.param, idx);
                m_paramNames.push_back(p.param);
                m_paramSlots.push_back(p.defaultValue);
                m_paramMeta.push_back({p.min, p.max, p.step, p.defaultValue});
            }
        };
        registerControls(m_ui.knobs);
        registerControls(m_ui.switches);
        registerControls(m_ui.buttons);

        for (const PortDef &raw : m_ui.inputs) {
            PortDef p = PluginRegistry::normalizePort(raw, true);
            m_inputs.insert(p.port, std::vector<float>(static_cast<size_t>(blockSize),
                                                       static_cast<float>(p.normalVoltage)));
        }
        for (const PortDef &raw : m_ui.outputs) {
            PortDef p = PluginRegistry::normalizePort(raw, false);
            m_outputs.insert(p.port, std::vector<float>(static_cast<size_t>(blockSize), 0.0f));
        }
        for (const QString &led : m_ui.leds)
            m_leds.emplace(led, 0.0);
    }

    QString typeId() const override { return m_typeId; }
    bool isAudioOutput() const override { return m_audioOutput; }

    bool hasParam(const QString &id) const override { return m_paramIndex.contains(id); }

    QHash<QString, double> allParams() const override {
        QHash<QString, double> out;
        out.reserve(static_cast<qsizetype>(m_paramSlots.size()));
        for (size_t i = 0; i < m_paramSlots.size(); ++i)
            out.insert(m_paramNames[i], m_paramSlots[i]);
        return out;
    }

    void setParam(const QString &id, double value) override {
        const auto it = m_paramIndex.constFind(id);
        if (it == m_paramIndex.constEnd())
            return;
        const size_t idx = static_cast<size_t>(it.value());
        const ParamMeta &ctrl = m_paramMeta[idx];
        double clamped = clampVal(finiteOr(value, ctrl.defaultValue), ctrl.min, ctrl.max);
        if (ctrl.step > 0.0)
            clamped = std::round((clamped - ctrl.min) / ctrl.step) * ctrl.step + ctrl.min;
        m_paramSlots[idx] = clampVal(clamped, ctrl.min, ctrl.max);
    }

    double param(const QString &id) const override {
        const auto it = m_paramIndex.constFind(id);
        return it != m_paramIndex.constEnd() ? m_paramSlots[static_cast<size_t>(it.value())] : 0.0;
    }

    const double *paramPointer(const QString &id) const override {
        const auto it = m_paramIndex.constFind(id);
        return it != m_paramIndex.constEnd() ? &m_paramSlots[static_cast<size_t>(it.value())] : nullptr;
    }

    float *inputBuffer(const QString &port) override {
        auto it = m_inputs.find(port);
        return it != m_inputs.end() ? it.value().data() : nullptr;
    }

    int inputBufferLength(const QString &port) const override {
        auto it = m_inputs.constFind(port);
        return it != m_inputs.constEnd() ? static_cast<int>(it.value().size()) : 0;
    }

    const float *outputBuffer(const QString &port) const override {
        auto it = m_outputs.constFind(port);
        return it != m_outputs.constEnd() ? it.value().data() : nullptr;
    }

    int outputBufferLength(const QString &port) const override {
        auto it = m_outputs.constFind(port);
        return it != m_outputs.constEnd() ? static_cast<int>(it.value().size()) : 0;
    }

    QHash<QString, double> leds() const override {
        QHash<QString, double> out;
        out.reserve(static_cast<qsizetype>(m_leds.size()));
        for (const auto &kv : m_leds)
            out.insert(kv.first, kv.second);
        return out;
    }

    double ledValue(const QString &ledId) const override {
        const auto it = m_leds.find(ledId);
        return it != m_leds.end() ? it->second : 0.0;
    }

    const double *ledPointer(const QString &ledId) const override {
        const auto it = m_leds.find(ledId);
        return it != m_leds.end() ? &it->second : nullptr;
    }

    void resetBaseBuffers() {
        for (const PortDef &raw : m_ui.inputs) {
            PortDef p = PluginRegistry::normalizePort(raw, true);
            auto &buf = m_inputs[p.port];
            std::fill(buf.begin(), buf.end(), static_cast<float>(p.normalVoltage));
        }
        for (auto it = m_outputs.begin(); it != m_outputs.end(); ++it)
            std::fill(it.value().begin(), it.value().end(), 0.0f);
        for (auto &kv : m_leds)
            kv.second = 0.0;
    }

protected:
    // Zero-lookup constructor binding helpers for hot RT process() loops.
    const double *bindParam(const QString &id) const {
        const double *ptr = paramPointer(id);
        return ptr ? ptr : &kZeroParam;
    }

    const float *bindInput(const QString &port) const {
        const auto it = m_inputs.constFind(port);
        return it != m_inputs.constEnd() ? it.value().data() : nullptr;
    }

    float *bindOutput(const QString &port) {
        auto it = m_outputs.find(port);
        return it != m_outputs.end() ? it.value().data() : nullptr;
    }

    double *bindLed(const QString &ledId) {
        return &m_leds[ledId];
    }

    struct ParamMeta {
        double min = 0.0;
        double max = 1.0;
        double step = 0.0;
        double defaultValue = 0.0;
    };

    static constexpr double kZeroParam = 0.0;

    QString m_typeId;
    UiContract m_ui;
    bool m_audioOutput = false;
    QHash<QString, int> m_paramIndex;
    std::vector<QString> m_paramNames;
    std::vector<double> m_paramSlots;
    std::vector<ParamMeta> m_paramMeta;
    QHash<QString, std::vector<float>> m_inputs;
    QHash<QString, std::vector<float>> m_outputs;
    std::map<QString, double> m_leds;
};

// Concise declarative UI contract builders used across all module category packs.
inline PortDef makePort(const QString &id, const QString &label, SignalType signal, bool isInput,
                        double minV, double maxV, double normalV = 0.0) {
    PortDef p;
    p.id = id;
    p.label = label;
    p.port = id;
    p.signal = signal;
    p.hasExplicitVoltage = true;
    p.minVoltage = minV;
    p.maxVoltage = maxV;
    p.normalVoltage = isInput ? normalV : 0.0;
    return p;
}

inline ControlDef makeKnob(const QString &param, const QString &label, double minV, double maxV,
                           double defaultV, double stepV = 0.0, bool small = false,
                           const QStringList &positions = {}) {
    return {param, label, param, ControlKind::Knob, minV, maxV, defaultV, stepV, {}, positions, small, false};
}

inline ControlDef makeSwitch(const QString &param, const QString &label, double defaultV,
                             const QList<double> &values, const QStringList &positions = {}) {
    const double lo = values.isEmpty() ? 0.0 : *std::min_element(values.begin(), values.end());
    const double hi = values.isEmpty() ? 1.0 : *std::max_element(values.begin(), values.end());
    return {param, label, param, ControlKind::Switch, lo, hi, defaultV, 1.0, values, positions, false, false};
}

inline ControlDef makeButton(const QString &param, const QString &label, double defaultV = 0.0,
                             bool small = false, bool momentary = false) {
    return {param, label, param, ControlKind::Button, 0.0, 1.0, defaultV, 1.0, {0.0, 1.0}, {}, small, momentary};
}

inline ControlDef makeModeButton(const QString &param, const QString &label, double defaultV,
                                 const QList<double> &values, const QStringList &positions = {},
                                 bool small = true) {
    const double lo = values.isEmpty() ? 0.0 : *std::min_element(values.begin(), values.end());
    const double hi = values.isEmpty() ? 1.0 : *std::max_element(values.begin(), values.end());
    return {param, label, param, ControlKind::Button, lo, hi, defaultV, 1.0, values, positions, small, false};
}

} // namespace eurorack
