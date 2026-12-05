#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// CLK - Voltage-Controlled Master Clock Generator (0.1 Hz .. 10 kHz)
class ClkModule : public CoreModuleBase {
public:
    ClkModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("clk"), ui, false, sr, bs),
          m_maxPulseWidth(std::max(1, static_cast<int>(std::floor(0.01 * sr)))),
          m_ledHoldSamples(std::max(1, static_cast<int>(std::round(0.050 * sr)))) {}

    void process() override {
        double baseRate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        bool pauseButton = param(QStringLiteral("pause")) >= 0.5;
        const float *rateCV = m_inputs[QStringLiteral("rateCV")].data();
        const float *pauseIn = m_inputs[QStringLiteral("pause")].data();
        float *clockOut = m_outputs[QStringLiteral("clock")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            bool isPaused = pauseButton || (std::isfinite(pauseIn[i]) && pauseIn[i] > 2.0f);
            if (!isPaused) {
                double cvMod = std::isfinite(rateCV[i]) ? clampVal(rateCV[i], 0.0, 10.0) / 10.0 : 0.0;
                double effectiveRate = clampVal(baseRate + cvMod, 0.0, 1.0);
                double freq = 0.1 * std::pow(100000.0, effectiveRate);
                m_phase += freq / m_sampleRate;
                if (m_phase >= 1.0) {
                    m_phase -= std::floor(m_phase);
                    double period = m_sampleRate / freq;
                    int dynamicPulse = std::max(1, static_cast<int>(std::floor(period * 0.25)));
                    m_pulseSamples = std::min(m_maxPulseWidth, dynamicPulse);
                    m_ledSamples = m_ledHoldSamples;
                }
            } else {
                m_pulseSamples = 0;
            }
            clockOut[i] = m_pulseSamples > 0 ? 10.0f : 0.0f;
            if (m_pulseSamples > 0)
                --m_pulseSamples;
            if (m_ledSamples > 0)
                --m_ledSamples;
        }
        m_leds[QStringLiteral("clock")] = m_ledSamples > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_pulseSamples = 0;
        m_ledSamples = 0;
    }

private:
    int m_maxPulseWidth;
    int m_ledHoldSamples;
    double m_phase = 0.0;
    int m_pulseSamples = 0;
    int m_ledSamples = 0;
};

// SEQ - 8 Step Analog Sequencer
class SeqModule : public CoreModuleBase {
public:
    SeqModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("seq"), ui, false, sr, bs),
          m_pRange(bindParam(QStringLiteral("range"))),
          m_pLength(bindParam(QStringLiteral("length"))),
          m_pDirection(bindParam(QStringLiteral("direction"))),
          m_inClock(bindInput(QStringLiteral("clock"))),
          m_inReset(bindInput(QStringLiteral("reset"))),
          m_outCv(bindOutput(QStringLiteral("cv"))),
          m_outGate(bindOutput(QStringLiteral("gate"))) {
        for (int s = 0; s < 8; ++s) {
            m_pSteps[static_cast<size_t>(s)] = bindParam(QStringLiteral("step%1").arg(s + 1));
            m_pGates[static_cast<size_t>(s)] = bindParam(QStringLiteral("gate%1").arg(s + 1));
            m_ledSteps[static_cast<size_t>(s)] = bindLed(QStringLiteral("step%1").arg(s + 1));
        }
        *m_ledSteps[0] = 1.0;
    }

    void process() override {
        static constexpr std::array<double, 3> kRanges{1.0, 2.0, 4.0};
        const int rangeIdx = static_cast<int>(clampVal(std::round(*m_pRange), 0.0, 2.0));
        const double rangeMult = kRanges[static_cast<size_t>(rangeIdx)];
        const int seqLength = static_cast<int>(clampVal(std::round(*m_pLength), 1.0, 8.0));
        const int dir = static_cast<int>(clampVal(std::round(*m_pDirection), 0.0, 7.0));

        std::array<double, 8> stepVals{};
        std::array<bool, 8> gateVals{};
        for (int s = 0; s < 8; ++s) {
            stepVals[static_cast<size_t>(s)] = clampVal(*m_pSteps[static_cast<size_t>(s)], 0.0, 1.0);
            gateVals[static_cast<size_t>(s)] = *m_pGates[static_cast<size_t>(s)] >= 0.5;
        }

        if (m_currentStep >= seqLength) {
            m_currentStep = seqLength - 1;
            m_playsOnStep = 1;
        }
        if (dir != m_lastDirection) {
            m_playsOnStep = 1;
            m_pendulumDir = m_currentStep >= seqLength - 1 ? -1 : 1;
            m_lastDirection = dir;
        }

        const float *clockIn = m_inClock;
        const float *resetIn = m_inReset;
        float *cvOut = m_outCv;
        float *gateOut = m_outGate;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool resetActive = std::isfinite(resetIn[i]) && resetIn[i] >= 3.0f;
            if (resetActive && !m_lastReset) {
                m_currentStep = 0;
                m_pendulumDir = 1;
                m_playsOnStep = 1;
            }
            m_lastReset = resetActive;

            const bool clockActive = std::isfinite(clockIn[i]) && clockIn[i] >= 3.0f;
            if (!resetActive && clockActive && !m_lastClock)
                advanceStep(seqLength, dir);
            m_lastClock = clockActive;

            cvOut[i] = static_cast<float>(stepVals[static_cast<size_t>(m_currentStep)] * rangeMult);
            gateOut[i] = (clockActive && gateVals[static_cast<size_t>(m_currentStep)]) ? 10.0f : 0.0f;
        }

        for (int s = 0; s < 8; ++s)
            *m_ledSteps[static_cast<size_t>(s)] = (s == m_currentStep) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_currentStep = 0;
        m_lastClock = false;
        m_lastReset = false;
        m_pendulumDir = 1;
        m_playsOnStep = 1;
        m_lastDirection = -1;
        *m_ledSteps[0] = 1.0;
    }

