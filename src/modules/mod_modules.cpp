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

// 2. LFO - Morphing Low Frequency Oscillator (0..5V primary + 4-shape secondary)
class LfoModule : public CoreModuleBase {
public:
    LfoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("lfo"), ui, false, sr, bs) {}

    void process() override {
        const double rateKnob = clampVal(param(QStringLiteral("rateKnob")), 0.0, 1.0);
        const double waveKnob = clampVal(param(QStringLiteral("waveKnob")), 0.0, 1.0);
        const bool fastRange = param(QStringLiteral("range")) >= 0.5;
        const double minHz = fastRange ? (1.0 / 3.3) : (1.0 / 27.0);
        const double maxHz = fastRange ? 152.0 : 20.0;
        const double fBase = expMap(rateKnob, minHz, maxHz);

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

            const double t = m_phase;
            const double wNorm = clampVal(waveKnob + clampVal(finiteOr(waveCV[i]), 0.0, 5.0) / 5.0, 0.0, 1.0);
            const double pos = wNorm * 3.0;

            // Primary waveforms (-1..+1 -> 0..5V)
            const double pSin = std::sin(kTwoPi * t);
            const double pTri = 2.0 * std::abs(2.0 * (t - 0.5)) - 1.0;
            const double pSaw = 2.0 * t - 1.0;
            const double pSqr = t < 0.5 ? 1.0 : -1.0;
            double pVal = pSin;
            if (pos < 1.0) pVal = linearInterpolate(pSin, pTri, pos);
            else if (pos < 2.0) pVal = linearInterpolate(pTri, pSaw, pos - 1.0);
            else pVal = linearInterpolate(pSaw, pSqr, pos - 2.0);

            // Secondary 4-waveform morph bank (-1..+1 -> 0..5V)
            const double s0 = std::abs(std::sin(kTwoPi * t)) - std::abs(std::cos(kTwoPi * t));
            const double s1 = std::sin(kTwoPi * t) * std::sin(8.0 * kTwoPi * t);
            const double s2 = 1.0 - 2.0 * t;
            const double s3 = std::round((pTri + 1.0) * 2.0) / 2.0 - 1.0;
            double sVal = s0;
            if (pos < 1.0) sVal = linearInterpolate(s0, s1, pos);
            else if (pos < 2.0) sVal = linearInterpolate(s1, s2, pos - 1.0);
            else sVal = linearInterpolate(s2, s3, pos - 2.0);

            pri[i] = static_cast<float>(clampVal((pVal * 0.5 + 0.5) * 5.0, 0.0, 5.0));
            sec[i] = static_cast<float>(clampVal((sVal * 0.5 + 0.5) * 5.0, 0.0, 5.0));

            const double freq = clampVal(fBase * std::pow(2.0, clampVal(finiteOr(rateCV[i]), 0.0, 5.0)),
                                         0.001, m_sampleRate * 0.45);
            m_phase = wrapPhase(m_phase + freq / m_sampleRate);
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
        static constexpr std::array<double, 3> kMinHz{0.1, 1.0, 30.0};
        static constexpr std::array<double, 3> kMaxHz{10.0, 150.0, 3500.0};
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

        const double maxHz = std::min(5000.0, m_sampleRate * 0.45);
        double last0 = 0.0, last90 = 0.0, last180 = 0.0, last270 = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rstHigh = finiteOr(rst[i]) >= 1.0;
            if (rstHigh && !m_lastReset)
                m_phase = 0.0;
            m_lastReset = rstHigh;

            const double rad = kTwoPi * m_phase;
            last0 = std::sin(rad) * 5.0;
            last90 = std::cos(rad) * 5.0;
            last180 = -last0;
            last270 = -last90;
            o0[i] = static_cast<float>(last0);
            o90[i] = static_cast<float>(last90);
            o180[i] = static_cast<float>(last180);
            o270[i] = static_cast<float>(last270);

            const bool held = finiteOr(hold[i]) > 2.0;
            if (!held) {
                const double pitch = clampVal(finiteOr(vOct[i]), -5.0, 5.0);
                const double mod = clampVal(finiteOr(fm[i]), -5.0, 5.0) * cvAmt;
                const double hz = clampVal(baseHz * std::pow(2.0, pitch + mod), 1.0 / 600.0, maxHz);
                m_phase = wrapPhase(m_phase + hz / m_sampleRate);
            }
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
        : CoreModuleBase(QStringLiteral("ochd"), ui, false, sr, bs),
          m_pRate(bindParam(QStringLiteral("rate"))),
          m_pCvAmt(bindParam(QStringLiteral("rateCvAmt"))),
          m_inCv(bindInput(QStringLiteral("rateCV"))) {
        for (int c = 0; c < 8; ++c) {
            m_phases[static_cast<size_t>(c)] = static_cast<double>(c) * 0.137;
            m_outs[static_cast<size_t>(c)] = bindOutput(QStringLiteral("out%1").arg(c + 1));
            m_ledOuts[static_cast<size_t>(c)] = bindLed(QStringLiteral("led%1").arg(c + 1));
        }
    }

    void process() override {
        static constexpr std::array<double, 8> kRatios{1.0, 0.54, 0.29, 0.16, 0.087, 0.047, 0.026, 0.014};
        static constexpr double kMinBaseFreq = 1.0 / (1500.0 * 0.014);
        static constexpr double kLog2Span = 11.714245517666122; // log2(160 / (1/21))
        const double rate = clampVal(*m_pRate, 0.0, 1.0);
        const double cvAmt = clampVal(*m_pCvAmt, -1.0, 1.0);
        const float *cvIn = m_inCv;
        const double invSr = 1.0 / static_cast<double>(m_sampleRate);

        std::array<double, 8> lastVal{};
        for (int i = 0; i < m_blockSize; ++i) {
            const double rawRate = rate + (clampVal(finiteOr(cvIn[i]), -5.0, 5.0) * 0.2) * cvAmt;
            const bool stalled = rawRate < 0.0;
            const double effRate = clampVal(rawRate, 0.0, 1.0);
            const double baseInc = (kMinBaseFreq * fastExp2(effRate * kLog2Span)) * invSr;
            for (int c = 0; c < 8; ++c) {
                double &ph = m_phases[static_cast<size_t>(c)];
                if (!stalled)
                    ph = wrapPhase(ph + baseInc * kRatios[static_cast<size_t>(c)]);
                const double tri = (4.0 * std::abs(ph - 0.5) - 1.0) * 5.0;
                m_outs[static_cast<size_t>(c)][i] = static_cast<float>(tri);
                lastVal[static_cast<size_t>(c)] = tri;
            }
        }
        for (int c = 0; c < 8; ++c)
            *m_ledOuts[static_cast<size_t>(c)] = clampVal((lastVal[static_cast<size_t>(c)] + 5.0) * 0.1);
    }

    void reset() override {
        resetBaseBuffers();
        for (int c = 0; c < 8; ++c)
            m_phases[static_cast<size_t>(c)] = static_cast<double>(c) * 0.137;
    }

private:
    std::array<double, 8> m_phases{};
    const double *m_pRate = nullptr;
    const double *m_pCvAmt = nullptr;
    const float *m_inCv = nullptr;
    std::array<float *, 8> m_outs{};
    std::array<double *, 8> m_ledOuts{};
};

