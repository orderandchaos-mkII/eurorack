#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// 1. ADSR - 4-Stage Envelope Generator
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

// 2. LFO - Morphing Low Frequency Oscillator (0..5V primary & inverted secondary)
class LfoModule : public CoreModuleBase {
public:
    LfoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("lfo"), ui, false, sr, bs) {}

    void process() override {
        const double rateKnob = clampVal(param(QStringLiteral("rateKnob")), 0.0, 1.0);
        const double waveKnob = clampVal(param(QStringLiteral("waveKnob")), 0.0, 1.0);
        const bool fastRange = param(QStringLiteral("range")) >= 0.5;
        const double minHz = fastRange ? 0.5 : 0.05;
        const double maxHz = fastRange ? 40.0 : 5.0;

        const float *rateCV = m_inputs[QStringLiteral("rateCV")].data();
        const float *waveCV = m_inputs[QStringLiteral("waveCV")].data();
        const float *resetIn = m_inputs[QStringLiteral("reset")].data();
        float *pri = m_outputs[QStringLiteral("primary")].data();
        float *sec = m_outputs[QStringLiteral("secondary")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rstHigh = finiteOr(resetIn[i]) >= 1.0;
            if (rstHigh && !m_lastReset)
                m_phase = 0.0;
            m_lastReset = rstHigh;

            const double rNorm = clampVal(rateKnob + clampVal(finiteOr(rateCV[i]), 0.0, 5.0) / 5.0);
            const double wNorm = clampVal(waveKnob + clampVal(finiteOr(waveCV[i]), 0.0, 5.0) / 5.0);
            const double freq = expMap(rNorm, minHz, maxHz);
            m_phase = wrapPhase(m_phase + freq / m_sampleRate);

            const double sine = 0.5 + 0.5 * std::sin(kTwoPi * m_phase);
            const double tri = 1.0 - std::abs(2.0 * m_phase - 1.0);
            const double saw = m_phase;
            const double sqr = m_phase < 0.5 ? 1.0 : 0.0;

            double val = sine;
            const double pos = wNorm * 3.0;
            if (pos < 1.0)
                val = linearInterpolate(sine, tri, pos);
            else if (pos < 2.0)
                val = linearInterpolate(tri, saw, pos - 1.0);
            else
                val = linearInterpolate(saw, sqr, pos - 2.0);

            pri[i] = static_cast<float>(val * 5.0);
            sec[i] = static_cast<float>((1.0 - val) * 5.0);
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_lastReset = false;
    }

private:
    double m_phase = 0.0;
    bool m_lastReset = false;
};