private:
    void advanceStep(int seqLength, int dir) {
        if (seqLength <= 1) {
            m_currentStep = 0;
            m_playsOnStep = 1;
            return;
        }
        int repeats = 1;
        if (dir == 2 || dir == 3)
            repeats = 2;
        else if (dir == 4)
            repeats = (m_currentStep == 0 || m_currentStep == seqLength - 1) ? 2 : 1;
        else if (dir == 5)
            repeats = (m_currentStep == 0 || m_currentStep == seqLength - 1) ? 4 : 2;

        if (m_playsOnStep < repeats) {
            ++m_playsOnStep;
            return;
        }
        m_playsOnStep = 1;

        switch (dir) {
        case 0:
        case 2:
            m_currentStep = (m_currentStep + 1) % seqLength;
            break;
        case 1:
        case 3:
            m_currentStep = (m_currentStep - 1 + seqLength) % seqLength;
            break;
        case 4:
        case 5:
            m_currentStep += m_pendulumDir;
            if (m_currentStep >= seqLength - 1) {
                m_currentStep = seqLength - 1;
                m_pendulumDir = -1;
            } else if (m_currentStep <= 0) {
                m_currentStep = 0;
                m_pendulumDir = 1;
            }
            break;
        case 6:
            m_currentStep += m_pendulumDir;
            if (m_currentStep >= seqLength) {
                m_currentStep = std::max(0, seqLength - 2);
                m_pendulumDir = -1;
            } else if (m_currentStep < 0) {
                m_currentStep = std::min(seqLength - 1, 1);
                m_pendulumDir = 1;
            }
            break;
        case 7:
        default:
            m_currentStep = static_cast<int>(m_rng.bounded(static_cast<uint32_t>(seqLength)));
            break;
        }
    }

    int m_currentStep = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
    int m_pendulumDir = 1;
    int m_playsOnStep = 1;
    int m_lastDirection = -1;
    Pcg32 m_rng{17};
    const double *m_pRange = nullptr;
    const double *m_pLength = nullptr;
    const double *m_pDirection = nullptr;
    std::array<const double *, 8> m_pSteps{};
    std::array<const double *, 8> m_pGates{};
    const float *m_inClock = nullptr;
    const float *m_inReset = nullptr;
    float *m_outCv = nullptr;
    float *m_outGate = nullptr;
    std::array<double *, 8> m_ledSteps{};
};

