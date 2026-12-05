#include "core_modules.h"
#include "module_base.h"

namespace eurorack {

namespace {

// CLK - Voltage-Controlled Master Clock Generator (0.1 Hz .. 10 kHz)
class ClkModule : public CoreModuleBase {
public:
    ClkModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("clk"), ui, false, sr, bs),
          m_maxPulseWidth(std::max(1, static_cast<int>(std::floor(0.015 * sr)))),
          m_ledHoldSamples(std::max(1, static_cast<int>(std::floor(0.050 * sr)))) {}

    void process() override {
        double baseRate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        bool pauseButton = param(QStringLiteral("pause")) > 0.5;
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
        : CoreModuleBase(QStringLiteral("seq"), ui, false, sr, bs) {
        m_leds[QStringLiteral("step1")] = 1.0;
    }

    void process() override {
        static constexpr std::array<double, 3> kRanges{1.0, 2.0, 4.0};
        int rangeIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("range"))), 0.0, 2.0));
        double rangeMult = kRanges[static_cast<size_t>(rangeIdx)];
        int seqLength = static_cast<int>(clampVal(std::round(param(QStringLiteral("length"))), 1.0, 8.0));
        int dir = static_cast<int>(clampVal(std::round(param(QStringLiteral("direction"))), 0.0, 7.0));

        std::array<double, 8> stepVals{};
        std::array<bool, 8> gateVals{};
        for (int s = 0; s < 8; ++s) {
            stepVals[static_cast<size_t>(s)] = clampVal(param(QStringLiteral("step%1").arg(s + 1)), 0.0, 1.0);
            gateVals[static_cast<size_t>(s)] = param(QStringLiteral("gate%1").arg(s + 1)) >= 0.5;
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

        const float *clockIn = m_inputs[QStringLiteral("clock")].data();
        const float *resetIn = m_inputs[QStringLiteral("reset")].data();
        float *cvOut = m_outputs[QStringLiteral("cv")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            bool resetActive = std::isfinite(resetIn[i]) && resetIn[i] >= 3.0f;
            if (resetActive && !m_lastReset) {
                m_currentStep = 0;
                m_pendulumDir = 1;
                m_playsOnStep = 1;
            }
            m_lastReset = resetActive;

            bool clockActive = std::isfinite(clockIn[i]) && clockIn[i] >= 3.0f;
            if (!resetActive && clockActive && !m_lastClock)
                advanceStep(seqLength, dir);
            m_lastClock = clockActive;

            cvOut[i] = static_cast<float>(stepVals[static_cast<size_t>(m_currentStep)] * rangeMult);
            gateOut[i] = (clockActive && gateVals[static_cast<size_t>(m_currentStep)]) ? 10.0f : 0.0f;
        }

        for (int s = 1; s <= 8; ++s)
            m_leds[QStringLiteral("step%1").arg(s)] = (s - 1 == m_currentStep) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_currentStep = 0;
        m_lastClock = false;
        m_lastReset = false;
        m_pendulumDir = 1;
        m_playsOnStep = 1;
        m_lastDirection = -1;
        m_leds[QStringLiteral("step1")] = 1.0;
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
// SWING - Clock Swing & Humanizer Processor
// ---------------------------------------------------------------------------
class SwingModule : public CoreModuleBase {
public:
    SwingModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("swing"), ui, false, sr, bs),
          m_rng(5150) {}

    void process() override {
        const double swingKnob = clampVal(param(QStringLiteral("swing")), 0.0, 1.0);
        const double humanKnob = clampVal(param(QStringLiteral("human")), 0.0, 1.0);
        const double widthKnob = clampVal(param(QStringLiteral("width")), 0.0, 1.0);
        const int tmpl = static_cast<int>(clampVal(std::round(param(QStringLiteral("template"))), 0.0, 3.0));

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *swCv = m_inputs[QStringLiteral("swingCV")].data();
        const float *hmCv = m_inputs[QStringLiteral("humanCV")].data();
        float *outSwg = m_outputs[QStringLiteral("swung")].data();
        float *outStr = m_outputs[QStringLiteral("straight")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const int pulseSamples = std::max(4, static_cast<int>(expMap(widthKnob, 0.002, 0.08) * sr));

        for (int i = 0; i < m_blockSize; ++i) {
            ++m_sinceClock;
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_step = 0;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                if (m_seenClock && m_sinceClock > 8)
                    m_period = static_cast<double>(m_sinceClock);
                m_sinceClock = 0;
                m_seenClock = true;
                m_strLeft = pulseSamples;

                const double sw = clampVal(swingKnob + finiteOr(swCv[i]) / 5.0, 0.0, 1.0);
                const double hm = clampVal(humanKnob + finiteOr(hmCv[i]) / 5.0, 0.0, 1.0);
                // Template groove offsets on off-beats
                double swingFrac = 0.0;
                if (tmpl == 0)
                    swingFrac = (m_step % 2 == 1) ? (sw * 0.45) : 0.0;
                else if (tmpl == 1)
                    swingFrac = (m_step % 4 == 2) ? (sw * 0.4) : ((m_step % 2 == 1) ? sw * 0.2 : 0.0);
                else if (tmpl == 2)
                    swingFrac = (m_step % 3 == 2) ? (sw * 0.5) : 0.0;
                else
                    swingFrac = (m_step % 2 == 1) ? (sw * 0.33) : 0.0;

                const double jitter = m_rng.nextUnit() * hm * 0.12;
                const int delaySamples = static_cast<int>(std::round(m_period * clampVal(swingFrac + jitter, 0.0, 0.85)));
                if (delaySamples <= 0)
                    m_swgLeft = pulseSamples;
                else
                    m_pendingDelay = delaySamples;

                m_step = (m_step + 1) % 16;
            }
            m_lastClock = cHigh;

            if (m_pendingDelay > 0) {
                --m_pendingDelay;
                if (m_pendingDelay == 0)
                    m_swgLeft = pulseSamples;
            }

            outStr[i] = m_strLeft > 0 ? 10.0f : 0.0f;
            outSwg[i] = m_swgLeft > 0 ? 10.0f : 0.0f;
            if (m_strLeft > 0)
                --m_strLeft;
            if (m_swgLeft > 0)
                --m_swgLeft;
        }

        m_leds[QStringLiteral("in")] = m_strLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("out")] = m_swgLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_lastClock = false;
        m_lastReset = false;
        m_seenClock = false;
        m_sinceClock = 0;
        m_period = m_sampleRate * 0.25;
        m_pendingDelay = 0;
        m_swgLeft = 0;
        m_strLeft = 0;
    }