// 3. Quad LFO - Quadrature Sine LFO (0, 90, 180, 270 degrees ±5V)
class QuadLfoModule : public CoreModuleBase {
public:
    QuadLfoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("quad-lfo"), ui, false, sr, bs) {}

    void process() override {
        static constexpr std::array<double, 3> kMinHz{0.01, 0.1, 1.0};
        static constexpr std::array<double, 3> kMaxHz{1.0, 10.0, 100.0};
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const int range = static_cast<int>(clampVal(std::round(param(QStringLiteral("range"))), 0.0, 2.0));
        const double cvAmt = clampVal(param(QStringLiteral("rateCvAmt")), -1.0, 1.0);
        const double baseHz = expMap(rate, kMinHz[static_cast<size_t>(range)], kMaxHz[static_cast<size_t>(range)]);

        const float *vOct = m_inputs[QStringLiteral("rateCV")].data();
        const float *fm = m_inputs[QStringLiteral("rateMod")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *hold = m_inputs[QStringLiteral("hold")].data();
        float *o0 = m_outputs[QStringLiteral("out0")].data();
        float *o90 = m_outputs[QStringLiteral("out90")].data();
        float *o180 = m_outputs[QStringLiteral("out180")].data();
        float *o270 = m_outputs[QStringLiteral("out270")].data();

        double last0 = 0.0, last90 = 0.0, last180 = 0.0, last270 = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rstHigh = finiteOr(rst[i]) >= 1.0;
            if (rstHigh && !m_lastReset)
                m_phase = 0.0;
            m_lastReset = rstHigh;

            const bool held = finiteOr(hold[i]) >= 1.0;
            if (!held) {
                const double pitch = clampVal(finiteOr(vOct[i]), -5.0, 5.0);
                const double mod = clampVal(finiteOr(fm[i]), -5.0, 5.0) * cvAmt;
                const double hz = clampVal(baseHz * std::pow(2.0, pitch + mod), 0.001, m_sampleRate * 0.25);
                m_phase = wrapPhase(m_phase + hz / m_sampleRate);
            }

            const double rad = kTwoPi * m_phase;
            last0 = std::sin(rad) * 5.0;
            last90 = std::cos(rad) * 5.0;
            last180 = -last0;
            last270 = -last90;
            o0[i] = static_cast<float>(last0);
            o90[i] = static_cast<float>(last90);
            o180[i] = static_cast<float>(last180);
            o270[i] = static_cast<float>(last270);
        }

        m_leds[QStringLiteral("led0")] = clampVal((last0 + 5.0) / 10.0);
        m_leds[QStringLiteral("led90")] = clampVal((last90 + 5.0) / 10.0);
        m_leds[QStringLiteral("led180")] = clampVal((last180 + 5.0) / 10.0);
        m_leds[QStringLiteral("led270")] = clampVal((last270 + 5.0) / 10.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_lastReset = false;
    }

private:
    double m_phase = 0.0;
    bool m_lastReset = false;
};

// 4. OCHD - Eight Organic Free-Running Triangle LFOs (±5V)
class OchdModule : public CoreModuleBase {
public:
    OchdModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("ochd"), ui, false, sr, bs) {
        for (int c = 0; c < 8; ++c)
            m_phases[static_cast<size_t>(c)] = static_cast<double>(c) * 0.137;
    }

    void process() override {
        static constexpr std::array<double, 8> kRatios{1.0, 0.713, 0.517, 0.369, 0.257, 0.173, 0.111, 0.067};
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double cvAmt = clampVal(param(QStringLiteral("rateCvAmt")), -1.0, 1.0);
        const float *cvIn = m_inputs[QStringLiteral("rateCV")].data();

        std::array<float *, 8> outs{};
        for (int c = 0; c < 8; ++c)
            outs[static_cast<size_t>(c)] = m_outputs[QStringLiteral("out%1").arg(c + 1)].data();

        std::array<double, 8> lastVal{};
        for (int i = 0; i < m_blockSize; ++i) {
            const double mod = (clampVal(finiteOr(cvIn[i]), -5.0, 5.0) / 5.0) * cvAmt;
            const double baseHz = expMap(clampVal(rate + mod * 0.5, 0.0, 1.0), 0.04, 18.0);
            for (int c = 0; c < 8; ++c) {
                double &ph = m_phases[static_cast<size_t>(c)];
                ph = wrapPhase(ph + (baseHz * kRatios[static_cast<size_t>(c)]) / m_sampleRate);
                const double tri = (4.0 * std::abs(ph - 0.5) - 1.0) * 5.0;
                outs[static_cast<size_t>(c)][i] = static_cast<float>(tri);
                lastVal[static_cast<size_t>(c)] = tri;
            }
        }
        for (int c = 0; c < 8; ++c)
            m_leds[QStringLiteral("led%1").arg(c + 1)] = clampVal((lastVal[static_cast<size_t>(c)] + 5.0) / 10.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (int c = 0; c < 8; ++c)
            m_phases[static_cast<size_t>(c)] = static_cast<double>(c) * 0.137;
    }

private:
    std::array<double, 8> m_phases{};
};