// ---------------------------------------------------------------------------
// DIV - Dual Clock Divider / Multiplier (/8 .. x8)
// ---------------------------------------------------------------------------
class DivModule : public CoreModuleBase {
public:
    DivModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("div"), ui, false, sr, bs),
          m_pulseWidth(std::max(1, static_cast<int>(std::lround(sr * 0.001)))),
          m_ledHold(std::max(1, static_cast<int>(std::lround(sr * 0.05)))) {}

    void process() override {
        static constexpr std::array<double, 17> kRatios = {
            1.0 / 16.0, 1.0 / 8.0, 1.0 / 7.0, 1.0 / 6.0, 1.0 / 5.0, 1.0 / 4.0, 1.0 / 3.0, 1.0 / 2.0,
            1.0,
            2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 16.0
        };
        const double r1Knob = clampVal(param(QStringLiteral("rate1")), 0.0, 1.0);
        const double r2Knob = clampVal(param(QStringLiteral("rate2")), 0.0, 1.0);
        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *cv1 = m_inputs[QStringLiteral("rate1CV")].data();
        const float *cv2 = m_inputs[QStringLiteral("rate2CV")].data();
        float *out1 = m_outputs[QStringLiteral("out1")].data();
        float *out2 = m_outputs[QStringLiteral("out2")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double clkVal = finiteOr(clk[i]);
            const bool high = clkVal > 2.5;
            const bool rising = high && !m_lastClk;
            if (high)
                m_inputPulseHeight = clampVal(clkVal, 0.0, 10.0);

            if (rising) {
                if (m_samplesSinceClock > 0) {
                    m_clockPeriod = static_cast<double>(m_samplesSinceClock);
                    m_hasSeenClock = true;
                }
                ++m_divCount[0];
                ++m_divCount[1];
                m_samplesSinceClock = 0;
            }
            m_lastClk = high;

            const double norm[2] = {
                clampVal(r1Knob + clampVal(finiteOr(cv1[i]), 0.0, 5.0) / 5.0, 0.0, 1.0),
                clampVal(r2Knob + clampVal(finiteOr(cv2[i]), 0.0, 5.0) / 5.0, 0.0, 1.0)
            };
            float *outs[2] = {out1, out2};

            for (int ch = 0; ch < 2; ++ch) {
                const int idx = static_cast<int>(std::lround(norm[ch] * 16.0));
                const double ratio = kRatios[static_cast<size_t>(std::clamp(idx, 0, 16))];
                if (ratio < 1.0) {
                    const int divisor = std::max(1, static_cast<int>(std::lround(1.0 / ratio)));
                    if (rising && (m_divCount[ch] % divisor == 0)) {
                        m_pulseLeft[ch] = m_pulseWidth;
                        m_ledLeft[ch] = m_ledHold;
                    }
                } else if (ratio > 1.0 && m_hasSeenClock && m_samplesSinceClock <= static_cast<int>(m_clockPeriod)) {
                    const int mult = std::max(1, static_cast<int>(std::lround(ratio)));
                    const int interval = std::max(1, static_cast<int>(std::lround(m_clockPeriod / static_cast<double>(mult))));
                    if (m_samplesSinceClock % interval == 0) {
                        m_pulseLeft[ch] = m_pulseWidth;
                        m_ledLeft[ch] = m_ledHold;
                    }
                } else if (rising) {
                    m_pulseLeft[ch] = m_pulseWidth;
                    m_ledLeft[ch] = m_ledHold;
                }

                outs[ch][i] = m_pulseLeft[ch] > 0 ? static_cast<float>(m_inputPulseHeight) : 0.0f;
                if (m_pulseLeft[ch] > 0) --m_pulseLeft[ch];
                if (m_ledLeft[ch] > 0) --m_ledLeft[ch];
            }
            ++m_samplesSinceClock;
        }

        m_leds[QStringLiteral("ch1")] = m_ledLeft[0] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("ch2")] = m_ledLeft[1] > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_lastClk = false;
        m_hasSeenClock = false;
        m_samplesSinceClock = 0;
        m_clockPeriod = static_cast<double>(m_sampleRate);
        m_inputPulseHeight = 10.0;
        m_divCount.fill(0);
        m_pulseLeft.fill(0);
        m_ledLeft.fill(0);
    }

private:
    int m_pulseWidth;
    int m_ledHold;
    bool m_lastClk = false;
    bool m_hasSeenClock = false;
    int m_samplesSinceClock = 0;
    double m_clockPeriod = 48000.0;
    double m_inputPulseHeight = 10.0;
    std::array<int, 2> m_divCount{};
    std::array<int, 2> m_pulseLeft{};
    std::array<int, 2> m_ledLeft{};
};

// ---------------------------------------------------------------------------
// SWING - Clock Swing & Humanizer Processor (64-Slot Queue + 4 Groove Templates)
// ---------------------------------------------------------------------------
class SwingModule : public CoreModuleBase {
public:
    static constexpr int kMaxQueue = 64;

    SwingModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("swing"), ui, false, sr, bs),
          m_minPulse(std::max(1, static_cast<int>(std::lround(0.005 * sr)))),
          m_safetyGap(std::max(1, static_cast<int>(std::lround(0.001 * sr)))),
          m_maxHumanSamples(static_cast<double>(sr) * 0.030) {}

    void process() override {
        static const std::vector<double> kTemplates[4] = {
            {0.0, 1.0},
            {0.0, 1.33},
            {0.0, 1.0, 0.15, 0.70, 0.0, 0.90, 0.10, 0.60},
            {0.20, 0.85, 0.0, 0.65, 0.10, 1.0, 0.0, 0.55},
        };

        const double swingKnob = clampVal(param(QStringLiteral("swing")), 0.0, 1.0);
        const double humanKnob = clampVal(param(QStringLiteral("human")), 0.0, 1.0);
        const double widthKnob = clampVal(param(QStringLiteral("width")), 0.0, 1.0);
        const int tmpl = static_cast<int>(clampVal(std::round(param(QStringLiteral("template"))), 0.0, 3.0));
        const auto &weights = kTemplates[tmpl];

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *swCv = m_inputs[QStringLiteral("swingCV")].data();
        const float *hmCv = m_inputs[QStringLiteral("humanCV")].data();
        float *outSwg = m_outputs[QStringLiteral("swung")].data();
        float *outStr = m_outputs[QStringLiteral("straight")].data();

        auto nextRand = [this]() -> double {
            m_lcg = m_lcg * 1664525u + 1013904223u;
            return static_cast<double>(m_lcg) / 4294967296.0;
        };

        for (int i = 0; i < m_blockSize; ++i) {
            ++m_sinceClock;
            const bool rHigh = std::isfinite(rst[i]) && rst[i] > 2.5f;
            const bool rEdge = rHigh && !m_lastReset;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            const bool cEdge = cHigh && !m_lastClock;
            m_lastClock = cHigh;

            if (rEdge) {
                m_step = 0;
                m_qCount = 0;
                m_swgLeft = 0;
                m_strLeft = 0;
                m_lcg = 0x5eed1234u;
                outStr[i] = 0.0f;
                outSwg[i] = 0.0f;
                continue;
            }

            const int maxPulse = std::max(m_minPulse, static_cast<int>(std::floor(0.5 * m_period)));
            const int pulseSamples = static_cast<int>(std::lround(linearInterpolate(m_minPulse, maxPulse, widthKnob)));

            if (cEdge) {
                if (m_seenClock && m_sinceClock > 8)
                    m_period = static_cast<double>(m_sinceClock);
                m_sinceClock = 0;
                m_seenClock = true;
                m_strLeft = pulseSamples;

                const double sw = clampVal(swingKnob + clampVal(finiteOr(swCv[i]), 0.0, 5.0) / 5.0, 0.0, 1.0);
                const double hm = clampVal(humanKnob + clampVal(finiteOr(hmCv[i]), 0.0, 5.0) / 5.0, 0.0, 1.0);
                const double weight = weights[static_cast<size_t>(m_step % static_cast<int>(weights.size()))];
                const double tmplDelay = std::min(sw * 0.5 * m_period * weight, 0.5 * m_period);
                const double humanRange = hm * std::min(m_period * 0.10, m_maxHumanSamples);
                const double humanDelay = humanRange + (nextRand() * 2.0 - 1.0) * humanRange;
                const double maxDelay = std::max(0.0, m_period - static_cast<double>(pulseSamples + m_safetyGap));
                const int delaySamples = static_cast<int>(std::lround(clampVal(tmplDelay + humanDelay, 0.0, maxDelay)));

                if (delaySamples <= 0) {
                    m_swgLeft = pulseSamples;
                } else if (m_qCount < kMaxQueue) {
                    m_queue[static_cast<size_t>(m_qCount++)] = {delaySamples, pulseSamples};
                }
                ++m_step;
            }

            int writeIdx = 0;
            for (int q = 0; q < m_qCount; ++q) {
                auto &ev = m_queue[static_cast<size_t>(q)];
                if (--ev.delay <= 0) {
                    m_swgLeft = std::max(m_swgLeft, ev.width);
                } else {
                    m_queue[static_cast<size_t>(writeIdx++)] = ev;
                }
            }
            m_qCount = writeIdx;

            outStr[i] = m_strLeft > 0 ? 10.0f : 0.0f;
            outSwg[i] = m_swgLeft > 0 ? 10.0f : 0.0f;
            if (m_strLeft > 0) --m_strLeft;
            if (m_swgLeft > 0) --m_swgLeft;
        }

        m_leds[QStringLiteral("in")] = m_strLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("out")] = m_swgLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_qCount = 0;
        m_lcg = 0x5eed1234u;
        m_lastClock = false;
        m_lastReset = false;
        m_seenClock = false;
        m_sinceClock = 0;
        m_period = m_sampleRate * 0.25;
        m_swgLeft = 0;
        m_strLeft = 0;
    }

private:
    struct PendingPulse {
        int delay = 0;
        int width = 0;
    };
    int m_minPulse;
    int m_safetyGap;
    double m_maxHumanSamples;
    std::array<PendingPulse, kMaxQueue> m_queue{};
    int m_qCount = 0;
    uint32_t m_lcg = 0x5eed1234u;
    int m_step = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_seenClock = false;
    int m_sinceClock = 0;
    double m_period = 12000.0;
    int m_swgLeft = 0;
    int m_strLeft = 0;
};