private:
    Pcg32 m_rng;
    int m_step = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_seenClock = false;
    int m_sinceClock = 0;
    double m_period = 12000.0;
    int m_pendingDelay = 0;
    int m_swgLeft = 0;
    int m_strLeft = 0;
};

// ---------------------------------------------------------------------------
// BURST - Programmable Trigger Burst Generator with Accelerando / Probability
// ---------------------------------------------------------------------------
class BurstModule : public CoreModuleBase {
public:
    BurstModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("burst"), ui, false, sr, bs),
          m_rng(8080),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.005))) {}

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

        for (int i = 0; i < m_blockSize; ++i) {
            ++m_pingElapsed;
            const bool pHigh = std::isfinite(ping[i]) && ping[i] >= 1.0f;
            if (pHigh && !m_lastPing) {
                if (m_hasPing && m_pingElapsed > 20)
                    m_pingPeriod = static_cast<double>(m_pingElapsed);
                m_pingElapsed = 0;
                m_hasPing = true;
            }
            m_lastPing = pHigh;

            const double basePeriod = m_hasPing ? m_pingPeriod : defaultPeriod;
            m_tempoPhase += 1.0 / std::max(10.0, basePeriod);
            if (m_tempoPhase >= 1.0) {
                m_tempoPhase -= 1.0;
                m_tempoLeft = m_pulseWidth;
            }

            const double tf = clampVal(std::round(timeFactor + finiteOr(timeCv[i]) * 1.5), -8.0, 8.0);
            const double mult = (tf >= 1.0) ? tf : (tf <= -1.0 ? 1.0 / std::abs(tf) : 1.0);
            const double burstStepPeriod = std::max(24.0, basePeriod / mult);

            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            const bool tRise = tHigh && !m_lastTrig;
            m_lastTrig = tHigh;

            auto startBurst = [&]() {
                const int qty = static_cast<int>(
                    clampVal(std::round(qtyKnob + finiteOr(qtyCv[i]) * 3.0 * qtyCvAmt), 1.0, 32.0));
                m_total = qty;
                m_emitted = 0;
                m_active = true;
                m_countdown = includeFirst ? 0.0 : burstStepPeriod;
            };

            if (tRise && (!m_active || retrig))
                startBurst();
            else if (cycle && !m_active)
                startBurst();

            if (m_active) {
                if (m_countdown <= 0.0) {
                    const double prob = clampVal(probKnob + finiteOr(probCv[i]) * 0.15, 0.0, 1.0);
                    if (m_rng.nextUnit() <= prob)
                        m_outLeft = m_pulseWidth;
                    ++m_emitted;
                    if (m_emitted >= m_total) {
                        m_active = false;
                        m_eocLeft = m_pulseWidth;
                    } else {
                        const double dist = clampVal(distKnob + finiteOr(distCv[i]) * 0.2, -1.0, 1.0);
                        const double frac = static_cast<double>(m_emitted) / std::max(1, m_total);
                        const double warp = std::pow(2.0, dist * (frac - 0.5) * 2.0);
                        m_countdown = std::max(16.0, burstStepPeriod * warp);
                    }
                } else {
                    m_countdown -= 1.0;
                }
            }

            out[i] = m_outLeft > 0 ? 10.0f : 0.0f;
            tempoOut[i] = m_tempoLeft > 0 ? 10.0f : 0.0f;
            eocOut[i] = m_eocLeft > 0 ? 10.0f : 0.0f;
            if (m_outLeft > 0)
                --m_outLeft;
            if (m_tempoLeft > 0)
                --m_tempoLeft;
            if (m_eocLeft > 0)
                --m_eocLeft;
        }

        m_leds[QStringLiteral("active")] = m_active ? 1.0 : 0.0;
        m_leds[QStringLiteral("out")] = m_outLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("tempo")] = m_tempoLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("eoc")] = m_eocLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_active = false;
        m_emitted = 0;
        m_total = 0;
        m_countdown = 0.0;
        m_outLeft = 0;
        m_tempoLeft = 0;
        m_eocLeft = 0;
        m_tempoPhase = 0.0;
        m_lastTrig = false;
        m_lastPing = false;
        m_hasPing = false;
        m_pingElapsed = 0;
    }