// 5. RND - Deterministic Seeded Random Voltage Generator (0..10V)
class RndModule : public CoreModuleBase {
public:
    RndModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("rnd"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("clock"))
            m_clockConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("clock"))
            m_clockConnected = false;
    }

    void process() override {
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double amp = clampVal(param(QStringLiteral("amp")), 0.0, 1.0);
        const int seed = static_cast<int>(clampVal(std::round(param(QStringLiteral("seed"))), 0.0, 65535.0));
        if (!m_seeded || seed != m_activeSeed) {
            m_activeSeed = seed;
            m_seeded = true;
            m_rng.reseed(seed);
            m_prevTarget = m_rng.nextUnit();
            m_nextTarget = m_rng.nextUnit();
            m_phase = 0.0;
        }

        const double freq = expMap(rate, 0.1, 20.0);
        const float *clkIn = m_inputs[QStringLiteral("clock")].data();
        float *stepOut = m_outputs[QStringLiteral("step")].data();
        float *smoothOut = m_outputs[QStringLiteral("smooth")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            bool advance = false;
            if (m_clockConnected) {
                const bool clkHigh = finiteOr(clkIn[i]) >= 1.0;
                if (clkHigh && !m_lastClk)
                    advance = true;
                m_lastClk = clkHigh;
                m_phase = clampVal(m_phase + freq / m_sampleRate);
            } else {
                m_phase += freq / m_sampleRate;
                if (m_phase >= 1.0) {
                    m_phase -= std::floor(m_phase);
                    advance = true;
                }
            }
            if (advance) {
                m_prevTarget = m_nextTarget;
                m_nextTarget = m_rng.nextUnit();
                if (m_clockConnected)
                    m_phase = 0.0;
            }
            const double smooth = 0.5 - 0.5 * std::cos(kPi * clampVal(m_phase));
            const double smoothVal = linearInterpolate(m_prevTarget, m_nextTarget, smooth);
            stepOut[i] = static_cast<float>(m_nextTarget * amp * 10.0);
            smoothOut[i] = static_cast<float>(smoothVal * amp * 10.0);
            gateOut[i] = m_nextTarget >= 0.5 ? 10.0f : 0.0f;
        }
        m_leds[QStringLiteral("active")] = m_nextTarget * amp;
    }

    void reset() override {
        resetBaseBuffers();
        m_seeded = false;
        m_phase = 0.0;
        m_lastClk = false;
    }

private:
    Pcg32 m_rng{0};
    int m_activeSeed = 0;
    bool m_seeded = false;
    bool m_clockConnected = false;
    bool m_lastClk = false;
    double m_phase = 0.0;
    double m_prevTarget = 0.0;
    double m_nextTarget = 0.0;
};

// 6. ENVF - Audio Envelope Follower (0..10V Env, -10..0V Inv, 0/10V Gate)
class EnvfModule : public CoreModuleBase {
public:
    EnvfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("envf"), ui, false, sr, bs) {}

    void process() override {
        const double thresh = clampVal(param(QStringLiteral("threshold")), 0.0, 1.0) * 5.0;
        const double gain = 0.5 + clampVal(param(QStringLiteral("gain")), 0.0, 1.0) * 4.5;
        const double atkMs = expMap(param(QStringLiteral("attack")), 0.5, 100.0);
        const double relMs = expMap(param(QStringLiteral("release")), 5.0, 1000.0);
        const double atkCoeff = 1.0 - std::exp(-1000.0 / (m_sampleRate * atkMs));
        const double relCoeff = 1.0 - std::exp(-1000.0 / (m_sampleRate * relMs));

        const float *in = m_inputs[QStringLiteral("in")].data();
        float *envOut = m_outputs[QStringLiteral("env")].data();
        float *invOut = m_outputs[QStringLiteral("inv")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double rect = std::abs(finiteOr(in[i])) * gain;
            const double coeff = rect > m_env ? atkCoeff : relCoeff;
            m_env += coeff * (rect - m_env);
            if (m_env < 1e-12)
                m_env = 0.0;
            const double outV = clampVal(m_env, 0.0, 10.0);
            envOut[i] = static_cast<float>(outV);
            invOut[i] = static_cast<float>(-outV);
            gateOut[i] = outV >= thresh ? 10.0f : 0.0f;
        }
        m_leds[QStringLiteral("active")] = clampVal(m_env / 10.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_env = 0.0;
    }

private:
    double m_env = 0.0;
};

} // namespace