// ---------------------------------------------------------------------------
// BURST - Programmable Trigger Burst Generator (Exact Window + Curve + Prob)
// ---------------------------------------------------------------------------
class BurstModule : public CoreModuleBase {
public:
    BurstModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("burst"), ui, false, sr, bs),
          m_rng(8080),
          m_pulseWidth(std::max(1, static_cast<int>(std::lround(sr * 0.01)))) {}

    void process() override {
        const double tempoBpm = clampVal(param(QStringLiteral("tempo")), 20.0, 300.0);
        const double qtyKnob = clampVal(param(QStringLiteral("quantity")), 1.0, 32.0);
        const double qtyCvAmt = clampVal(param(QStringLiteral("quantityCvAmount")), 0.0, 1.0);
        const double distKnob = clampVal(param(QStringLiteral("distribution")), -1.0, 1.0);
        const double timeFactor = clampVal(std::round(param(QStringLiteral("timeFactor"))), -8.0, 8.0);
        const double probKnob = clampVal(param(QStringLiteral("probability")), 0.0, 1.0);
        const bool cycle = param(QStringLiteral("cycle")) >= 0.5;
        const bool includeFirst = param(QStringLiteral("includeFirstPulse")) >= 0.5;
        const bool retrig = param(QStringLiteral("retrigger")) >= 0.5;

        const float *trig = m_inputs[QStringLiteral("trig")].data();
        const float *ping = m_inputs[QStringLiteral("ping")].data();
        const float *qtyCv = m_inputs[QStringLiteral("quantityCv")].data();
        const float *distCv = m_inputs[QStringLiteral("distributionCv")].data();
        const float *timeCv = m_inputs[QStringLiteral("timeCv")].data();
        const float *probCv = m_inputs[QStringLiteral("probabilityCv")].data();

        float *out = m_outputs[QStringLiteral("out")].data();
        float *tempoOut = m_outputs[QStringLiteral("tempo")].data();
        float *eocOut = m_outputs[QStringLiteral("eoc")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double defaultPeriod = (60.0 / tempoBpm) * sr;
        if (std::abs(tempoBpm - m_lastTempoBpm) > 1e-4) {
            m_lastTempoBpm = tempoBpm;
            if (!m_hasPing)
                m_nextTempoSample = m_sampleCursor + static_cast<int64_t>(std::llround(defaultPeriod));
        }

        for (int i = 0; i < m_blockSize; ++i) {
            ++m_pingElapsed;
            const bool pHigh = std::isfinite(ping[i]) && ping[i] > 2.5f;
            if (pHigh && !m_lastPing) {
                if (m_hasPing && m_pingElapsed > 20)
                    m_pingPeriod = static_cast<double>(m_pingElapsed);
                m_pingElapsed = 0;
                m_hasPing = true;
                m_tempoLeft = m_pulseWidth;
                m_nextTempoSample = m_sampleCursor + static_cast<int64_t>(std::llround(m_pingPeriod));
            }
            m_lastPing = pHigh;

            const double baseWindow = m_hasPing ? m_pingPeriod : defaultPeriod;
            if (m_sampleCursor >= m_nextTempoSample) {
                m_tempoLeft = m_pulseWidth;
                m_nextTempoSample = m_sampleCursor + std::max<int64_t>(10, static_cast<int64_t>(std::llround(baseWindow)));
            }

            const bool tHigh = std::isfinite(trig[i]) && trig[i] > 2.5f;
            const bool tRise = tHigh && !m_lastTrig;
            m_lastTrig = tHigh;

            auto scheduleBurst = [&](int sampleIdx) {
                const int qty = static_cast<int>(clampVal(
                    std::round(qtyKnob + clampVal(finiteOr(qtyCv[sampleIdx]), -5.0, 5.0) * qtyCvAmt * (16.0 / 5.0)),
                    1.0, 32.0));
                const int tfStep = static_cast<int>(clampVal(
                    std::round(timeFactor + clampVal(finiteOr(timeCv[sampleIdx]), -5.0, 5.0) * (8.0 / 5.0)),
                    -8.0, 8.0));
                const double timeRatio = tfStep < 0 ? (1.0 / std::abs(tfStep)) : std::max(1.0, static_cast<double>(tfStep));
                const int64_t winSamples = std::max<int64_t>(1, static_cast<int64_t>(std::llround(baseWindow * timeRatio)));
                const double dist = clampVal(distKnob + clampVal(finiteOr(distCv[sampleIdx]), -5.0, 5.0) / 5.0, -1.0, 1.0);
                const double prob = clampVal(probKnob + clampVal(finiteOr(probCv[sampleIdx]), -5.0, 5.0) / 5.0, 0.0, 1.0);

                // Probability evaluated ONCE per burst (EOC still fires at window end)
                const bool fireBurst = (prob >= 1.0) || (prob > 0.0 && m_rng.nextUnit() <= prob);
                m_burstCount = 0;
                m_burstIdx = 0;
                if (fireBurst) {
                    const double curve = 1.0 + std::abs(dist) * 4.0;
                    for (int p = 0; p < qty; ++p) {
                        double t = 0.0;
                        if (includeFirst)
                            t = (qty <= 1) ? 0.0 : (static_cast<double>(p) / static_cast<double>(qty - 1));
                        else
                            t = static_cast<double>(p + 1) / static_cast<double>(qty);
                        double warped = t;
                        if (dist > 0.0)
                            warped = std::pow(t, curve);
                        else if (dist < 0.0)
                            warped = 1.0 - std::pow(1.0 - t, curve);
                        const int64_t off = static_cast<int64_t>(std::llround(warped * static_cast<double>(winSamples)));
                        m_burstTimes[static_cast<size_t>(m_burstCount++)] = m_sampleCursor + off;
                    }
                }
                m_windowEndSample = m_sampleCursor + winSamples;
                m_active = true;
                m_hasTriggered = true;
            };

            if (tRise && (!m_active || retrig))
                scheduleBurst(i);

            if (m_active) {
                while (m_burstIdx < m_burstCount && m_burstTimes[static_cast<size_t>(m_burstIdx)] <= m_sampleCursor) {
                    int width = m_pulseWidth;
                    if (m_burstIdx + 1 < m_burstCount) {
                        const int64_t gap = m_burstTimes[static_cast<size_t>(m_burstIdx + 1)] - m_burstTimes[static_cast<size_t>(m_burstIdx)];
                        if (gap > 1)
                            width = std::min(width, static_cast<int>(gap - 1));
                    }
                    m_outLeft = std::max(m_outLeft, std::max(1, width));
                    ++m_burstIdx;
                }
                if (m_sampleCursor >= m_windowEndSample) {
                    m_eocLeft = m_pulseWidth;
                    m_active = false;
                    if (cycle && m_hasTriggered)
                        scheduleBurst(i);
                }
            }

            out[i] = m_outLeft > 0 ? 10.0f : 0.0f;
            tempoOut[i] = m_tempoLeft > 0 ? 10.0f : 0.0f;
            eocOut[i] = m_eocLeft > 0 ? 10.0f : 0.0f;
            if (m_outLeft > 0) --m_outLeft;
            if (m_tempoLeft > 0) --m_tempoLeft;
            if (m_eocLeft > 0) --m_eocLeft;
            ++m_sampleCursor;
        }

        m_leds[QStringLiteral("active")] = m_active ? 1.0 : 0.0;
        m_leds[QStringLiteral("out")] = m_outLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("tempo")] = m_tempoLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("eoc")] = m_eocLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_active = false;
        m_hasTriggered = false;
        m_burstCount = 0;
        m_burstIdx = 0;
        m_sampleCursor = 0;
        m_windowEndSample = 0;
        m_nextTempoSample = 0;
        m_outLeft = 0;
        m_tempoLeft = 0;
        m_eocLeft = 0;
        m_lastTrig = false;
        m_lastPing = false;
        m_hasPing = false;
        m_pingElapsed = 0;
    }

