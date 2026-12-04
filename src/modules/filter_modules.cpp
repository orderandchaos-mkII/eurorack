#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// VCF - 24dB/oct Transistor Ladder Filter
class VcfModule : public CoreModuleBase {
public:
    VcfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vcf"), ui, false, sr, bs),
          m_cutoffSlew(sr, 2.0) {}

    void process() override {
        double cutoffKnob = clampVal(param(QStringLiteral("cutoff")), 0.0, 1.0);
        double cutoffHz = 20.0 * std::pow(1000.0, cutoffKnob);
        double baseRes = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);

        const float *audioIn = m_inputs[QStringLiteral("audio")].data();
        const float *cutoffCV = m_inputs[QStringLiteral("cutoffCV")].data();
        const float *resCV = m_inputs[QStringLiteral("resCV")].data();
        float *lpf = m_outputs[QStringLiteral("lpf")].data();
        float *bpf = m_outputs[QStringLiteral("bpf")].data();
        float *hpf = m_outputs[QStringLiteral("hpf")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            double cvMod = clampVal(finiteOr(cutoffCV[i]), 0.0, 5.0) / 5.0;
            double modulatedHz = cutoffHz * std::pow(4.0, cvMod);
            double res = clampVal(baseRes + finiteOr(resCV[i]) / 10.0, 0.0, 1.1);
            double k = res * 4.0;

            double cutoffSmooth = m_cutoffSlew.process(modulatedHz);
            double fc = clampVal(cutoffSmooth / m_sampleRate, 0.0001, 0.45);
            double g = std::tan(kPi * fc);
            double G = g / (1.0 + g);

            double compensation = 1.0 + k * 0.5;
            double input = (finiteOr(audioIn[i]) / 5.0) * compensation;
            if (res >= 0.98 && !m_selfOscSeeded) {
                input += 1e-9;
                m_selfOscSeeded = true;
            } else if (res < 0.9) {
                m_selfOscSeeded = false;
            }

            double feedback = std::isfinite(m_delay[3]) ? m_delay[3] : 0.0;
            double u = input - std::tanh(feedback * k);

            for (int p = 0; p < 4; ++p) {
                double prevStage = (p == 0) ? u : m_stage[static_cast<size_t>(p - 1)];
                double prevDelay = std::isfinite(m_delay[static_cast<size_t>(p)])
                                       ? m_delay[static_cast<size_t>(p)]
                                       : 0.0;
                double v = G * (prevStage - prevDelay);
                double nextStage = v + prevDelay;
                double nextDelay = nextStage + v;
                m_stage[static_cast<size_t>(p)] = std::isfinite(nextStage) ? quietVal(nextStage) : 0.0;
                m_delay[static_cast<size_t>(p)] = std::isfinite(nextDelay) ? quietVal(nextDelay) : 0.0;
            }

            lpf[i] = static_cast<float>(softLimitVoltage(m_stage[3] * 5.0, 5.0));
            bpf[i] = static_cast<float>(softLimitVoltage((m_stage[1] - m_stage[3]) * 5.0, 5.0));
            hpf[i] = static_cast<float>(softLimitVoltage((u - m_stage[1]) * 5.0, 5.0));
        }

        m_leds[QStringLiteral("cutoff")] = cutoffKnob;
    }

    void reset() override {
        resetBaseBuffers();
        m_stage.fill(0.0);
        m_delay.fill(0.0);
        m_cutoffSlew.reset(0.0);
        m_selfOscSeeded = false;
    }

private:
    std::array<double, 4> m_stage{};
    std::array<double, 4> m_delay{};
    SlewFilter m_cutoffSlew;
    bool m_selfOscSeeded = false;
};

} // namespace

void appendFilterModules(QList<ModuleDefinition> &out) {
    UiContract ui;
    ui.leds = {QStringLiteral("cutoff")};
    ui.knobs = {
        makeKnob(QStringLiteral("cutoff"), QStringLiteral("Freq"), 0.0, 1.0, 0.5),
        makeKnob(QStringLiteral("resonance"), QStringLiteral("Res"), 0.0, 1.0, 0.3),
    };
    ui.inputs = {
        makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        makePort(QStringLiteral("cutoffCV"), QStringLiteral("Freq"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        makePort(QStringLiteral("resCV"), QStringLiteral("Res"), SignalType::Cv, true, 0.0, 10.0, 0.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("lpf"), QStringLiteral("LP"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("bpf"), QStringLiteral("BP"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("hpf"), QStringLiteral("HP"), SignalType::Audio, false, -5.0, 5.0),
    };

    ModuleDefinition def;
    def.id = QStringLiteral("vcf");
    def.name = QStringLiteral("VCF");
    def.hp = 4;
    def.colorToken = QStringLiteral("module-color-three");
    def.category = QStringLiteral("filter");
    def.ui = ui;
    def.createDsp = [ui](int sr, int bs) { return std::make_unique<VcfModule>(ui, sr, bs); };
    out.append(def);
}

} // namespace eurorack
