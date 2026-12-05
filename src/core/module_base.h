#pragma once

#include "pluginregistry.h"

namespace eurorack {

// Shared base implementing the DspModule buffer/param/LED contract for built-in and plugin modules.
class CoreModuleBase : public DspModule {
public:
    CoreModuleBase(const QString &typeId, const UiContract &ui, bool audioOutput, int sampleRate, int blockSize)
        : DspModule(sampleRate, blockSize),
          m_typeId(typeId),
          m_ui(ui),
          m_audioOutput(audioOutput) {
        for (const ControlDef &p : m_ui.knobs)
            m_params.insert(p.param, p.defaultValue);
        for (const ControlDef &p : m_ui.switches)
            m_params.insert(p.param, p.defaultValue);
        for (const ControlDef &p : m_ui.buttons)
            m_params.insert(p.param, p.defaultValue);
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
            m_leds.insert(led, 0.0);
    }

    QString typeId() const override { return m_typeId; }
    bool isAudioOutput() const override { return m_audioOutput; }

    bool hasParam(const QString &id) const override { return m_params.contains(id); }
    QHash<QString, double> allParams() const override { return m_params; }

    void setParam(const QString &id, double value) override {
        auto applyFrom = [&](const QList<ControlDef> &list) -> bool {
            for (const ControlDef &ctrl : list) {
                if (ctrl.param != id)
                    continue;
                double clamped = clampVal(finiteOr(value, ctrl.defaultValue), ctrl.min, ctrl.max);
                if (ctrl.step > 0.0)
                    clamped = std::round((clamped - ctrl.min) / ctrl.step) * ctrl.step + ctrl.min;
                m_params.insert(id, clampVal(clamped, ctrl.min, ctrl.max));
                return true;
            }
            return false;
        };
        if (applyFrom(m_ui.knobs) || applyFrom(m_ui.switches) || applyFrom(m_ui.buttons))
            return;
    }

    double param(const QString &id) const override { return m_params.value(id, 0.0); }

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

    QHash<QString, double> leds() const override { return m_leds; }
    double ledValue(const QString &ledId) const override { return m_leds.value(ledId, 0.0); }

    void resetBaseBuffers() {
        for (const PortDef &raw : m_ui.inputs) {
            PortDef p = PluginRegistry::normalizePort(raw, true);
            auto &buf = m_inputs[p.port];
            std::fill(buf.begin(), buf.end(), static_cast<float>(p.normalVoltage));
        }
        for (auto it = m_outputs.begin(); it != m_outputs.end(); ++it)
            std::fill(it.value().begin(), it.value().end(), 0.0f);
        for (auto it = m_leds.begin(); it != m_leds.end(); ++it)
            it.value() = 0.0;
    }

protected:
    QString m_typeId;
    UiContract m_ui;
    bool m_audioOutput = false;
    QHash<QString, double> m_params;
    QHash<QString, std::vector<float>> m_inputs;
    QHash<QString, std::vector<float>> m_outputs;
    QHash<QString, double> m_leds;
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