private:
    Pcg32 m_rng;
    int m_pulseWidth;
    std::array<int64_t, 32> m_burstTimes{};
    int m_burstCount = 0;
    int m_burstIdx = 0;
    int64_t m_sampleCursor = 0;
    int64_t m_windowEndSample = 0;
    int64_t m_nextTempoSample = 0;
    double m_lastTempoBpm = -1.0;
    bool m_active = false;
    bool m_hasTriggered = false;
    int m_outLeft = 0;
    int m_tempoLeft = 0;
    int m_eocLeft = 0;
    bool m_lastTrig = false;
    bool m_lastPing = false;
    bool m_hasPing = false;
    int m_pingElapsed = 0;
    double m_pingPeriod = 24000.0;
};

// ---------------------------------------------------------------------------
// GATE DELAY - Dual Trigger Delay & Gate Length Stretcher (0 or 2ms..10s exp)
// ---------------------------------------------------------------------------
class GateDelayModule : public CoreModuleBase {
public:
    GateDelayModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("gate-delay"), ui, false, sr, bs) {}

    static int timeToSamples(double norm, double sr) {
        const double n = clampVal(norm, 0.0, 1.0);
        if (n <= 0.0)
            return 0;
        return std::max(1, static_cast<int>(std::lround(0.002 * std::pow(5000.0, n) * sr)));
    }

    void process() override {
        const double sr = static_cast<double>(m_sampleRate);
        const int dlySamples[2] = {
            timeToSamples(param(QStringLiteral("delay1")), sr),
            timeToSamples(param(QStringLiteral("delay2")), sr),
        };
        const int lenSamples[2] = {
            timeToSamples(param(QStringLiteral("length1")), sr),
            timeToSamples(param(QStringLiteral("length2")), sr),
        };

        const float *ins[2] = {
            m_inputs[QStringLiteral("trig1")].data(),
            m_inputs[QStringLiteral("trig2")].data(),
        };
        float *outs[2] = {
            m_outputs[QStringLiteral("gate1")].data(),
            m_outputs[QStringLiteral("gate2")].data(),
        };

        for (int i = 0; i < m_blockSize; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                const bool high = std::isfinite(ins[ch][i]) && ins[ch][i] >= 1.0f;
                const bool rising = high && !m_lastTrig[ch];
                m_lastTrig[ch] = high;

                if (rising) {
                    if (dlySamples[ch] <= 0)
                        m_gateLeft[ch] = lenSamples[ch];
                    else
                        m_delayLeft[ch] = dlySamples[ch];
                } else if (m_delayLeft[ch] > 0) {
                    if (--m_delayLeft[ch] == 0)
                        m_gateLeft[ch] = lenSamples[ch];
                }
                outs[ch][i] = m_gateLeft[ch] > 0 ? 10.0f : 0.0f;
                if (m_gateLeft[ch] > 0)
                    --m_gateLeft[ch];
            }
        }

        m_leds[QStringLiteral("gate1")] = m_gateLeft[0] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("gate2")] = m_gateLeft[1] > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_lastTrig.fill(false);
        m_delayLeft.fill(0);
        m_gateLeft.fill(0);
    }

private:
    std::array<bool, 2> m_lastTrig{};
    std::array<int, 2> m_delayLeft{};
    std::array<int, 2> m_gateLeft{};
};