void appendModulationModules(QList<ModuleDefinition> &out) {
    // ADSR
    {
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

    // LFO
    {
        UiContract ui;
        ui.knobs = {
            makeKnob(QStringLiteral("rateKnob"), QStringLiteral("Rate"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("waveKnob"), QStringLiteral("Wave"), 0.0, 1.0, 0.0),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("range"), QStringLiteral("Fast"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Slow"), QStringLiteral("Fast")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("rateCV"), QStringLiteral("Rate"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("waveCV"), QStringLiteral("Wave"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Reset"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("primary"), QStringLiteral("Pri"), SignalType::Cv, false, 0.0, 5.0),
            makePort(QStringLiteral("secondary"), QStringLiteral("Sec"), SignalType::Cv, false, 0.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("lfo");
        def.name = QStringLiteral("LFO");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<LfoModule>(ui, sr, bs); };
        out.append(def);
    }

    // Quad LFO
    {
        UiContract ui;
        ui.leds = {QStringLiteral("led0"), QStringLiteral("led90"), QStringLiteral("led180"), QStringLiteral("led270")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.35),
            makeKnob(QStringLiteral("range"), QStringLiteral("Range"), 0.0, 2.0, 0.0, 1.0, true,
                     {QStringLiteral("Slow"), QStringLiteral("Med"), QStringLiteral("Fast")}),
            makeKnob(QStringLiteral("rateCvAmt"), QStringLiteral("CV Amt"), -1.0, 1.0, 0.0, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("rateCV"), QStringLiteral("1V/Oct"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("rateMod"), QStringLiteral("FM"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Reset"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("hold"), QStringLiteral("Hold"), SignalType::Gate, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out0"), QStringLiteral("0"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("out90"), QStringLiteral("90"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("out180"), QStringLiteral("180"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("out270"), QStringLiteral("270"), SignalType::Cv, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("quad-lfo");
        def.name = QStringLiteral("Quad LFO");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<QuadLfoModule>(ui, sr, bs); };
        out.append(def);
    }

    // OCHD
    {
        UiContract ui;
        for (int c = 1; c <= 8; ++c) {
            ui.leds.append(QStringLiteral("led%1").arg(c));
            ui.outputs.append(makePort(QStringLiteral("out%1").arg(c), QString::number(c), SignalType::Cv, false, -5.0, 5.0));
        }
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("rateCvAmt"), QStringLiteral("CV Amt"), -1.0, 1.0, 1.0, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("rateCV"), QStringLiteral("CV"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("ochd");
        def.name = QStringLiteral("OCHD");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-two");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<OchdModule>(ui, sr, bs); };
        out.append(def);
    }

    // RND
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("amp"), QStringLiteral("Amp"), 0.0, 1.0, 1.0),
            makeKnob(QStringLiteral("seed"), QStringLiteral("Seed"), 0.0, 65535.0, 0.0, 1.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("step"), QStringLiteral("Step"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("smooth"), QStringLiteral("Smth"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("rnd");
        def.name = QStringLiteral("RND");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-twelve");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<RndModule>(ui, sr, bs); };
        out.append(def);
    }

    // ENVF
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("threshold"), QStringLiteral("Thresh"), 0.0, 1.0, 0.1, 0.0, true),
            makeKnob(QStringLiteral("gain"), QStringLiteral("Gain"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("attack"), QStringLiteral("Atk"), 0.0, 1.0, 0.1, 0.0, true),
            makeKnob(QStringLiteral("release"), QStringLiteral("Rel"), 0.0, 1.0, 0.3, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("in"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("env"), QStringLiteral("Env"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("inv"), QStringLiteral("Inv"), SignalType::Cv, false, -10.0, 0.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("envf");
        def.name = QStringLiteral("ENVF");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<EnvfModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