private:
    Pcg32 m_rng;
    int m_pulseWidth;
    bool m_active = false;
    int m_emitted = 0;
    int m_total = 0;
    double m_countdown = 0.0;
    int m_outLeft = 0;
    int m_tempoLeft = 0;
    int m_eocLeft = 0;
    double m_tempoPhase = 0.0;
    bool m_lastTrig = false;
    bool m_lastPing = false;
    bool m_hasPing = false;
    int m_pingElapsed = 0;
    double m_pingPeriod = 24000.0;
};

// ---------------------------------------------------------------------------
// GATE DELAY - Dual Trigger Delay & Gate Length Stretcher
// ---------------------------------------------------------------------------
class GateDelayModule : public CoreModuleBase {
public:
    GateDelayModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("gate-delay"), ui, false, sr, bs) {}

    void process() override {
        const double sr = static_cast<double>(m_sampleRate);
        const int dlySamples[2] = {
            static_cast<int>(clampVal(param(QStringLiteral("delay1")), 0.0, 1.0) * 2.0 * sr),
            static_cast<int>(clampVal(param(QStringLiteral("delay2")), 0.0, 1.0) * 2.0 * sr),
        };
        const int lenSamples[2] = {
            std::max(4, static_cast<int>(expMap(param(QStringLiteral("length1")), 0.003, 2.0) * sr)),
            std::max(4, static_cast<int>(expMap(param(QStringLiteral("length2")), 0.003, 2.0) * sr)),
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
                if (high && !m_lastTrig[ch]) {
                    if (dlySamples[ch] <= 0)
                        m_gateLeft[ch] = lenSamples[ch];
                    else
                        m_delayLeft[ch] = dlySamples[ch];
                }
                m_lastTrig[ch] = high;

                if (m_delayLeft[ch] > 0) {
                    --m_delayLeft[ch];
                    if (m_delayLeft[ch] == 0)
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
// CASCADE - 4-Lane Cascading Euclidean / Distributed Trigger Sequencer
// ---------------------------------------------------------------------------
class CascadeModule : public CoreModuleBase {
public:
    CascadeModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("cascade"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))) {}

    void process() override {
        const double fillKnob = clampVal(param(QStringLiteral("fill")), 0.0, 16.0);
        const int rotate = static_cast<int>(clampVal(std::round(param(QStringLiteral("rotate"))), 0.0, 15.0));
        const bool resetBtn = param(QStringLiteral("resetAction")) >= 0.5;
        if (resetBtn && !m_lastResetBtn)
            m_pendingReset = true;
        m_lastResetBtn = resetBtn;

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *fillCv = m_inputs[QStringLiteral("fillCV")].data();
        float *lanes[4] = {
            m_outputs[QStringLiteral("lane1")].data(),
            m_outputs[QStringLiteral("lane2")].data(),
            m_outputs[QStringLiteral("lane3")].data(),
            m_outputs[QStringLiteral("lane4")].data(),
        };

        // 16-step bit-reversed priority order distributes hits evenly across 4 lanes
        static constexpr int kOrder[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_pendingReset = true;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                if (m_pendingReset) {
                    m_step = 0;
                    m_pendingReset = false;
                }
                const int fill = static_cast<int>(
                    clampVal(std::round(fillKnob + finiteOr(fillCv[i]) * 1.6), 0.0, 16.0));
                const int rotStep = (m_step + rotate) & 15;
                int rank = 16;
                for (int r = 0; r < 16; ++r) {
                    if (kOrder[r] == rotStep) {
                        rank = r;
                        break;
                    }
                }
                if (rank < fill) {
                    const int lane = rank & 3;
                    m_laneLeft[static_cast<size_t>(lane)] = m_pulseWidth;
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
        m_leds[QStringLiteral("pending")] = m_pendingReset ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_pendingReset = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastResetBtn = false;
        m_laneLeft.fill(0);
    }

private:
    int m_pulseWidth;
    int m_step = 0;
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