// ---------------------------------------------------------------------------
// CASCADE - 4-Lane Nested Cascading Trigger Density Sequencer
// ---------------------------------------------------------------------------
class CascadeModule : public CoreModuleBase {
public:
    CascadeModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("cascade"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))) {}

    void process() override {
        const double fillKnob = clampVal(param(QStringLiteral("fill")), 0.0, 16.0);
        const int reqRotate = static_cast<int>(clampVal(std::round(param(QStringLiteral("rotate"))), 0.0, 15.0));
        const bool resetBtn = param(QStringLiteral("resetAction")) >= 0.5;
        if (resetBtn && !m_lastResetBtn) {
            m_pendingReset = true;
            m_laneLeft.fill(0);
        }
        m_lastResetBtn = resetBtn;
        if (!m_hydrated) {
            m_activeRotate = reqRotate;
            m_hydrated = true;
        }

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *fillCv = m_inputs[QStringLiteral("fillCV")].data();
        float *lanes[4] = {
            m_outputs[QStringLiteral("lane1")].data(),
            m_outputs[QStringLiteral("lane2")].data(),
            m_outputs[QStringLiteral("lane3")].data(),
            m_outputs[QStringLiteral("lane4")].data(),
        };

        // Rank of each step 0..15 in bit-reversed priority order
        static constexpr int kRank[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset) {
                m_pendingReset = true;
                m_laneLeft.fill(0);
            }
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            if (cHigh && !m_lastClock) {
                if (m_pendingReset) {
                    m_step = 0;
                    m_pendingReset = false;
                }
                if (m_step == 0)
                    m_activeRotate = reqRotate;
                const int fill = static_cast<int>(clampVal(
                    std::round(fillKnob + clampVal(finiteOr(fillCv[i]), -5.0, 5.0) * (8.0 / 5.0)),
                    0.0, 16.0));
                const int rankedStep = (m_step - m_activeRotate + 16) & 15;
                const int rank = kRank[rankedStep];
                // Nested cascading densities: Lane 1 ⊆ Lane 2 ⊆ Lane 3 ⊆ Lane 4
                for (int l = 0; l < 4; ++l) {
                    const int count = ((l + 1) * fill) / 4;
                    if (rank < count)
                        m_laneLeft[static_cast<size_t>(l)] = m_pulseWidth;
                }
                m_step = (m_step + 1) & 15;
            }
            m_lastClock = cHigh;

            for (int l = 0; l < 4; ++l) {
                lanes[l][i] = m_laneLeft[static_cast<size_t>(l)] > 0 ? 10.0f : 0.0f;
                if (m_laneLeft[static_cast<size_t>(l)] > 0)
                    --m_laneLeft[static_cast<size_t>(l)];
            }
        }

        m_leds[QStringLiteral("lane1")] = m_laneLeft[0] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("lane2")] = m_laneLeft[1] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("lane3")] = m_laneLeft[2] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("lane4")] = m_laneLeft[3] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("pending")] = (m_pendingReset || reqRotate != m_activeRotate) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_activeRotate = 0;
        m_hydrated = false;
        m_pendingReset = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastResetBtn = false;
        m_laneLeft.fill(0);
    }

private:
    int m_pulseWidth;
    int m_step = 0;
    int m_activeRotate = 0;
    bool m_hydrated = false;
    bool m_pendingReset = false;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_lastResetBtn = false;
    std::array<int, 4> m_laneLeft{};
};

} // namespace