// 5. RND - Deterministic Seeded Random Voltage Generator (0..10V, RC Smooth + 10ms Gate)
class RndModule : public CoreModuleBase {
public:
    RndModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("rnd"), ui, false, sr, bs),
          m_gatePulseSamples(std::max(1, static_cast<int>(std::lround(0.01 * sr)))) {}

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
            m_currentValue = 0.0;
            m_smoothValue = 0.0;
            m_phase = 0.0;
            m_gateLeft = 0;
        }

        const double sr = static_cast<double>(m_sampleRate);
        const double freq = expMap(rate, 0.1, 20.0);
        const double slewSec = 0.25 * std::pow(0.02, rate);
        const double slewCoeff = 1.0 - std::exp(-1.0 / (slewSec * sr));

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
            } else {
                m_phase += freq / sr;
                if (m_phase >= 1.0) {
                    m_phase -= std::floor(m_phase);
                    advance = true;
                }
            }
            if (advance) {
                if (!m_clockConnected || m_rng.nextUnit() <= rate) {
                    m_currentValue = m_rng.nextUnit();
                    m_gateLeft = m_gatePulseSamples;
                }
            }

            m_smoothValue += slewCoeff * (m_currentValue - m_smoothValue);
            stepOut[i] = static_cast<float>(m_currentValue * amp * 10.0);
            smoothOut[i] = static_cast<float>(m_smoothValue * amp * 10.0);
            gateOut[i] = m_gateLeft > 0 ? 10.0f : 0.0f;
            if (m_gateLeft > 0)
                --m_gateLeft;
        }
        m_leds[QStringLiteral("active")] = m_currentValue * amp;
    }

    void reset() override {
        resetBaseBuffers();
        m_seeded = false;
        m_phase = 0.0;
        m_lastClk = false;
        m_currentValue = 0.0;
        m_smoothValue = 0.0;
        m_gateLeft = 0;
    }

