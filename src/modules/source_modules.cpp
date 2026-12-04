#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// VCO - CEM3340 PolyBLEP Analog Oscillator (±5V outputs)
class VcoModule : public CoreModuleBase {
public:
    VcoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vco"), ui, false, sr, bs),
          m_pitchSlew(sr, 5.0),
          m_pwmSlew(sr, 2.0) {
        m_pwmSlew.reset(0.5);
    }

    void process() override {
        double base = expMap(param(QStringLiteral("coarse")), 4.3, 22000.0);
        double fine = param(QStringLiteral("fine"));
        m_pitchSlew.setTimeMs(std::max(0.1, param(QStringLiteral("glide"))));

        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *fmIn = m_inputs[QStringLiteral("fm")].data();
        const float *pwmIn = m_inputs[QStringLiteral("pwm")].data();
        const float *syncIn = m_inputs[QStringLiteral("sync")].data();
        float *tri = m_outputs[QStringLiteral("triangle")].data();
        float *saw = m_outputs[QStringLiteral("ramp")].data();
        float *sqr = m_outputs[QStringLiteral("pulse")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            double vOctVal = clampVal(finiteOr(vOctIn[i]), -8.0, 8.0);
            double fmVal = finiteOr(fmIn[i]);
            double pwmVal = finiteOr(pwmIn[i], 2.5);
            double syncVal = finiteOr(syncIn[i]);

            double targetDuty = 0.05 + clampVal(pwmVal, 0.0, 5.0) / 5.0 * 0.90;
            double smoothedVOct = m_pitchSlew.process(vOctVal);
            double smoothedDuty = m_pwmSlew.process(targetDuty);

            double requestedFreq = base * std::pow(2.0, smoothedVOct) * std::pow(2.0, fine / 12.0) + fmVal * 200.0;
            double freq = clampVal(requestedFreq, 0.0, m_sampleRate * 0.45);
            double inc = freq / m_sampleRate;

            bool syncHigh = syncVal >= 1.0;
            if (!m_lastSync && syncHigh)
                m_phase = 0.0;
            m_lastSync = syncHigh;

            m_phase = wrapPhase(m_phase + inc);
            double t = m_phase;

            double sawVal = 2.0 * t - 1.0 - polyBlep(t, inc);
            double sqrVal = (t < smoothedDuty ? 1.0 : -1.0)
                            + polyBlep(t, inc)
                            - polyBlep(wrapPhase(t - smoothedDuty), inc);
            double triVal = 4.0 * std::abs(t - 0.5) - 1.0;

            tri[i] = static_cast<float>(softLimitVoltage(triVal * 5.0, 5.0));
            saw[i] = static_cast<float>(softLimitVoltage(sawVal * 5.0, 5.0));
            sqr[i] = static_cast<float>(softLimitVoltage(sqrVal * 5.0, 5.0));
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_lastSync = false;
        m_pitchSlew.reset(0.0);
        m_pwmSlew.reset(0.5);
    }

private:
    double m_phase = 0.0;
    bool m_lastSync = false;
    SlewFilter m_pitchSlew;
    SlewFilter m_pwmSlew;
};

} // namespace

void appendSourceModules(QList<ModuleDefinition> &out) {
    UiContract ui;
    ui.knobs = {
        makeKnob(QStringLiteral("coarse"), QStringLiteral("Coarse"), 0.0, 1.0, 0.4),
        makeKnob(QStringLiteral("fine"), QStringLiteral("Fine"), -6.0, 6.0, 0.0),
        makeKnob(QStringLiteral("glide"), QStringLiteral("Glide"), 0.0, 100.0, 5.0),
    };
    ui.inputs = {
        makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -8.0, 8.0, 0.0),
        makePort(QStringLiteral("fm"), QStringLiteral("FM"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        makePort(QStringLiteral("pwm"), QStringLiteral("PWM"), SignalType::Cv, true, 0.0, 5.0, 2.5),
        makePort(QStringLiteral("sync"), QStringLiteral("Sync"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("triangle"), QStringLiteral("Tri"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("ramp"), QStringLiteral("Saw"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("pulse"), QStringLiteral("Pls"), SignalType::Audio, false, -5.0, 5.0),
    };
    ui.staggeredSockets = true;

    ModuleDefinition def;
    def.id = QStringLiteral("vco");
    def.name = QStringLiteral("VCO");
    def.hp = 3;
    def.colorToken = QStringLiteral("module-color-six");
    def.category = QStringLiteral("source");
    def.ui = ui;
    def.createDsp = [ui](int sr, int bs) { return std::make_unique<VcoModule>(ui, sr, bs); };
    out.append(def);
}

} // namespace eurorack
