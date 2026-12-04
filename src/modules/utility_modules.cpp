#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// VCA - Dual DC-Coupled Linear VCA
class VcaModule : public CoreModuleBase {
public:
    VcaModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vca"), ui, false, sr, bs),
          m_cv1Slew(sr, 3.0),
          m_cv2Slew(sr, 3.0),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {
        m_cv1Slew.reset(5.0);
        m_cv2Slew.reset(5.0);
    }

    void process() override {
        double g1 = clampVal(param(QStringLiteral("ch1Gain")), 0.0, 1.0);
        double g2 = clampVal(param(QStringLiteral("ch2Gain")), 0.0, 1.0);
        const float *in1 = m_inputs[QStringLiteral("ch1In")].data();
        const float *cv1 = m_inputs[QStringLiteral("ch1CV")].data();
        const float *in2 = m_inputs[QStringLiteral("ch2In")].data();
        const float *cv2 = m_inputs[QStringLiteral("ch2CV")].data();
        float *out1 = m_outputs[QStringLiteral("ch1Out")].data();
        float *out2 = m_outputs[QStringLiteral("ch2Out")].data();

        double pk1 = 0.0;
        double pk2 = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            double cv1Gain = clampVal(m_cv1Slew.process(finiteOr(cv1[i], 5.0)), 0.0, 5.0) / 5.0;
            double cv2Gain = clampVal(m_cv2Slew.process(finiteOr(cv2[i], 5.0)), 0.0, 5.0) / 5.0;
            double s1 = finiteOr(in1[i]) * g1 * cv1Gain;
            double s2 = finiteOr(in2[i]) * g2 * cv2Gain;
            out1[i] = static_cast<float>(s1);
            out2[i] = static_cast<float>(s2);
            pk1 = std::max(pk1, std::abs(s1));
            pk2 = std::max(pk2, std::abs(s2));
        }

        m_leds[QStringLiteral("ch1")] =
            clampVal(std::max(pk1 / 5.0, m_leds[QStringLiteral("ch1")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("ch2")] =
            clampVal(std::max(pk2 / 5.0, m_leds[QStringLiteral("ch2")] * m_ledDecay), 0.0, 1.0);
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("ch1CV") && !m_cv1Connected) {
            m_cv1Connected = true;
            m_cv1Slew.reset(0.0);
        } else if (port == QStringLiteral("ch2CV") && !m_cv2Connected) {
            m_cv2Connected = true;
            m_cv2Slew.reset(0.0);
        }
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("ch1CV") && m_cv1Connected) {
            m_cv1Connected = false;
            m_cv1Slew.reset(5.0);
        } else if (port == QStringLiteral("ch2CV") && m_cv2Connected) {
            m_cv2Connected = false;
            m_cv2Slew.reset(5.0);
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_cv1Slew.reset(m_cv1Connected ? 0.0 : 5.0);
        m_cv2Slew.reset(m_cv2Connected ? 0.0 : 5.0);
    }

private:
    SlewFilter m_cv1Slew;
    SlewFilter m_cv2Slew;
    double m_ledDecay;
    bool m_cv1Connected = false;
    bool m_cv2Connected = false;
};

// OUT - Stereo Audio Output Sink & Peak Meter
class OutModule : public CoreModuleBase {
public:
    OutModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("out"), ui, true, sr, bs) {}

    void process() override {
        const float *inL = m_inputs[QStringLiteral("L")].data();
        const float *inR = m_inputs[QStringLiteral("R")].data();
        double peakL = 0.0;
        double peakR = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            peakL = std::max(peakL, std::abs(finiteOr(inL[i])));
            peakR = std::max(peakR, std::abs(finiteOr(inR[i])));
        }
        m_leds[QStringLiteral("L")] = clampVal(peakL / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("R")] = clampVal(peakR / 5.0, 0.0, 1.0);
    }

    void reset() override { resetBaseBuffers(); }
};

} // namespace

void appendUtilityModules(QList<ModuleDefinition> &out) {
    // VCA
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("ch1Gain"), QStringLiteral("Ch1"), 0.0, 1.0, 0.8),
            makeKnob(QStringLiteral("ch2Gain"), QStringLiteral("Ch2"), 0.0, 1.0, 0.8),
        };
        ui.inputs = {
            makePort(QStringLiteral("ch1In"), QStringLiteral("In 1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("ch1CV"), QStringLiteral("CV 1"), SignalType::Cv, true, 0.0, 5.0, 5.0),
            makePort(QStringLiteral("ch2In"), QStringLiteral("In 2"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("ch2CV"), QStringLiteral("CV 2"), SignalType::Cv, true, 0.0, 5.0, 5.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("ch1Out"), QStringLiteral("Out1"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("ch2Out"), QStringLiteral("Out2"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("vca");
        def.name = QStringLiteral("VCA");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<VcaModule>(ui, sr, bs); };
        out.append(def);
    }

    // OUT (audio output sink)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("L"), QStringLiteral("R")};
        ui.knobs = {
            makeKnob(QStringLiteral("volume"), QStringLiteral("Vol"), 0.0, 1.0, 0.8),
        };
        ui.inputs = {
            makePort(QStringLiteral("L"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("R"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("out");
        def.name = QStringLiteral("OUT");
        def.hp = 3;
        def.role = ModuleRole::AudioOutput;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("output");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<OutModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