private:
    Pcg32 m_rng{0};
    int m_gatePulseSamples;
    int m_activeSeed = 0;
    bool m_seeded = false;
    bool m_clockConnected = false;
    bool m_lastClk = false;
    double m_phase = 0.0;
    double m_currentValue = 0.0;
    double m_smoothValue = 0.0;
    int m_gateLeft = 0;
};

// 6. ENVF - Audio Envelope Follower (Plankton Electronics ENVF contract)
class EnvfModule : public CoreModuleBase {
public:
    EnvfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("envf"), ui, false, sr, bs) {}

    void process() override {
        const double thresholdV = clampVal(param(QStringLiteral("threshold")), 0.0, 1.0) * 5.0;
        const double gain = clampVal(param(QStringLiteral("gain")), 0.0, 1.0);
        const bool slow = param(QStringLiteral("slope")) >= 0.5;
        const double atkMs = slow ? 10.0 : 1.0;
        const double relMs = slow ? 100.0 : 10.0;
        const double atkCoef = std::pow(0.01, 1.0 / (atkMs * m_sampleRate * 0.001));
        const double relCoef = std::pow(0.01, 1.0 / (relMs * m_sampleRate * 0.001));

        const float *audio = m_inputs[QStringLiteral("audio")].data();
        float *envOut = m_outputs[QStringLiteral("env")].data();
        float *invOut = m_outputs[QStringLiteral("inv")].data();

        bool thresholdExceeded = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const double rectified = std::abs(finiteOr(audio[i]));
            if (rectified >= thresholdV) {
                thresholdExceeded = true;
                if (rectified > m_env)
                    m_env = atkCoef * (m_env - rectified) + rectified;
                else
                    m_env = relCoef * (m_env - rectified) + rectified;
            } else {
                m_env *= relCoef;
            }
            if (m_env < 1e-12)
                m_env = 0.0;
            const double scaledEnv = clampVal(m_env * 2.0 * gain, 0.0, 10.0);
            envOut[i] = static_cast<float>(scaledEnv);
            invOut[i] = static_cast<float>(10.0 - scaledEnv);
        }
        m_leds[QStringLiteral("active")] = thresholdExceeded ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_env = 0.0;
        auto &invBuf = m_outputs[QStringLiteral("inv")];
        std::fill(invBuf.begin(), invBuf.end(), 10.0f);
    }

private:
    double m_env = 0.0;
};

