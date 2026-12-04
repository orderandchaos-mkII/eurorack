#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// ADSR - 4-Stage Envelope Generator
class AdsrModule : public CoreModuleBase {
public:
    AdsrModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("adsr"), ui, false, sr, bs),
          m_eocPulseSamplesTarget(std::max(1, static_cast<int>(std::round(sr * 0.005)))) {}

    void process() override {
        double baseAttack = clampVal(param(QStringLiteral("attack")), 0.0, 1.0);
        double baseDecay = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        double sustainLevel = clampVal(param(QStringLiteral("sustain")), 0.0, 1.0) * 5.0;
        double baseRelease = clampVal(param(QStringLiteral("release")), 0.0, 1.0);

        const float *gateIn = m_inputs[QStringLiteral("gate")].data();
        const float *retrigIn = m_inputs[QStringLiteral("retrig")].data();
        const float *atkCV = m_inputs[QStringLiteral("attackCV")].data();
        const float *decCV = m_inputs[QStringLiteral("decayCV")].data();
        const float *relCV = m_inputs[QStringLiteral("releaseCV")].data();
        float *envOut = m_outputs[QStringLiteral("env")].data();
        float *invOut = m_outputs[QStringLiteral("inv")].data();
        float *eocOut = m_outputs[QStringLiteral("eoc")].data();

        auto knobToTime = [](double norm) { return 0.002 * std::pow(5000.0, clampVal(norm)); };
        auto calcCoeff = [&](double timeSec) {
            double samples = timeSec * m_sampleRate;
            return samples < 1.0 ? 1.0 : 1.0 - std::exp(-std::log(1001.0) / samples);
        };
        auto calcAttackCoeff = [&](double timeSec) {
            double samples = timeSec * m_sampleRate;
            return samples < 1.0 ? 1.0 : 1.0 - std::exp(-std::log(11.0) / samples);
        };

        for (int i = 0; i < m_blockSize; ++i) {
            double gateVal = finiteOr(gateIn[i]);
            double retrigVal = finiteOr(retrigIn[i]);
            bool gateHigh = gateVal >= 1.0;
            bool gateEdge = gateHigh && m_lastGate < 1.0;
            bool retrigEdge = retrigVal >= 1.0 && m_lastRetrig < 1.0;

            if (gateEdge || (retrigEdge && gateHigh))
                m_stage = Attack;
            if (!gateHigh && m_lastGate >= 1.0)
                m_stage = Release;

            m_lastGate = gateVal;
            m_lastRetrig = retrigVal;

            double attackMod = clampVal(baseAttack + clampVal(finiteOr(atkCV[i]), -5.0, 5.0) / 10.0);
            double decayMod = clampVal(baseDecay + clampVal(finiteOr(decCV[i]), -5.0, 5.0) / 10.0);
            double releaseMod = clampVal(baseRelease + clampVal(finiteOr(relCV[i]), -5.0, 5.0) / 10.0);

            double attackCoeff = calcAttackCoeff(knobToTime(attackMod));
            double decayCoeff = calcCoeff(knobToTime(decayMod));
            double releaseCoeff = calcCoeff(knobToTime(releaseMod));

            double eocTrig = m_eocRemaining > 0 ? 10.0 : 0.0;
            if (m_eocRemaining > 0)
                --m_eocRemaining;

            switch (m_stage) {
            case Attack:
                m_level += attackCoeff * (5.5 - m_level);
                if (m_level >= 5.0) {
                    m_level = 5.0;
                    m_stage = Decay;
                }
                break;
            case Decay:
                m_level += decayCoeff * (sustainLevel - m_level);
                if (std::abs(m_level - sustainLevel) < 0.001) {
                    m_level = sustainLevel;
                    m_stage = Sustain;
                }
                break;
            case Sustain:
                m_level = sustainLevel;
                break;
            case Release:
                m_level += releaseCoeff * (0.0 - m_level);
                if (m_level < 0.001) {
                    m_level = 0.0;
                    m_stage = Idle;
                    eocTrig = 10.0;
                    m_eocRemaining = m_eocPulseSamplesTarget - 1;
                }
                break;
            case Idle:
            default:
                m_level = 0.0;
                break;
            }

            envOut[i] = static_cast<float>(m_level);
            invOut[i] = static_cast<float>(-m_level);
            eocOut[i] = static_cast<float>(eocTrig);
        }

        m_leds[QStringLiteral("env")] = clampVal(m_level / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_stage = Idle;
        m_level = 0.0;
        m_lastGate = 0.0;
        m_lastRetrig = 0.0;
        m_eocRemaining = 0;
    }

private:
    enum Stage { Idle, Attack, Decay, Sustain, Release };
    Stage m_stage = Idle;
    double m_level = 0.0;
    double m_lastGate = 0.0;
    double m_lastRetrig = 0.0;
    int m_eocRemaining = 0;
    int m_eocPulseSamplesTarget;
};

} // namespace

void appendModulationModules(QList<ModuleDefinition> &out) {
    UiContract ui;
    ui.leds = {QStringLiteral("env")};
    ui.knobs = {
        makeKnob(QStringLiteral("attack"), QStringLiteral("Atk"), 0.0, 1.0, 0.2),
        makeKnob(QStringLiteral("decay"), QStringLiteral("Dec"), 0.0, 1.0, 0.3),
        makeKnob(QStringLiteral("sustain"), QStringLiteral("Sus"), 0.0, 1.0, 0.7),
        makeKnob(QStringLiteral("release"), QStringLiteral("Rel"), 0.0, 1.0, 0.4),
    };
    ui.inputs = {
        makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, true, 0.0, 10.0, 0.0),
        makePort(QStringLiteral("retrig"), QStringLiteral("Retr"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        makePort(QStringLiteral("attackCV"), QStringLiteral("Atk"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        makePort(QStringLiteral("decayCV"), QStringLiteral("Dec"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        makePort(QStringLiteral("releaseCV"), QStringLiteral("Rel"), SignalType::Cv, true, -5.0, 5.0, 0.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("env"), QStringLiteral("Env"), SignalType::Cv, false, 0.0, 5.0),
        makePort(QStringLiteral("inv"), QStringLiteral("Inv"), SignalType::Cv, false, -5.0, 0.0),
        makePort(QStringLiteral("eoc"), QStringLiteral("EOC"), SignalType::Trigger, false, 0.0, 10.0),
    };

    ModuleDefinition def;
    def.id = QStringLiteral("adsr");
    def.name = QStringLiteral("ADSR");
    def.hp = 4;
    def.colorToken = QStringLiteral("module-color-eight");
    def.category = QStringLiteral("modulation");
    def.ui = ui;
    def.createDsp = [ui](int sr, int bs) { return std::make_unique<AdsrModule>(ui, sr, bs); };
    out.append(def);
}

} // namespace eurorack