void appendClockSeqModules(QList<ModuleDefinition> &out) {
    // CLK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("clock")};
        ui.knobs = {makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.3)};
        ui.switches = {makeSwitch(QStringLiteral("pause"), QStringLiteral("Pause"), 0.0, {0.0, 1.0},
                                  {QStringLiteral("Run"), QStringLiteral("Pause")})};
        ui.inputs = {
            makePort(QStringLiteral("rateCV"), QStringLiteral("Rate"), SignalType::Cv, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("pause"), QStringLiteral("Pause"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Out"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("clk");
        def.name = QStringLiteral("CLK");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("clock");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ClkModule>(ui, sr, bs); };
        out.append(def);
    }

    // SEQ
    {
        UiContract ui;
        for (int s = 1; s <= 8; ++s) {
            ui.leds.append(QStringLiteral("step%1").arg(s));
            ui.knobs.append(makeKnob(QStringLiteral("step%1").arg(s), QString::number(s), 0.0, 1.0, 0.0, 0.0, true));
            ui.buttons.append(makeButton(QStringLiteral("gate%1").arg(s), QStringLiteral("G%1").arg(s), 1.0, true));
        }
        ui.knobs.append(makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 1.0, 8.0, 8.0, 1.0, true));
        ui.knobs.append(makeKnob(QStringLiteral("range"), QStringLiteral("Rng"), 0.0, 2.0, 1.0, 1.0, true,
                                 {QStringLiteral("1V"), QStringLiteral("2V"), QStringLiteral("4V")}));
        ui.knobs.append(makeKnob(QStringLiteral("direction"), QStringLiteral("Dir"), 0.0, 7.0, 0.0, 1.0, true,
                                 {QStringLiteral("Up"), QStringLiteral("Down"), QStringLiteral("2xUp"),
                                  QStringLiteral("2xDn"), QStringLiteral("Pend1"), QStringLiteral("2xP1"),
                                  QStringLiteral("Pend2"), QStringLiteral("Rnd")}));
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("cv"), QStringLiteral("CV"), SignalType::Cv, false, 0.0, 4.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("seq");
        def.name = QStringLiteral("SEQ");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SeqModule>(ui, sr, bs); };
        out.append(def);
    }

    // DIV
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate1"), QStringLiteral("Rate1"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("rate2"), QStringLiteral("Rate2"), 0.0, 1.0, 0.5),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("In"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("rate1CV"), QStringLiteral("CV1"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("rate2CV"), QStringLiteral("CV2"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1"), QStringLiteral("Out1"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("out2"), QStringLiteral("Out2"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("div");
        def.name = QStringLiteral("DIV");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("clock");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<DivModule>(ui, sr, bs); };
        out.append(def);
    }

    // SWING
    {
        UiContract ui;
        ui.leds = {QStringLiteral("in"), QStringLiteral("out")};
        ui.knobs = {
            makeKnob(QStringLiteral("swing"), QStringLiteral("Swing"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("human"), QStringLiteral("Human"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("width"), QStringLiteral("Width"), 0.0, 1.0, 0.1, 0.0, true),
            makeKnob(QStringLiteral("template"), QStringLiteral("Tmpl"), 0.0, 3.0, 0.0, 1.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("swingCV"), QStringLiteral("SwCV"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("humanCV"), QStringLiteral("HmCV"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("swung"), QStringLiteral("Swg"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("straight"), QStringLiteral("Str"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("swing");
        def.name = QStringLiteral("SWING");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("clock");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SwingModule>(ui, sr, bs); };
        out.append(def);
    }

    // BURST
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active"), QStringLiteral("out"), QStringLiteral("tempo"), QStringLiteral("eoc")};
        ui.knobs = {
            makeKnob(QStringLiteral("tempo"), QStringLiteral("Tempo"), 20.0, 300.0, 120.0, 1.0, true),
            makeKnob(QStringLiteral("quantity"), QStringLiteral("Qty"), 1.0, 32.0, 4.0, 1.0, true),
            makeKnob(QStringLiteral("quantityCvAmount"), QStringLiteral("Q CV"), 0.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("distribution"), QStringLiteral("Dist"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("timeFactor"), QStringLiteral("Time"), -8.0, 8.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("probability"), QStringLiteral("Prob"), 0.0, 1.0, 1.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("cycle"), QStringLiteral("Cycle"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("includeFirstPulse"), QStringLiteral("First"), 1.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("retrigger"), QStringLiteral("Retrg"), 1.0, {0.0, 1.0}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("ping"), QStringLiteral("Ping"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("quantityCv"), QStringLiteral("Qty"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("distributionCv"), QStringLiteral("Dist"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("timeCv"), QStringLiteral("Time"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("probabilityCv"), QStringLiteral("Prob"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("tempo"), QStringLiteral("Tmpo"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("eoc"), QStringLiteral("EOC"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("burst");
        def.name = QStringLiteral("BURST");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("clock");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<BurstModule>(ui, sr, bs); };
        out.append(def);
    }

    // GATE DELAY
    {
        UiContract ui;
        ui.leds = {QStringLiteral("gate1"), QStringLiteral("gate2")};
        ui.knobs = {
            makeKnob(QStringLiteral("delay1"), QStringLiteral("Dly 1"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("length1"), QStringLiteral("Len 1"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("delay2"), QStringLiteral("Dly 2"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("length2"), QStringLiteral("Len 2"), 0.0, 1.0, 0.35, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("trig1"), QStringLiteral("In 1"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("trig2"), QStringLiteral("In 2"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("gate1"), QStringLiteral("Out 1"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("gate2"), QStringLiteral("Out 2"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("gate-delay");
        def.name = QStringLiteral("GATE DELAY");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("clock");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<GateDelayModule>(ui, sr, bs); };
        out.append(def);
    }

    // CASCADE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("lane1"), QStringLiteral("lane2"), QStringLiteral("lane3"),
                   QStringLiteral("lane4"), QStringLiteral("pending")};
        ui.knobs = {
            makeKnob(QStringLiteral("fill"), QStringLiteral("Fill"), 0.0, 16.0, 8.0, 1.0),
            makeKnob(QStringLiteral("rotate"), QStringLiteral("Rot"), 0.0, 15.0, 0.0, 1.0),
        };
        ui.buttons = {
            makeButton(QStringLiteral("resetAction"), QStringLiteral("Rst"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("fillCV"), QStringLiteral("Fill"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("lane1"), QStringLiteral("1"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("lane2"), QStringLiteral("2"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("lane3"), QStringLiteral("3"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("lane4"), QStringLiteral("4"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("cascade");
        def.name = QStringLiteral("CASCADE");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("clock");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<CascadeModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