// ---------------------------------------------------------------------------
// FUNC - Rise/Fall Function Generator (Maths-inspired, 0.5ms..10s, 5ms EOR/EOC)
// ---------------------------------------------------------------------------
class FuncModule : public CoreModuleBase {
public:
    FuncModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("func"), ui, false, sr, bs),
          m_pulseWidth(std::max(1, static_cast<int>(std::lround(0.005 * sr)))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("in"))
            m_inConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("in"))
            m_inConnected = false;
    }

    static double applyCurve(double t, double curve) {
        const double tc = clampVal(t, 0.0, 1.0);
        if (curve < 0.5) {
            const double amt = (0.5 - curve) * 2.0;
            const double pw = 0.3 + 0.7 * (1.0 - amt);
            return tc * (1.0 - amt) + std::pow(tc, pw) * amt;
        }
        if (curve > 0.5) {
            const double amt = (curve - 0.5) * 2.0;
            const double pw = 1.0 + 3.0 * amt;
            return tc * (1.0 - amt) + std::pow(tc, pw) * amt;
        }
        return tc;
    }

    void process() override {
        const double riseKnob = clampVal(param(QStringLiteral("rise")), 0.0, 1.0);
        const double fallKnob = clampVal(param(QStringLiteral("fall")), 0.0, 1.0);
        const double curve = clampVal(param(QStringLiteral("curve")), 0.0, 1.0);
        const bool cycleSwitch = param(QStringLiteral("cycle")) >= 0.5;

        const float *inBuf = m_inputs[QStringLiteral("in")].data();
        const float *trigBuf = m_inputs[QStringLiteral("trig")].data();
        const float *riseCv = m_inputs[QStringLiteral("riseCV")].data();
        const float *fallCv = m_inputs[QStringLiteral("fallCV")].data();
        const float *cycleCv = m_inputs[QStringLiteral("cycleCV")].data();

        float *outBuf = m_outputs[QStringLiteral("out")].data();
        float *invBuf = m_outputs[QStringLiteral("inv")].data();
        float *eorBuf = m_outputs[QStringLiteral("eor")].data();
        float *eocBuf = m_outputs[QStringLiteral("eoc")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double baseRiseSec = expMap(riseKnob, 0.0005, 10.0);
        const double baseFallSec = expMap(fallKnob, 0.0005, 10.0);

        for (int i = 0; i < m_blockSize; ++i) {
            const bool trigHigh = std::isfinite(trigBuf[i]) && trigBuf[i] >= 1.0f;
            const bool trigRise = trigHigh && !m_lastTrig;
            m_lastTrig = trigHigh;

            const bool cycling = cycleSwitch || (std::isfinite(cycleCv[i]) && cycleCv[i] > 2.5f);
            const double riseSec = baseRiseSec * std::pow(2.0, clampVal(finiteOr(riseCv[i]), -5.0, 5.0) / 2.5);
            const double fallSec = baseFallSec * std::pow(2.0, clampVal(finiteOr(fallCv[i]), -5.0, 5.0) / 2.5);
            const double riseStep = 1.0 / std::max(1.0, riseSec * sr);
            const double fallStep = 1.0 / std::max(1.0, fallSec * sr);

            double levelOut = 0.0;
            if (m_inConnected) {
                const double target = clampVal(finiteOr(inBuf[i]) / 10.0, 0.0, 1.0);
                if (target > m_slewOut) {
                    m_slewOut = std::min(target, m_slewOut + riseStep);
                    if (m_slewOut >= target && !m_wasAtPeak) {
                        m_eorLeft = m_pulseWidth;
                        m_wasAtPeak = true;
                    }
                } else if (target < m_slewOut) {
                    m_wasAtPeak = false;
                    m_slewOut = std::max(target, m_slewOut - fallStep);
                    if (m_slewOut <= target && target <= 1e-4)
                        m_eocLeft = m_pulseWidth;
                }
                levelOut = m_slewOut; // Slew mode outputs raw without applyCurve!
            } else {
                if (trigRise && !m_rising && !m_falling) {
                    m_rising = true;
                    m_phase = 0.0;
                } else if (cycling && !m_rising && !m_falling) {
                    m_rising = true;
                    m_phase = 0.0;
                }

                if (m_rising) {
                    m_phase += riseStep * 0.5;
                    if (m_phase >= 0.5) {
                        m_phase = 0.5;
                        m_rising = false;
                        m_falling = true;
                        m_eorLeft = m_pulseWidth;
                    }
                    levelOut = applyCurve(m_phase * 2.0, curve);
                } else if (m_falling) {
                    m_phase += fallStep * 0.5;
                    if (m_phase >= 1.0) {
                        m_phase = 0.0;
                        m_falling = false;
                        m_eocLeft = m_pulseWidth;
                        levelOut = 0.0;
                    } else {
                        levelOut = 1.0 - applyCurve((m_phase - 0.5) * 2.0, curve);
                    }
                }
                m_slewOut = levelOut;
            }

            const double volts = clampVal(levelOut * 10.0, 0.0, 10.0);
            outBuf[i] = static_cast<float>(volts);
            invBuf[i] = static_cast<float>(10.0 - volts);
            eorBuf[i] = m_eorLeft > 0 ? 10.0f : 0.0f;
            eocBuf[i] = m_eocLeft > 0 ? 10.0f : 0.0f;
            if (m_eorLeft > 0) --m_eorLeft;
            if (m_eocLeft > 0) --m_eocLeft;
        }

        m_leds[QStringLiteral("level")] = clampVal(m_slewOut, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_slewOut = 0.0;
        m_rising = false;
        m_falling = false;
        m_lastTrig = false;
        m_wasAtPeak = false;
        m_eorLeft = 0;
        m_eocLeft = 0;
    }

private:
    int m_pulseWidth;
    bool m_inConnected = false;
    double m_phase = 0.0;
    double m_slewOut = 0.0;
    bool m_rising = false;
    bool m_falling = false;
    bool m_lastTrig = false;
    bool m_wasAtPeak = false;
    int m_eorLeft = 0;
    int m_eocLeft = 0;
};

// ---------------------------------------------------------------------------
// Chaos - 3D Lorenz Strange Attractor (RK4, On-Attractor Init, 1V/Oct Rate CV)
// ---------------------------------------------------------------------------
class ChaosModule : public CoreModuleBase {
public:
    static constexpr double kInitX = 13.79322908927515;
    static constexpr double kInitY = 12.951847112857063;
    static constexpr double kInitZ = 34.901636990308354;

    ChaosModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("chaos"), ui, false, sr, bs) {}

    void process() override {
        static constexpr double kSigma = 10.0;
        static constexpr double kBeta = 8.0 / 3.0;

        const double rateKnob = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double charKnob = clampVal(param(QStringLiteral("character")), 0.0, 1.0);
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double knobSpeed = expMap(rateKnob, 0.02, 20.0);

        const float *rateCv = m_inputs[QStringLiteral("rateCV")].data();
        const float *charCv = m_inputs[QStringLiteral("characterCV")].data();
        const float *resetBuf = m_inputs[QStringLiteral("reset")].data();

        float *outX = m_outputs[QStringLiteral("x")].data();
        float *outY = m_outputs[QStringLiteral("y")].data();
        float *outZ = m_outputs[QStringLiteral("z")].data();
        float *outLobe = m_outputs[QStringLiteral("lobe")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double lastZ = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rstHigh = std::isfinite(resetBuf[i]) && resetBuf[i] >= 1.0f;
            if (rstHigh && !m_lastReset) {
                m_x = kInitX;
                m_y = kInitY;
                m_z = kInitZ;
            }
            m_lastReset = rstHigh;

            const double speed = clampVal(knobSpeed * std::pow(2.0, clampVal(finiteOr(rateCv[i]), -5.0, 5.0)),
                                          0.000625, 20.0);
            const double dt = speed / sr;
            const double rho = 24.0 + 12.0 * clampVal(charKnob + clampVal(finiteOr(charCv[i]), -5.0, 5.0) / 5.0, 0.0, 1.0);

            auto deriv = [rho](double x, double y, double z, double &dx, double &dy, double &dz) {
                dx = kSigma * (y - x);
                dy = x * (rho - z) - y;
                dz = x * y - kBeta * z;
            };

            double k1x, k1y, k1z, k2x, k2y, k2z, k3x, k3y, k3z, k4x, k4y, k4z;
            deriv(m_x, m_y, m_z, k1x, k1y, k1z);
            deriv(m_x + 0.5 * dt * k1x, m_y + 0.5 * dt * k1y, m_z + 0.5 * dt * k1z, k2x, k2y, k2z);
            deriv(m_x + 0.5 * dt * k2x, m_y + 0.5 * dt * k2y, m_z + 0.5 * dt * k2z, k3x, k3y, k3z);
            deriv(m_x + dt * k3x, m_y + dt * k3y, m_z + dt * k3z, k4x, k4y, k4z);

            m_x += (dt / 6.0) * (k1x + 2.0 * k2x + 2.0 * k3x + k4x);
            m_y += (dt / 6.0) * (k1y + 2.0 * k2y + 2.0 * k3y + k4y);
            m_z += (dt / 6.0) * (k1z + 2.0 * k2z + 2.0 * k3z + k4z);

            if (!std::isfinite(m_x) || !std::isfinite(m_y) || !std::isfinite(m_z)
                || std::abs(m_x) > 1000.0 || std::abs(m_y) > 1000.0 || std::abs(m_z) > 1000.0) {
                m_x = kInitX;
                m_y = kInitY;
                m_z = kInitZ;
            }

            const double vx = depth * softLimitVoltage(0.25 * m_x, 5.0, 0.9);
            const double vy = depth * softLimitVoltage(0.20 * m_y, 5.0, 0.9);
            const double vz = depth * softLimitVoltage(0.20 * (m_z - (rho - 1.0)), 5.0, 0.9);
            outX[i] = static_cast<float>(vx);
            outY[i] = static_cast<float>(vy);
            outZ[i] = static_cast<float>(vz);
            outLobe[i] = m_x >= 0.0 ? 10.0f : 0.0f;
            lastZ = vz;
        }

        m_leds[QStringLiteral("xLed")] = clampVal(0.25 * m_x / 10.0 + 0.5, 0.0, 1.0);
        m_leds[QStringLiteral("yLed")] = clampVal(0.20 * m_y / 10.0 + 0.5, 0.0, 1.0);
        m_leds[QStringLiteral("zLed")] = clampVal(lastZ / 10.0 + 0.5, 0.0, 1.0);
        m_leds[QStringLiteral("lobeLed")] = m_x >= 0.0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_x = kInitX;
        m_y = kInitY;
        m_z = kInitZ;
        m_lastReset = false;
    }

private:
    double m_x = kInitX;
    double m_y = kInitY;
    double m_z = kInitZ;
    bool m_lastReset = false;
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
        def.hp = 4;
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
            makeKnob(QStringLiteral("threshold"), QStringLiteral("Thresh"), 0.0, 1.0, 0.1),
            makeKnob(QStringLiteral("gain"), QStringLiteral("Gain"), 0.0, 1.0, 0.5),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("slope"), QStringLiteral("Slope"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Fast"), QStringLiteral("Slow")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("env"), QStringLiteral("Env"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("inv"), QStringLiteral("Inv"), SignalType::Cv, false, 0.0, 10.0),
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

    // FUNC
    {
        UiContract ui;
        ui.leds = {QStringLiteral("level")};
        ui.knobs = {
            makeKnob(QStringLiteral("rise"), QStringLiteral("Rise"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("fall"), QStringLiteral("Fall"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("curve"), QStringLiteral("Curve"), 0.0, 1.0, 0.5),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("cycle"), QStringLiteral("Cycle"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Off"), QStringLiteral("On")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("in"), QStringLiteral("In"), SignalType::Cv, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("riseCV"), QStringLiteral("R CV"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("fallCV"), QStringLiteral("F CV"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cycleCV"), QStringLiteral("Cyc"), SignalType::Gate, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("inv"), QStringLiteral("Inv"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("eor"), QStringLiteral("EOR"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("eoc"), QStringLiteral("EOC"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("func");
        def.name = QStringLiteral("FUNC");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<FuncModule>(ui, sr, bs); };
        out.append(def);
    }

    // Chaos
    {
        UiContract ui;
        ui.leds = {QStringLiteral("xLed"), QStringLiteral("yLed"), QStringLiteral("zLed"), QStringLiteral("lobeLed")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("character"), QStringLiteral("Char"), 0.0, 1.0, 1.0 / 3.0),
            makeKnob(QStringLiteral("depth"), QStringLiteral("Depth"), 0.0, 1.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("rateCV"), QStringLiteral("Rate"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("characterCV"), QStringLiteral("Char"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Reset"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("x"), QStringLiteral("X"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("y"), QStringLiteral("Y"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("z"), QStringLiteral("Z"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("lobe"), QStringLiteral("Lobe"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("chaos");
        def.name = QStringLiteral("Chaos");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ChaosModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
