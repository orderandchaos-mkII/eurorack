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
        static constexpr std::array<double, 8> kRatios{1.0, 0.54, 0.29, 0.16, 0.087, 0.047, 0.026, 0.014};
        static constexpr double kMinBaseFreq = 1.0 / (1500.0 * 0.014);
        static constexpr double kMaxBaseFreq = 160.0;
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double cvAmt = clampVal(param(QStringLiteral("rateCvAmt")), -1.0, 1.0);
        const float *cvIn = m_inputs[QStringLiteral("rateCV")].data();

        std::array<float *, 8> outs{};
        for (int c = 0; c < 8; ++c)
            outs[static_cast<size_t>(c)] = m_outputs[QStringLiteral("out%1").arg(c + 1)].data();

        std::array<double, 8> lastVal{};
        for (int i = 0; i < m_blockSize; ++i) {
            const double rawRate = rate + (clampVal(finiteOr(cvIn[i]), -5.0, 5.0) / 5.0) * cvAmt;
            const bool stalled = rawRate < 0.0;
            const double effRate = clampVal(rawRate, 0.0, 1.0);
            const double baseHz = kMinBaseFreq * std::pow(kMaxBaseFreq / kMinBaseFreq, effRate);
            for (int c = 0; c < 8; ++c) {
                double &ph = m_phases[static_cast<size_t>(c)];
                if (!stalled)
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
// FUNC - Rise/Fall Function Generator (Maths-inspired)
// ---------------------------------------------------------------------------
class FuncModule : public CoreModuleBase {
public:
    FuncModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("func"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("in"))
            m_inConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("in"))
            m_inConnected = false;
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
        auto timeForParam = [](double p) {
            return expMap(clampVal(p, 0.0, 1.0), 0.001, 10.0);
        };
        auto shapeLevel = [curve](double x) {
            const double xc = clampVal(x, 0.0, 1.0);
            if (std::abs(curve - 0.5) < 1e-4)
                return xc;
            // curve < 0.5 -> logarithmic (fast start), curve > 0.5 -> exponential (slow start)
            const double power = curve < 0.5
                                     ? 1.0 / (1.0 + (0.5 - curve) * 6.0)
                                     : 1.0 + (curve - 0.5) * 6.0;
            return std::pow(xc, power);
        };

        for (int i = 0; i < m_blockSize; ++i) {
            const bool trigHigh = std::isfinite(trigBuf[i]) && trigBuf[i] >= 1.0f;
            const bool trigRise = trigHigh && !m_lastTrig;
            m_lastTrig = trigHigh;

            const bool cycling = cycleSwitch || (std::isfinite(cycleCv[i]) && cycleCv[i] >= 1.0f);
            const double riseSec = timeForParam(riseKnob + finiteOr(riseCv[i]) * 0.1);
            const double fallSec = timeForParam(fallKnob + finiteOr(fallCv[i]) * 0.1);
            const double riseStep = 1.0 / std::max(1.0, riseSec * sr);
            const double fallStep = 1.0 / std::max(1.0, fallSec * sr);

            if (m_inConnected) {
                const double target = clampVal(finiteOr(inBuf[i]) / 10.0, 0.0, 1.0);
                if (target > m_level) {
                    m_rising = true;
                    m_level = std::min(target, m_level + riseStep);
                } else if (target < m_level) {
                    m_rising = false;
                    m_level = std::max(target, m_level - fallStep);
                }
            } else {
                if (trigRise) {
                    m_rising = true;
                    m_active = true;
                } else if (cycling && !m_active && m_level <= 0.0) {
                    m_rising = true;
                    m_active = true;
                }

                if (m_active) {
                    if (m_rising) {
                        m_level += riseStep;
                        if (m_level >= 1.0) {
                            m_level = 1.0;
                            m_rising = false;
                        }
                    } else {
                        m_level -= fallStep;
                        if (m_level <= 0.0) {
                            m_level = 0.0;
                            if (cycling) {
                                m_rising = true;
                            } else {
                                m_active = false;
                            }
                        }
                    }
                }
            }

            const double shaped = shapeLevel(m_level);
            const double volts = shaped * 10.0;
            outBuf[i] = static_cast<float>(volts);
            invBuf[i] = static_cast<float>(10.0 - volts);
            eorBuf[i] = (!m_rising && (m_active || m_level > 0.0)) ? 10.0f : 0.0f;
            eocBuf[i] = (!m_active || (m_rising && m_level < 0.001)) ? 10.0f : 0.0f;
        }

        m_leds[QStringLiteral("level")] = clampVal(m_level, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_level = 0.0;
        m_rising = false;
        m_active = false;
        m_lastTrig = false;
    }

private:
    bool m_inConnected = false;
    double m_level = 0.0;
    bool m_rising = false;
    bool m_active = false;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// Chaos - 3D Strange Attractor Modulation Source (Lorenz / Rossler / Chua)
// ---------------------------------------------------------------------------
class ChaosModule : public CoreModuleBase {
public:
    ChaosModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("chaos"), ui, false, sr, bs) {}

    void process() override {
        const double rateKnob = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double charKnob = clampVal(param(QStringLiteral("character")), 0.0, 1.0);
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);

        const float *rateCv = m_inputs[QStringLiteral("rateCV")].data();
        const float *charCv = m_inputs[QStringLiteral("characterCV")].data();
        const float *resetBuf = m_inputs[QStringLiteral("reset")].data();

        float *outX = m_outputs[QStringLiteral("x")].data();
        float *outY = m_outputs[QStringLiteral("y")].data();
        float *outZ = m_outputs[QStringLiteral("z")].data();
        float *outLobe = m_outputs[QStringLiteral("lobe")].data();

        const double sr = static_cast<double>(m_sampleRate);
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rstHigh = std::isfinite(resetBuf[i]) && resetBuf[i] >= 1.0f;
            if (rstHigh && !m_lastReset) {
                m_x = 0.1;
                m_y = 0.0;
                m_z = 0.0;
            }
            m_lastReset = rstHigh;

            const double rNorm = clampVal(rateKnob + finiteOr(rateCv[i]) * 0.1, 0.0, 1.0);
            const double cNorm = clampVal(charKnob + finiteOr(charCv[i]) * 0.1, 0.0, 1.0);
            // Integration speed from glacial drift to audio-rate chaos
            const double speed = expMap(rNorm, 0.04, 45.0);
            const double dt = std::min(0.008, speed / sr);

            // Morph Lorenz parameters smoothly via character (rho 20..36, sigma 8..14, beta 2..3.4)
            const double sigma = 8.0 + cNorm * 6.0;
            const double rho = 22.0 + cNorm * 14.0;
            const double beta = 2.2 + cNorm * 1.2;

            // RK2 midpoint step keeps Lorenz numerically stable even at audio-rate speeds
            const double dx1 = sigma * (m_y - m_x);
            const double dy1 = m_x * (rho - m_z) - m_y;
            const double dz1 = m_x * m_y - beta * m_z;

            const double mx = m_x + 0.5 * dt * dx1;
            const double my = m_y + 0.5 * dt * dy1;
            const double mz = m_z + 0.5 * dt * dz1;

            m_x += dt * (sigma * (my - mx));
            m_y += dt * (mx * (rho - mz) - my);
            m_z += dt * (mx * my - beta * mz);

            if (!std::isfinite(m_x) || !std::isfinite(m_y) || !std::isfinite(m_z)
                || std::abs(m_x) > 100.0 || std::abs(m_y) > 100.0 || std::abs(m_z) > 120.0) {
                m_x = 0.1;
                m_y = 0.0;
                m_z = 0.0;
            }

            const double vx = clampVal((m_x / 20.0) * 5.0 * depth, -5.0, 5.0);
            const double vy = clampVal((m_y / 25.0) * 5.0 * depth, -5.0, 5.0);
            const double vz = clampVal(((m_z - 25.0) / 20.0) * 5.0 * depth, -5.0, 5.0);
            outX[i] = static_cast<float>(vx);
            outY[i] = static_cast<float>(vy);
            outZ[i] = static_cast<float>(vz);
            outLobe[i] = m_x >= 0.0 ? 10.0f : 0.0f;
        }

        m_leds[QStringLiteral("xLed")] = clampVal((m_x / 20.0) * 0.5 + 0.5, 0.0, 1.0);
        m_leds[QStringLiteral("yLed")] = clampVal((m_y / 25.0) * 0.5 + 0.5, 0.0, 1.0);
        m_leds[QStringLiteral("zLed")] = clampVal(m_z / 50.0, 0.0, 1.0);
        m_leds[QStringLiteral("lobeLed")] = m_x >= 0.0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_x = 0.1;
        m_y = 0.0;
        m_z = 0.0;
        m_lastReset = false;
    }

private:
    double m_x = 0.1;
    double m_y = 0.0;
    double m_z = 0.0;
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
