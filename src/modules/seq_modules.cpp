#include "core_modules.h"
#include "module_base.h"

#include <QJsonArray>
#include <QJsonObject>

#include <array>
#include <atomic>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// ARP - 13-Chord Arpeggiator (Exact eurorack-js chord table & live CV tracking)
// ---------------------------------------------------------------------------
class ArpModule : public CoreModuleBase {
public:
    ArpModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("arp"), ui, false, sr, bs),
          m_rng(2025) {}

    void process() override {
        static const std::array<std::vector<int>, 13> kChords = {{
            {0, 4, 7},          // 0: major
            {0, 4, 7, 11},      // 1: maj7
            {0, 4, 7, 10},      // 2: dom7
            {0, 3, 7},          // 3: minor
            {0, 3, 7, 10},      // 4: min7
            {0, 3, 6},          // 5: dim
            {0, 3, 6, 10},      // 6: halfDim7
            {0, 3, 6, 9},       // 7: fullDim7
            {0, 4, 8},          // 8: aug
            {0, 4, 8, 10},      // 9: aug7
            {0, 5, 7},          // 10: sus4
            {0, 5, 7, 11},      // 11: sus4Maj7
            {0, 5, 7, 10},      // 12: sus4Min7
        }};

        const int rootKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("root"))), 0.0, 11.0));
        const int chordKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("chord"))), 0.0, 12.0));
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 3.0));
        const int octaves = param(QStringLiteral("octaves")) >= 1.5 ? 2 : 1;

        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *rootCv = m_inputs[QStringLiteral("rootCV")].data();
        const float *chordCv = m_inputs[QStringLiteral("chordCV")].data();
        float *cvOut = m_outputs[QStringLiteral("cv")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();

        bool lastTrigHigh = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const int cIdx = static_cast<int>(clampVal(
                std::round(chordKnob + clampVal(finiteOr(chordCv[i]), 0.0, 5.0) * (12.0 / 5.0)), 0.0, 12.0));
            const auto &baseNotes = kChords[static_cast<size_t>(cIdx)];
            const int noteCount = static_cast<int>(baseNotes.size());
            const int total = noteCount * octaves;

            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 0.4f;
            const bool rRising = rHigh && !m_lastReset;
            m_lastReset = rHigh;

            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 0.4f;
            const bool tRising = tHigh && !m_lastTrig;
            m_lastTrig = tHigh;
            lastTrigHigh = tHigh;

            if (rRising) {
                m_step = 0;
                m_dir = 1;
                m_started = false;
            } else if (tRising) {
                if (!m_started) {
                    m_step = 0;
                    m_started = true;
                } else if (mode == 0 || mode == 1) {
                    m_step = (m_step + 1) % total;
                } else if (mode == 2) {
                    if (total > 1) {
                        m_step += m_dir;
                        if (m_step >= total - 1) {
                            m_step = total - 1;
                            m_dir = -1;
                        } else if (m_step <= 0) {
                            m_step = 0;
                            m_dir = 1;
                        }
                    } else {
                        m_step = 0;
                    }
                } else {
                    m_step = static_cast<int>(m_rng.bounded(static_cast<uint32_t>(total)));
                }
            }

            const int clampedStep = std::clamp(m_step, 0, total - 1);
            const int seqIdx = (mode == 1) ? (total - 1 - clampedStep) : clampedStep;
            const int deg = seqIdx % noteCount;
            const int oct = seqIdx / noteCount;
            const double semi = static_cast<double>(rootKnob + baseNotes[static_cast<size_t>(deg)] + oct * 12)
                                + finiteOr(rootCv[i]) * 12.0;
            cvOut[i] = static_cast<float>(semi / 12.0);
            gateOut[i] = tHigh ? 10.0f : 0.0f;
        }

        m_leds[QStringLiteral("step")] = lastTrigHigh ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_dir = 1;
        m_started = false;
        m_lastTrig = false;
        m_lastReset = false;
    }

private:
    Pcg32 m_rng;
    int m_step = 0;
    int m_dir = 1;
    bool m_started = false;
    bool m_lastTrig = false;
    bool m_lastReset = false;
};

// ---------------------------------------------------------------------------
// EUCLID - Bjorklund Euclidean Rhythm Generator (1-16 steps)
// ---------------------------------------------------------------------------
class EuclidModule : public CoreModuleBase {
public:
    EuclidModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("euclid"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))) {}

    void process() override {
        const double lenKnob = clampVal(param(QStringLiteral("length")), 1.0, 16.0);
        const double hitsKnob = clampVal(param(QStringLiteral("hits")), 0.0, 16.0);
        const int rotate = static_cast<int>(clampVal(std::round(param(QStringLiteral("rotate"))), 0.0, 15.0));

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *lenCv = m_inputs[QStringLiteral("lenCV")].data();
        const float *hitsCv = m_inputs[QStringLiteral("hitsCV")].data();
        float *trigOut = m_outputs[QStringLiteral("trig")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset) {
                m_step = -1;
                m_pulseLeft = 0;
            }
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (!rHigh && cHigh && !m_lastClock) {
                const int len = static_cast<int>(clampVal(
                    std::round(lenKnob + clampVal(finiteOr(lenCv[i]), -5.0, 5.0) * (8.0 / 5.0)), 1.0, 16.0));
                const int hits = static_cast<int>(clampVal(
                    std::round(hitsKnob + clampVal(finiteOr(hitsCv[i]), -5.0, 5.0) * (8.0 / 5.0)),
                    0.0, static_cast<double>(len)));
                m_step = (m_step + 1) % len;
                const int rotStep = ((m_step - rotate) % len + len) % len;
                const bool hit = hits > 0 && (((rotStep + 1) * hits) / len != (rotStep * hits) / len);
                if (hit)
                    m_pulseLeft = m_pulseWidth;
            }
            m_lastClock = cHigh;

            trigOut[i] = m_pulseLeft > 0 ? 10.0f : 0.0f;
            if (m_pulseLeft > 0)
                --m_pulseLeft;
        }

        m_leds[QStringLiteral("active")] = m_pulseLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = -1;
        m_pulseLeft = 0;
        m_lastClock = false;
        m_lastReset = false;
    }

private:
    int m_pulseWidth;
    int m_step = -1;
    int m_pulseLeft = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
};

// ---------------------------------------------------------------------------
// TURING - Music Thing Turing Machine Shift-Register Sequencer
// ---------------------------------------------------------------------------
class TuringModule : public CoreModuleBase {
public:
    TuringModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("turing"), ui, false, sr, bs),
          m_rng(1984) {
        m_reg = 0b1011001011010101u;
    }

    void process() override {
        static constexpr std::array<int, 8> kLengths = {2, 3, 4, 5, 6, 8, 12, 16};
        const double lockKnob = clampVal(param(QStringLiteral("lock")), 0.0, 1.0);
        const double scale = clampVal(param(QStringLiteral("scale")), 0.0, 1.0);
        const int lenIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("length"))), 0.0, 7.0));
        const int loopLen = kLengths[static_cast<size_t>(lenIdx)];

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *lockCv = m_inputs[QStringLiteral("lockCV")].data();
        float *cvOut = m_outputs[QStringLiteral("cv")].data();
        float *pulseOut = m_outputs[QStringLiteral("pulse")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                const double effLock = clampVal(lockKnob + clampVal(finiteOr(lockCv[i]), -5.0, 5.0) / 10.0, 0.0, 1.0);
                uint16_t bit = (m_reg >> (loopLen - 1)) & 1u;
                const double threshold = (effLock - 0.5) * 2.0;
                if (m_rng.nextBipolar() > threshold)
                    bit ^= 1u;
                m_reg = static_cast<uint16_t>(((m_reg << 1u) | bit) & 0xFFFFu);
                const uint8_t dac = static_cast<uint8_t>(m_reg & 0xFFu);
                m_unscaledCv = (static_cast<double>(dac) / 255.0) * 5.0;
                m_currentPulse = m_unscaledCv > 1.5 ? 10.0f : 0.0f;
            }
            m_lastClock = cHigh;

            cvOut[i] = static_cast<float>(m_unscaledCv * scale);
            pulseOut[i] = cHigh ? m_currentPulse : 0.0f;
        }

        if (!m_ledsBound) {
            for (int b = 0; b < 8; ++b)
                m_ledBits[static_cast<size_t>(b)] = bindLed(QStringLiteral("bit%1").arg(b));
            m_ledsBound = true;
        }
        for (int b = 0; b < 8; ++b)
            *m_ledBits[static_cast<size_t>(b)] = ((m_reg >> b) & 1u) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_reg = 0b1011001011010101u;
        m_unscaledCv = 0.0;
        m_currentPulse = 0.0f;
        m_lastClock = false;
    }

private:
    Pcg32 m_rng;
    uint16_t m_reg = 0xB2D5u;
    double m_unscaledCv = 0.0;
    float m_currentPulse = 0.0f;
    bool m_lastClock = false;
    bool m_ledsBound = false;
    std::array<double *, 8> m_ledBits{};
};

// ---------------------------------------------------------------------------
// SEQ-SW - 4-Stage Bidirectional Sequential Switch (1ms Clickless Crossfade)
// ---------------------------------------------------------------------------
class SeqSwitchModule : public CoreModuleBase {
public:
    SeqSwitchModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("seq-switch"), ui, false, sr, bs),
          m_xfadeSamples(std::max(1, static_cast<int>(std::floor(sr * 0.001)))),
          m_pSteps(bindParam(QStringLiteral("steps"))),
          m_inClk(bindInput(QStringLiteral("clock"))),
          m_inRst(bindInput(QStringLiteral("reset"))),
          m_inCom(bindInput(QStringLiteral("commonIn"))),
          m_ins{bindInput(QStringLiteral("in1")), bindInput(QStringLiteral("in2")),
                bindInput(QStringLiteral("in3")), bindInput(QStringLiteral("in4"))},
          m_outCom(bindOutput(QStringLiteral("commonOut"))),
          m_outs{bindOutput(QStringLiteral("out1")), bindOutput(QStringLiteral("out2")),
                 bindOutput(QStringLiteral("out3")), bindOutput(QStringLiteral("out4"))},
          m_ledStages{bindLed(QStringLiteral("stage1")), bindLed(QStringLiteral("stage2")),
                      bindLed(QStringLiteral("stage3")), bindLed(QStringLiteral("stage4"))} {
        *m_ledStages[0] = 1.0;
    }

    void process() override {
        const int steps = static_cast<int>(clampVal(std::round(*m_pSteps), 2.0, 4.0));
        if (m_stage >= steps)
            m_stage = 0;

        const float *clk = m_inClk;
        const float *rst = m_inRst;
        const float *comIn = m_inCom;
        const auto &ins = m_ins;
        float *comOut = m_outCom;
        auto &outs = m_outs;
        const double invXfade = 1.0 / static_cast<double>(m_xfadeSamples);

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] > 2.5f;
            const bool rRise = rHigh && !m_lastReset;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            const bool cRise = cHigh && !m_lastClock;
            m_lastClock = cHigh;

            if (rRise) {
                if (m_stage != 0) {
                    m_prevStage = m_stage;
                    m_stage = 0;
                    m_xfadeRem = m_xfadeSamples;
                }
            } else if (cRise) {
                m_prevStage = m_stage;
                if (++m_stage >= steps)
                    m_stage = 0;
                m_xfadeRem = m_xfadeSamples;
            }

            const double alpha = (m_xfadeRem > 0)
                                     ? (1.0 - static_cast<double>(m_xfadeRem) * invXfade)
                                     : 1.0;
            if (m_xfadeRem > 0)
                --m_xfadeRem;

            const double curIn = clampVal(finiteOr(ins[static_cast<size_t>(m_stage)][i]), -5.0, 5.0);
            const double prvIn = clampVal(finiteOr(ins[static_cast<size_t>(m_prevStage)][i]), -5.0, 5.0);
            comOut[i] = static_cast<float>(linearInterpolate(prvIn, curIn, alpha));

            const double cv = clampVal(finiteOr(comIn[i]), -5.0, 5.0);
            for (int k = 0; k < 4; ++k) {
                double w = 0.0;
                if (k == m_stage) w += alpha;
                if (k == m_prevStage && alpha < 1.0) w += (1.0 - alpha);
                outs[static_cast<size_t>(k)][i] = static_cast<float>(cv * w);
            }
        }

        for (int k = 0; k < 4; ++k)
            *m_ledStages[static_cast<size_t>(k)] = (k == m_stage) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_stage = 0;
        m_prevStage = 0;
        m_xfadeRem = 0;
        m_lastClock = false;
        m_lastReset = false;
        *m_ledStages[0] = 1.0;
    }

private:
    int m_xfadeSamples;
    int m_stage = 0;
    int m_prevStage = 0;
    int m_xfadeRem = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
    const double *m_pSteps = nullptr;
    const float *m_inClk = nullptr;
    const float *m_inRst = nullptr;
    const float *m_inCom = nullptr;
    std::array<const float *, 4> m_ins{};
    float *m_outCom = nullptr;
    std::array<float *, 4> m_outs{};
    std::array<double *, 4> m_ledStages{};
};

// ---------------------------------------------------------------------------
// PROB SEQ - Seeded Probability & Ratchet Trigger Sequencer
// ---------------------------------------------------------------------------
QJsonArray defaultProbSeqStepsJson() {
    QJsonArray arr;
    for (int i = 0; i < 8; ++i) {
        QJsonObject step;
        step.insert(QStringLiteral("condition"), 0);
        step.insert(QStringLiteral("enabled"), 1);
        step.insert(QStringLiteral("probability"), 100);
        step.insert(QStringLiteral("ratchets"), 1);
        arr.append(step);
    }
    return arr;
}

QJsonArray defaultGateSeqPatternJson() {
    QJsonArray tracks;
    for (int t = 0; t < 4; ++t) {
        QJsonArray cells;
        QJsonArray vels;
        for (int s = 0; s < 64; ++s) {
            cells.append(-1);
            vels.append(10.0);
        }
        QJsonObject tr;
        tr.insert(QStringLiteral("cells"), cells);
        tr.insert(QStringLiteral("delay"), 0);
        tr.insert(QStringLiteral("gateLength"), 25);
        tr.insert(QStringLiteral("length"), 16);
        tr.insert(QStringLiteral("mute"), 0);
        tr.insert(QStringLiteral("probability"), 100);
        tr.insert(QStringLiteral("ratio"), 1);
        tr.insert(QStringLiteral("rotation"), 0);
        tr.insert(QStringLiteral("swing"), 50);
        tr.insert(QStringLiteral("velocities"), vels);
        tracks.append(tr);
    }
    return tracks;
}

QJsonArray defaultGateSeqPresetsJson() {
    QJsonArray presets;
    for (int i = 0; i < 8; ++i)
        presets.append(QJsonValue::Null);
    return presets;
}

class ProbSeqModule : public CoreModuleBase {
public:
    static constexpr int kStepCount = 8;

    struct StepCfg {
        int enabled = 1;
        int probability = 100;
        int ratchets = 1;
        int condition = 0;
    };

    ProbSeqModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("prob-seq"), ui, false, sr, bs),
          m_rng(1),
          m_pulseWidth(std::max(1, static_cast<int>(std::lround(sr * 0.005)))),
          m_activityWidth(std::max(1, static_cast<int>(std::lround(sr * 0.05)))),
          m_maxMeasuredPeriod(sr * 10) {}

    void setStateParam(const QString &id, const QJsonValue &value) override {
        if (id != QStringLiteral("steps") || !value.isArray())
            return;
        const QJsonArray arr = value.toArray();
        for (int i = 0; i < kStepCount; ++i) {
            StepCfg cfg;
            if (i < arr.size() && arr.at(i).isObject()) {
                const QJsonObject obj = arr.at(i).toObject();
                if (obj.contains(QStringLiteral("enabled")) && obj.value(QStringLiteral("enabled")).isDouble())
                    cfg.enabled = obj.value(QStringLiteral("enabled")).toDouble() >= 0.5 ? 1 : 0;
                if (obj.contains(QStringLiteral("probability")) && obj.value(QStringLiteral("probability")).isDouble())
                    cfg.probability = static_cast<int>(clampVal(std::round(obj.value(QStringLiteral("probability")).toDouble()), 0.0, 100.0));
                if (obj.contains(QStringLiteral("ratchets")) && obj.value(QStringLiteral("ratchets")).isDouble())
                    cfg.ratchets = static_cast<int>(clampVal(std::round(obj.value(QStringLiteral("ratchets")).toDouble()), 1.0, 8.0));
                if (obj.contains(QStringLiteral("condition")) && obj.value(QStringLiteral("condition")).isDouble())
                    cfg.condition = static_cast<int>(clampVal(std::round(obj.value(QStringLiteral("condition")).toDouble()), 0.0, 10.0));
            }
            m_steps[static_cast<size_t>(i)] = cfg;
        }
    }

    static bool conditionPasses(int condition, bool priorBaseResult, bool fillHigh, int cycleNumber) {
        switch (condition) {
        case 1: return priorBaseResult;
        case 2: return !priorBaseResult;
        case 3: return fillHigh;
        case 4: return !fillHigh;
        case 5: return ((cycleNumber - 1) % 2) == 0;
        case 6: return ((cycleNumber - 1) % 2) == 1;
        case 7: return cycleNumber == 1;
        case 8: return cycleNumber == 2;
        case 9: return cycleNumber == 3;
        case 10: return cycleNumber == 4;
        default: return true;
        }
    }

    void process() override {
        const int requestedSeed = static_cast<int>(clampVal(std::round(param(QStringLiteral("seed"))), 0.0, 65535.0));
        const int requestedLength = static_cast<int>(clampVal(std::round(param(QStringLiteral("length"))), 1.0, 8.0));
        const double fallbackBpm = clampVal(std::round(param(QStringLiteral("fallbackBpm"))), 30.0, 300.0);

        if (!m_hydrated) {
            m_activeSeed = requestedSeed;
            m_activeLength = requestedLength;
            m_rng.reseed(m_activeSeed);
            m_cycleNumber = 1;
            m_step = 0;
            m_hasEvaluated = false;
            m_priorBaseResult = false;
            m_lastClock = false;
            m_lastReset = false;
            m_lastClockSample = -1;
            m_gateLeft = 0;
            m_eocLeft = 0;
            m_hitHold = 0;
            m_missHold = 0;
            m_ratchetCount = 0;
            m_ratchetIndex = 0;
            m_lastGateHigh = false;
            m_hydrated = true;
        }

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *fill = m_inputs[QStringLiteral("fill")].data();
        const float *probCv = m_inputs[QStringLiteral("probabilityCv")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();
        float *eocOut = m_outputs[QStringLiteral("eoc")].data();

        const double sr = static_cast<double>(m_sampleRate);
        bool eocActivity = false;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            const bool cRising = cHigh && !m_lastClock;
            const bool rRising = rHigh && !m_lastReset;

            if (rRising) {
                m_activeSeed = requestedSeed;
                m_activeLength = requestedLength;
                m_rng.reseed(m_activeSeed);
                m_cycleNumber = 1;
                m_step = 0;
                m_hasEvaluated = false;
                m_priorBaseResult = false;
                m_lastClockSample = -1;
                m_gateLeft = 0;
                m_eocLeft = 0;
                m_hitHold = 0;
                m_missHold = 0;
                m_ratchetCount = 0;
                m_ratchetIndex = 0;
                m_lastGateHigh = false;
                eocActivity = false;
            }

            if (cRising) {
                int64_t periodSamples = std::max<int64_t>(1, static_cast<int64_t>(std::llround(sr * 60.0 / fallbackBpm)));
                if (m_lastClockSample >= 0) {
                    const int64_t measured = m_sampleCursor - m_lastClockSample;
                    if (measured >= 1 && measured <= m_maxMeasuredPeriod)
                        periodSamples = measured;
                }
                m_lastClockSample = m_sampleCursor;

                const bool interruptedHigh = m_gateLeft > 0 || m_lastGateHigh;
                m_gateLeft = 0;
                m_ratchetCount = 0;
                m_ratchetIndex = 0;

                if (!m_hasEvaluated) {
                    m_step = 0;
                    m_hasEvaluated = true;
                } else if (m_step + 1 >= m_activeLength) {
                    m_eocLeft = m_pulseWidth;
                    eocActivity = true;
                    const bool seedChanged = requestedSeed != m_activeSeed;
                    const bool lengthChanged = requestedLength != m_activeLength;
                    m_activeSeed = requestedSeed;
                    m_activeLength = requestedLength;
                    if (seedChanged)
                        m_rng.reseed(m_activeSeed);
                    if (seedChanged || lengthChanged) {
                        m_cycleNumber = 1;
                        m_priorBaseResult = false;
                    } else {
                        m_cycleNumber = 1 + (m_cycleNumber % 4);
                    }
                    m_step = 0;
                } else {
                    ++m_step;
                }

                const StepCfg &cfg = m_steps[static_cast<size_t>(std::clamp(m_step, 0, kStepCount - 1))];
                const double pCv = clampVal(finiteOr(probCv[i]), -5.0, 5.0);
                const int effProb = static_cast<int>(clampVal(std::round(cfg.probability + pCv * 20.0), 0.0, 100.0));
                const int roll = static_cast<int>(m_rng.bounded(100u));
                const bool fillHigh = std::isfinite(fill[i]) && fill[i] >= 1.0f;
                const bool condOk = conditionPasses(cfg.condition, m_priorBaseResult, fillHigh, m_cycleNumber);
                const bool fired = (cfg.enabled != 0) && condOk && (roll < effProb);
                if (cfg.condition != 1 && cfg.condition != 2)
                    m_priorBaseResult = fired;

                if (fired) {
                    m_hitHold = m_activityWidth;
                    m_missHold = 0;
                    const int ratchets = std::clamp(cfg.ratchets, 1, 8);
                    const double subdiv = static_cast<double>(periodSamples) / static_cast<double>(ratchets);
                    m_ratchetPulseWidth = std::max(1, std::min(m_pulseWidth, static_cast<int>(std::floor(subdiv * 0.5))));
                    int64_t prevStart = -1;
                    for (int r = 0; r < ratchets; ++r) {
                        const int64_t offset = (r == 0)
                                                   ? (interruptedHigh ? 1 : 0)
                                                   : std::max<int64_t>(1, static_cast<int64_t>(std::llround(
                                                                              static_cast<double>(r * periodSamples) / static_cast<double>(ratchets))));
                        if (r > 0 && offset >= periodSamples)
                            continue;
                        const int64_t start = m_sampleCursor + offset;
                        if (start <= prevStart)
                            continue;
                        if (m_ratchetCount < 8)
                            m_ratchetStarts[static_cast<size_t>(m_ratchetCount++)] = start;
                        prevStart = start;
                    }
                } else {
                    m_hitHold = 0;
                    m_missHold = m_activityWidth;
                }
            }

            while (m_ratchetIndex < m_ratchetCount && m_ratchetStarts[static_cast<size_t>(m_ratchetIndex)] <= m_sampleCursor) {
                if (m_gateLeft == 0 && !m_lastGateHigh)
                    m_gateLeft = m_ratchetPulseWidth;
                ++m_ratchetIndex;
            }

            gateOut[i] = m_gateLeft > 0 ? 10.0f : 0.0f;
            eocOut[i] = m_eocLeft > 0 ? 10.0f : 0.0f;
            if (m_gateLeft > 0) --m_gateLeft;
            if (m_eocLeft > 0) --m_eocLeft;
            if (m_hitHold > 0) --m_hitHold;
            if (m_missHold > 0) --m_missHold;
            m_lastGateHigh = gateOut[i] >= 5.0f;
            m_lastClock = cHigh;
            m_lastReset = rHigh;
            ++m_sampleCursor;
        }

        static const QString kStepLeds[8] = {
            QStringLiteral("step1"), QStringLiteral("step2"), QStringLiteral("step3"), QStringLiteral("step4"),
            QStringLiteral("step5"), QStringLiteral("step6"), QStringLiteral("step7"), QStringLiteral("step8")
        };
        for (int s = 0; s < kStepCount; ++s)
            m_leds[kStepLeds[s]] = (s == m_step && s < m_activeLength) ? 1.0 : 0.0;
        m_leds[QStringLiteral("hit")] = m_hitHold > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("miss")] = m_missHold > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("eoc")] = (eocActivity || m_eocLeft > 0) ? 1.0 : 0.0;
        m_leds[QStringLiteral("pending")] = (requestedSeed != m_activeSeed || requestedLength != m_activeLength) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_hydrated = false;
        m_sampleCursor = 0;
        m_activeSeed = 0;
        m_activeLength = 8;
        m_cycleNumber = 1;
        m_step = 0;
        m_hasEvaluated = false;
        m_priorBaseResult = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastClockSample = -1;
        m_gateLeft = 0;
        m_eocLeft = 0;
        m_hitHold = 0;
        m_missHold = 0;
        m_ratchetCount = 0;
        m_ratchetIndex = 0;
        m_ratchetPulseWidth = 1;
        m_lastGateHigh = false;
    }

private:
    Pcg32 m_rng;
    std::array<StepCfg, kStepCount> m_steps{};
    std::array<int64_t, 8> m_ratchetStarts{};
    int m_pulseWidth;
    int m_activityWidth;
    int64_t m_maxMeasuredPeriod;
    bool m_hydrated = false;
    int64_t m_sampleCursor = 0;
    int m_activeSeed = 0;
    int m_activeLength = 8;
    int m_cycleNumber = 1;
    int m_step = 0;
    bool m_hasEvaluated = false;
    bool m_priorBaseResult = false;
    bool m_lastClock = false;
    bool m_lastReset = false;
    int64_t m_lastClockSample = -1;
    int m_gateLeft = 0;
    int m_eocLeft = 0;
    int m_hitHold = 0;
    int m_missHold = 0;
    int m_ratchetCount = 0;
    int m_ratchetIndex = 0;
    int m_ratchetPulseWidth = 1;
    bool m_lastGateHigh = false;
};

// ---------------------------------------------------------------------------
// GATE SEQ - 4-Track 64-Step Poly-Rhythmic Gate & Velocity Sequencer
// ---------------------------------------------------------------------------
class GateSeqModule : public CoreModuleBase {
public:
    static constexpr int kTracks = 4;
    static constexpr int kSteps = 64;

    struct TrackSettings {
        int length = 16;
        int ratio = 1;
        int gateLength = 25;
        int swing = 50;
        int delay = 0;
        int probability = 100;
        int rotation = 0;
        int mute = 0;
        std::array<int, kSteps> cells{};
        std::array<float, kSteps> velocities{};
    };

    struct TrackState {
        Pcg32 rng;
        std::array<int64_t, 12> starts{};
        std::array<int64_t, 12> ends{};
        int ratio = 1;
        int64_t ledEnd = 0;
        float velocity = 0.0f;
        float nextVelocity = 10.0f;
        int normal = -1;
        int fillStep = -1;
        bool offbeat = false;
        int divideCountdown = 0;
        int64_t prediction = std::numeric_limits<int64_t>::max();
        int subdivision = 0;
        int startCount = 0;
        int nextStart = 0;
        int64_t end = 0;
        bool high = false;
        bool tie = false;

        TrackState() : rng(1) {}
        explicit TrackState(uint32_t seed) : rng(seed) {}

        void resetTransport(bool previousHigh = false) {
            normal = -1;
            fillStep = -1;
            offbeat = false;
            divideCountdown = 0;
            prediction = std::numeric_limits<int64_t>::max();
            subdivision = 0;
            startCount = 0;
            nextStart = 0;
            end = 0;
            high = previousHigh;
            tie = false;
        }
    };

    GateSeqModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("gate-seq"), ui, false, sr, bs),
          m_fallback(std::max<int64_t>(1, static_cast<int64_t>(std::llround(sr * 0.125)))),
          m_hold(std::max<int64_t>(1, static_cast<int64_t>(std::llround(sr * 0.05)))) {
        for (int t = 0; t < kTracks; ++t) {
            m_tracks[static_cast<size_t>(t)] = TrackState(static_cast<uint32_t>(t + 1));
            m_positions[static_cast<size_t>(t)] = -1;
        }
        initDefaultPatterns();
    }

    static bool isValidRatio(int r) {
        static constexpr std::array<int, 11> kRatios = {-64, -32, -16, -8, -4, -3, -2, 1, 2, 3, 4};
        for (int v : kRatios)
            if (v == r) return true;
        return false;
    }

    static bool isValidHits(int h) {
        static constexpr std::array<int, 7> kHits = {1, 2, 3, 4, 6, 8, 12};
        for (int v : kHits)
            if (v == h) return true;
        return false;
    }

    bool setGateVelocity(int track, int step, double velocity) override {
        if (track < 0 || track >= kTracks || step < 0 || step >= kSteps)
            return false;
        const double clamped = clampVal(velocity, 0.0, 10.0);
        auto &cfg = m_settings[static_cast<size_t>(track)];
        cfg.velocities[static_cast<size_t>(step)] = static_cast<float>(clamped);
        const int mag = std::max(1, std::abs(cfg.cells[static_cast<size_t>(step)]));
        cfg.cells[static_cast<size_t>(step)] = clamped > 0.0 ? mag : -mag;
        return true;
    }

    void setStateParam(const QString &id, const QJsonValue &value) override {
        if (id != QStringLiteral("pattern") || !value.isArray())
            return;
        const QJsonArray arr = value.toArray();
        for (int t = 0; t < kTracks; ++t) {
            TrackSettings cfg;
            cfg.cells.fill(-1);
            cfg.velocities.fill(10.0f);
            if (t < arr.size() && arr.at(t).isObject()) {
                const QJsonObject tr = arr.at(t).toObject();
                auto readInt = [&](const QString &k, int def, int lo, int hi) {
                    if (tr.contains(k) && tr.value(k).isDouble()) {
                        const double v = tr.value(k).toDouble();
                        if (std::isfinite(v))
                            return static_cast<int>(clampVal(std::round(v), static_cast<double>(lo), static_cast<double>(hi)));
                    }
                    return def;
                };
                cfg.length = readInt(QStringLiteral("length"), 16, 1, 64);
                cfg.gateLength = readInt(QStringLiteral("gateLength"), 25, 1, 100);
                cfg.swing = readInt(QStringLiteral("swing"), 50, 50, 78);
                cfg.delay = readInt(QStringLiteral("delay"), 0, 0, 58);
                cfg.probability = readInt(QStringLiteral("probability"), 100, 0, 100);
                cfg.rotation = readInt(QStringLiteral("rotation"), 0, -63, 63);
                cfg.mute = readInt(QStringLiteral("mute"), 0, 0, 1);
                const int rawRatio = readInt(QStringLiteral("ratio"), 1, -64, 4);
                cfg.ratio = isValidRatio(rawRatio) ? rawRatio : 1;

                const QJsonArray cells = tr.value(QStringLiteral("cells")).toArray();
                const QJsonArray vels = tr.value(QStringLiteral("velocities")).toArray();
                for (int s = 0; s < kSteps; ++s) {
                    if (s < cells.size() && cells.at(s).isDouble()) {
                        const double v = cells.at(s).toDouble();
                        const int iv = static_cast<int>(std::llround(v));
                        if (std::isfinite(v) && std::abs(v - static_cast<double>(iv)) < 1e-6 && isValidHits(std::abs(iv)))
                            cfg.cells[static_cast<size_t>(s)] = iv;
                    }
                    if (s < vels.size() && vels.at(s).isDouble()) {
                        const double v = vels.at(s).toDouble();
                        if (std::isfinite(v))
                            cfg.velocities[static_cast<size_t>(s)] = static_cast<float>(clampVal(v, 0.0, 10.0));
                    }
                }
            }
            m_settings[static_cast<size_t>(t)] = cfg;
        }
    }

    static void scheduleGate(TrackState &track, int64_t frame, int64_t period, int64_t delay, int hits, int gateLength) {
        const int64_t window = period - delay;
        const bool canTie = (hits == 1 && gateLength == 100);
        const bool interrupted = track.high && !(track.tie && canTie);
        track.tie = canTie;
        const int64_t width = (hits == 1)
                                  ? static_cast<int64_t>(std::llround(static_cast<double>(period * gateLength) / 100.0))
                                  : static_cast<int64_t>(std::llround(static_cast<double>(period) / 24.0));
        int64_t prevOffset = -2;
        for (int i = 0; i < hits; ++i) {
            int64_t offset = delay + static_cast<int64_t>(std::llround(static_cast<double>(i * window) / static_cast<double>(hits)));
            if (i == 0 && interrupted)
                offset = std::max<int64_t>(offset, 1);
            if (offset >= period || offset - prevOffset < 2)
                continue;
            if (track.startCount < 12)
                track.starts[static_cast<size_t>(track.startCount++)] = frame + offset;
            prevOffset = offset;
        }
        for (int i = 0; i < track.startCount; ++i) {
            const int64_t next = (i + 1 < track.startCount) ? track.starts[static_cast<size_t>(i + 1)] : (frame + period);
            const int64_t start = track.starts[static_cast<size_t>(i)];
            track.ends[static_cast<size_t>(i)] = canTie
                ? std::numeric_limits<int64_t>::max()
                : std::min(start + std::max<int64_t>(1, width), std::max<int64_t>(start + 1, next - 1));
        }
    }

    static int visitTrack(TrackState &track, const TrackSettings &cfg, int64_t frame, int64_t period,
                          bool fill, int first, int last) {
        const int len = std::clamp(cfg.length, 1, kSteps);
        track.normal = (track.normal + 1) % len;
        int pos = track.normal;
        if (fill) {
            track.fillStep = (track.fillStep < first || track.fillStep >= last) ? first : (track.fillStep + 1);
            pos = track.fillStep;
        }
        if (pos < len)
            pos = (pos - cfg.rotation + 64 * len) % len;
        pos = std::clamp(pos, 0, kSteps - 1);

        const int hits = cfg.cells[static_cast<size_t>(pos)];
        track.end = frame;
        track.startCount = 0;
        track.nextStart = 0;
        const bool probPass = (cfg.probability == 100)
                              || (cfg.probability > 0 && static_cast<int>(track.rng.bounded(100u)) < cfg.probability);
        if (!cfg.mute && hits > 0 && probPass) {
            const int swingOffset = track.offbeat ? (2 * cfg.swing - 100) : 0;
            const int64_t delay = std::min<int64_t>(
                std::max<int64_t>(0, period - 1),
                std::max<int64_t>(0, static_cast<int64_t>(std::llround(
                    static_cast<double>(period) * static_cast<double>(cfg.delay + swingOffset) / 100.0))));
            track.nextVelocity = cfg.velocities[static_cast<size_t>(pos)];
            scheduleGate(track, frame, std::max<int64_t>(1, period), delay, hits, cfg.gateLength);
        } else {
            track.tie = false;
        }
        track.offbeat = !track.offbeat;
        return pos;
    }

    void process() override {
        const bool fill = param(QStringLiteral("fill")) >= 0.5;
        const int ep1 = static_cast<int>(clampVal(std::round(param(QStringLiteral("fillFirst"))), 1.0, 64.0)) - 1;
        const int ep2 = static_cast<int>(clampVal(std::round(param(QStringLiteral("fillLast"))), 1.0, 64.0)) - 1;
        const int first = std::min(ep1, ep2);
        const int last = std::max(ep1, ep2);

        for (int t = 0; t < kTracks; ++t) {
            auto &tr = m_tracks[static_cast<size_t>(t)];
            const auto &cfg = m_settings[static_cast<size_t>(t)];
            if (fill != m_filling || first != m_fillFirst || last != m_fillLast)
                tr.fillStep = -1;
            if (tr.ratio != cfg.ratio) {
                tr.ratio = cfg.ratio;
                tr.divideCountdown = 0;
                tr.prediction = std::numeric_limits<int64_t>::max();
            }
            if (cfg.mute) {
                tr.end = m_frame;
                tr.startCount = 0;
                tr.tie = false;
                tr.ledEnd = 0;
            }
        }
        m_filling = fill;
        m_fillFirst = first;
        m_fillLast = last;

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        float *gateOuts[4] = {
            m_outputs[QStringLiteral("a")].data(),
            m_outputs[QStringLiteral("b")].data(),
            m_outputs[QStringLiteral("c")].data(),
            m_outputs[QStringLiteral("d")].data(),
        };
        float *velOuts[4] = {
            m_outputs[QStringLiteral("velA")].data(),
            m_outputs[QStringLiteral("velB")].data(),
            m_outputs[QStringLiteral("velC")].data(),
            m_outputs[QStringLiteral("velD")].data(),
        };

        for (int i = 0; i < m_blockSize; ++i, ++m_frame) {
            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            const bool cEdge = cHigh && !m_lastClock;
            if (rHigh && !m_lastReset) {
                m_lastClockSample = -1;
                m_resetLedEnd = m_frame + m_hold;
                m_positions.fill(-1);
                for (auto &tr : m_tracks) {
                    tr.resetTransport(tr.high);
                    tr.ledEnd = 0;
                }
            }
            if (cEdge) {
                if (m_lastClockSample >= 0)
                    m_measuredPeriod = m_frame - m_lastClockSample;
                m_lastClockSample = m_frame;
                m_clockLedEnd = m_frame + m_hold;
            }
            m_lastClock = cHigh;
            m_lastReset = rHigh;

            for (int t = 0; t < kTracks; ++t) {
                auto &tr = m_tracks[static_cast<size_t>(t)];
                const auto &cfg = m_settings[static_cast<size_t>(t)];
                const int ratio = tr.ratio;
                bool due = false;
                if (cEdge) {
                    due = (tr.divideCountdown == 0);
                    tr.divideCountdown = due ? std::max(0, -ratio - 1) : (tr.divideCountdown - 1);
                    tr.subdivision = 0;
                    tr.prediction = std::numeric_limits<int64_t>::max();
                } else if (m_frame == tr.prediction) {
                    due = true;
                }
                if (due) {
                    if (ratio > 1 && m_measuredPeriod > 0) {
                        do {
                            ++tr.subdivision;
                            tr.prediction = m_lastClockSample + static_cast<int64_t>(std::llround(
                                static_cast<double>(tr.subdivision * m_measuredPeriod) / static_cast<double>(ratio)));
                        } while (tr.prediction <= m_frame && tr.subdivision < ratio);
                        if (tr.subdivision >= ratio || tr.prediction >= m_lastClockSample + m_measuredPeriod)
                            tr.prediction = std::numeric_limits<int64_t>::max();
                    }
                    int64_t period = (ratio < 0) ? (m_fallback * (-ratio)) : m_fallback;
                    if (m_measuredPeriod > 0) {
                        const int64_t nextBoundary = std::min(tr.prediction, m_lastClockSample + m_measuredPeriod);
                        period = (ratio < 0) ? (m_measuredPeriod * (-ratio)) : std::max<int64_t>(1, nextBoundary - m_frame);
                    }
                    m_positions[static_cast<size_t>(t)] = visitTrack(tr, cfg, m_frame, period, fill, first, last);
                }
                if (tr.nextStart < tr.startCount && tr.starts[static_cast<size_t>(tr.nextStart)] == m_frame) {
                    if (!tr.high)
                        tr.velocity = tr.nextVelocity;
                    tr.end = tr.ends[static_cast<size_t>(tr.nextStart++)];
                }
                tr.high = (m_frame < tr.end);
                gateOuts[t][i] = tr.high ? 10.0f : 0.0f;
                velOuts[t][i] = tr.velocity;
                if (tr.high)
                    tr.ledEnd = m_frame + m_hold;
            }
        }

        m_leds[QStringLiteral("clock")] = (m_clockLedEnd >= m_frame) ? 1.0 : 0.0;
        m_leds[QStringLiteral("reset")] = (m_resetLedEnd >= m_frame) ? 1.0 : 0.0;
        m_leds[QStringLiteral("a")] = (m_tracks[0].ledEnd >= m_frame) ? 1.0 : 0.0;
        m_leds[QStringLiteral("b")] = (m_tracks[1].ledEnd >= m_frame) ? 1.0 : 0.0;
        m_leds[QStringLiteral("c")] = (m_tracks[2].ledEnd >= m_frame) ? 1.0 : 0.0;
        m_leds[QStringLiteral("d")] = (m_tracks[3].ledEnd >= m_frame) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_frame = 0;
        m_lastClock = false;
        m_lastReset = false;
        m_filling = false;
        m_lastClockSample = -1;
        m_measuredPeriod = 0;
        m_clockLedEnd = 0;
        m_resetLedEnd = 0;
        m_fillFirst = -1;
        m_fillLast = -1;
        m_positions.fill(-1);
        for (int t = 0; t < kTracks; ++t) {
            auto &tr = m_tracks[static_cast<size_t>(t)];
            tr.resetTransport();
            tr.ledEnd = 0;
            tr.velocity = 0.0f;
            tr.nextVelocity = 10.0f;
            tr.rng.reseed(static_cast<uint32_t>(t + 1));
        }
    }

private:
    void initDefaultPatterns() {
        for (auto &cfg : m_settings) {
            cfg = TrackSettings{};
            cfg.cells.fill(-1);
            cfg.velocities.fill(10.0f);
        }
        // Classic 4-track groove: A=four-on-the-floor kick, B=backbeat snare, C=8th hats, D=syncopated perc
        for (int s = 0; s < 16; ++s) {
            if (s % 4 == 0)
                m_settings[0].cells[static_cast<size_t>(s)] = 1;
            if (s == 4 || s == 12)
                m_settings[1].cells[static_cast<size_t>(s)] = 1;
            if (s % 2 == 0) {
                m_settings[2].cells[static_cast<size_t>(s)] = 1;
                m_settings[2].velocities[static_cast<size_t>(s)] = (s % 4 == 0) ? 9.0f : 6.0f;
            }
            if (s == 3 || s == 10 || s == 14)
                m_settings[3].cells[static_cast<size_t>(s)] = 1;
        }
    }

    int64_t m_fallback;
    int64_t m_hold;
    std::array<TrackSettings, kTracks> m_settings{};
    std::array<TrackState, kTracks> m_tracks{};
    std::array<int, kTracks> m_positions{};
    int64_t m_frame = 0;
    int64_t m_lastClockSample = -1;
    int64_t m_measuredPeriod = 0;
    int64_t m_clockLedEnd = 0;
    int64_t m_resetLedEnd = 0;
    int m_fillFirst = -1;
    int m_fillLast = -1;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_filling = false;
};

// ---------------------------------------------------------------------------
// CHANGES - Harmonic Chord-Progression & Melodic Motion Sequencer
// ---------------------------------------------------------------------------
class ChangesModule : public CoreModuleBase {
public:
    ChangesModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("changes"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))) {}

    void process() override {
        static const int kScales[8][7] = {
            {0, 2, 4, 5, 7, 9, 11}, // 0: Major
            {0, 2, 3, 5, 7, 9, 10}, // 1: Dorian
            {0, 1, 3, 5, 7, 8, 10}, // 2: Phrygian
            {0, 2, 4, 6, 7, 9, 11}, // 3: Lydian
            {0, 2, 4, 5, 7, 9, 10}, // 4: Mixolydian
            {0, 2, 3, 5, 7, 8, 10}, // 5: Natural Minor
            {0, 2, 3, 5, 7, 8, 11}, // 6: Harmonic Minor
            {0, 2, 3, 5, 7, 9, 11}, // 7: Melodic Minor
        };
        static const int kProgs[8][4] = {
            {0, 0, 0, 0}, // 0: Static I
            {0, 3, 4, 0}, // 1: I - IV - V - I
            {0, 5, 3, 4}, // 2: I - vi - IV - V
            {0, 4, 5, 3}, // 3: I - V - vi - IV
            {5, 3, 0, 4}, // 4: vi - IV - I - V
            {0, 5, 1, 4}, // 5: I - vi - ii - V
            {1, 4, 0, 5}, // 6: ii - V - I - vi
            {0, 6, 5, 4}, // 7: Andalusian
        };
        static const int kMotions[8][4] = {
            {0, 2, 4, 6}, {0, 4, 2, 6}, {6, 4, 2, 0}, {0, 2, 6, 4},
            {2, 4, 6, 0}, {4, 2, 0, 6}, {0, 6, 4, 2}, {2, 0, 4, 6},
        };

        const int reqKey = static_cast<int>(clampVal(std::round(param(QStringLiteral("key"))), 0.0, 11.0));
        const int reqScale = static_cast<int>(clampVal(std::round(param(QStringLiteral("scale"))), 0.0, 7.0));
        const int reqChanges = static_cast<int>(clampVal(std::round(param(QStringLiteral("changes"))), 0.0, 7.0));
        const int reqMotion = static_cast<int>(clampVal(std::round(param(QStringLiteral("motion"))), 0.0, 7.0));
        const int reqDiv = std::clamp(static_cast<int>(std::round(param(QStringLiteral("chordDiv")))), 1, 8);
        const bool rstBtn = param(QStringLiteral("resetAction")) >= 0.5;
        if (rstBtn && !m_lastResetBtn)
            m_pendingReset = true;
        m_lastResetBtn = rstBtn;

        if (!m_hydrated) {
            m_actKey = reqKey;
            m_actScale = reqScale;
            m_actChanges = reqChanges;
            m_actMotion = reqMotion;
            m_actDiv = reqDiv;
            m_hydrated = true;
        }

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *keyCv = m_inputs[QStringLiteral("keyCV")].data();
        const float *chgCv = m_inputs[QStringLiteral("changesCV")].data();
        float *pitchOut = m_outputs[QStringLiteral("pitch")].data();
        float *rootOut = m_outputs[QStringLiteral("root")].data();
        float *chgOut = m_outputs[QStringLiteral("change")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_pendingReset = true;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            if (cHigh && !m_lastClock) {
                if (m_pendingReset) {
                    m_step = 0;
                    m_pendingReset = false;
                }
                const int cycleLen = 16 * m_actDiv;
                if (m_step >= cycleLen)
                    m_step = 0;
                if (m_step == 0) {
                    m_actKey = reqKey;
                    m_actScale = reqScale;
                    m_actChanges = static_cast<int>(clampVal(
                        std::round(reqChanges + clampVal(finiteOr(chgCv[i]), -5.0, 5.0) * (7.0 / 5.0)), 0.0, 7.0));
                    m_actMotion = reqMotion;
                    m_actDiv = reqDiv;
                }

                const int chordSteps = 4 * m_actDiv;
                m_chordSlot = (m_step / chordSteps) & 3;
                const int subStep = m_step & 3;
                if (m_step % chordSteps == 0)
                    m_changeLeft = m_pulseWidth;

                const int rootDeg = kProgs[m_actChanges][m_chordSlot];
                const int rawDeg = rootDeg + kMotions[m_actMotion][subStep];
                const int noteDeg = rawDeg % 7;
                const int octShift = rawDeg / 7;

                const double baseKeyV = static_cast<double>(m_actKey) / 12.0 + clampVal(finiteOr(keyCv[i]), -5.0, 5.0);
                m_rootCv = baseKeyV + static_cast<double>(kScales[m_actScale][rootDeg]) / 12.0;
                m_pitchCv = baseKeyV + static_cast<double>(kScales[m_actScale][noteDeg] + octShift * 12) / 12.0;
                m_step = (m_step + 1) % (16 * m_actDiv);
            }
            m_lastClock = cHigh;

            pitchOut[i] = static_cast<float>(m_pitchCv);
            rootOut[i] = static_cast<float>(m_rootCv);
            chgOut[i] = m_changeLeft > 0 ? 10.0f : 0.0f;
            if (m_changeLeft > 0) --m_changeLeft;
        }

        const bool diverged = (reqKey != m_actKey) || (reqScale != m_actScale)
                              || (reqChanges != m_actChanges) || (reqMotion != m_actMotion)
                              || (reqDiv != m_actDiv);
        static const QString kChordLeds[4] = {
            QStringLiteral("chord1"), QStringLiteral("chord2"), QStringLiteral("chord3"), QStringLiteral("chord4")
        };
        for (int c = 0; c < 4; ++c)
            m_leds[kChordLeds[c]] = (c == m_chordSlot) ? 1.0 : 0.0;
        m_leds[QStringLiteral("pending")] = (m_pendingReset || diverged) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_chordSlot = 0;
        m_pitchCv = 0.0;
        m_rootCv = 0.0;
        m_changeLeft = 0;
        m_hydrated = false;
        m_pendingReset = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastResetBtn = false;
    }

private:
    int m_pulseWidth;
    int m_step = 0;
    int m_chordSlot = 0;
    int m_actKey = 0, m_actScale = 0, m_actChanges = 1, m_actMotion = 0, m_actDiv = 1;
    double m_pitchCv = 0.0;
    double m_rootCv = 0.0;
    int m_changeLeft = 0;
    bool m_hydrated = false;
    bool m_pendingReset = false;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_lastResetBtn = false;
};

// ---------------------------------------------------------------------------
// REFRAIN - Seeded Evolving 4-Lane Macro Phrase Sequencer (16 Clocks/Cell)
// ---------------------------------------------------------------------------
class RefrainModule : public CoreModuleBase {
public:
    static constexpr int kClocksPerCell = 16;

    RefrainModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("refrain"), ui, false, sr, bs) {
        regenerate(0);
    }

    void process() override {
        const int seedKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("seed"))), 0.0, 65535.0));
        const int reqLength = static_cast<int>(clampVal(std::round(param(QStringLiteral("length"))), 1.0, 8.0));
        const int amount = static_cast<int>(clampVal(std::round(param(QStringLiteral("amount"))), 1.0, 8.0));
        const double chance = clampVal(param(QStringLiteral("chance")), 0.0, 100.0) / 100.0;
        const bool anchorSw = param(QStringLiteral("anchor")) >= 0.5;
        const bool mutKey = param(QStringLiteral("mutateKey")) >= 0.5;
        const bool mutHarm = param(QStringLiteral("mutateHarm")) >= 0.5;
        const bool mutEnergy = param(QStringLiteral("mutateEnergy")) >= 0.5;
        const bool mutMod = param(QStringLiteral("mutateMod")) >= 0.5;
        const bool mutBtn = param(QStringLiteral("mutate")) >= 0.5;
        const bool recBtn = param(QStringLiteral("recall")) >= 0.5;

        if (!m_hydrated) {
            m_activeLength = reqLength;
            m_lastSeedKnob = seedKnob;
            regenerate(seedKnob);
            m_hydrated = true;
        }
        if (seedKnob != m_lastSeedKnob) {
            m_lastSeedKnob = seedKnob;
            m_seedKnobChanged = true;
        }
        if (mutBtn && !m_lastMutBtn) m_queuedMutate = true;
        m_lastMutBtn = mutBtn;
        if (recBtn && !m_lastRecBtn && m_hasAnchor) m_queuedRecall = true;
        m_lastRecBtn = recBtn;

        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *seedCv = m_inputs[QStringLiteral("seedCV")].data();
        const float *mutTrig = m_inputs[QStringLiteral("mutateTrig")].data();
        const float *recTrig = m_inputs[QStringLiteral("recallTrig")].data();
        const float *holdIn = m_inputs[QStringLiteral("hold")].data();

        float *outKey = m_outputs[QStringLiteral("key")].data();
        float *outHarm = m_outputs[QStringLiteral("harm")].data();
        float *outEnergy = m_outputs[QStringLiteral("energy")].data();
        float *outMod = m_outputs[QStringLiteral("mod")].data();

        bool mutated = false;
        bool seedPending = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const int effSeed = ((seedKnob + static_cast<int>(std::lround(clampVal(finiteOr(seedCv[i]), -5.0, 5.0) * 12.0))) % 65536 + 65536) % 65536;
            if (effSeed != m_currentSeed)
                seedPending = true;

            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_pendingReset = true;
            m_lastReset = rHigh;

            const bool mHigh = std::isfinite(mutTrig[i]) && mutTrig[i] >= 1.0f;
            if (mHigh && !m_lastMutTrig) m_queuedMutate = true;
            m_lastMutTrig = mHigh;

            const bool rcHigh = std::isfinite(recTrig[i]) && recTrig[i] >= 1.0f;
            if (rcHigh && !m_lastRecTrig && m_hasAnchor) m_queuedRecall = true;
            m_lastRecTrig = rcHigh;

            const bool held = anchorSw || (std::isfinite(holdIn[i]) && holdIn[i] >= 1.0f);
            if (held && !m_wasHeld) {
                m_anchorCells = m_cells;
                m_hasAnchor = true;
            }
            m_wasHeld = held;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] > 2.5f;
            if (cHigh && !m_lastClock) {
                if (m_pendingReset) {
                    m_cell = 0;
                    m_substep = 0;
                    m_pendingReset = false;
                } else {
                    ++m_substep;
                    if (m_substep >= kClocksPerCell) {
                        m_substep = 0;
                        const bool wrapped = (m_cell + 1 >= m_activeLength);
                        if (wrapped) {
                            m_cell = 0;
                            m_activeLength = reqLength;
                        } else {
                            ++m_cell;
                        }
                        bool deliberate = false;
                        if (effSeed != m_currentSeed && (!held || m_seedKnobChanged)) {
                            regenerate(effSeed);
                            m_seedKnobChanged = false;
                            deliberate = true;
                        }
                        if (m_queuedRecall && m_hasAnchor) {
                            m_cells = m_anchorCells;
                            m_queuedRecall = false;
                            deliberate = true;
                        }
                        if (m_queuedMutate) {
                            mutateCells(amount, mutKey, mutHarm, mutEnergy, mutMod);
                            m_queuedMutate = false;
                            mutated = true;
                            deliberate = true;
                        }
                        if (wrapped && !held && !deliberate && m_rng.nextUnit() < chance) {
                            mutateCells(amount, mutKey, mutHarm, mutEnergy, mutMod);
                            mutated = true;
                        }
                    }
                }
            }
            m_lastClock = cHigh;

            const Cell &c = m_cells[static_cast<size_t>(m_cell % std::max(1, m_activeLength))];
            outKey[i] = static_cast<float>(c.key / 12.0);
            outHarm[i] = static_cast<float>(c.harm * 0.25);
            outEnergy[i] = static_cast<float>(c.energy * 0.25);
            outMod[i] = static_cast<float>(c.mod * 0.25);
        }

        static const QString kCellLeds[8] = {
            QStringLiteral("cell1"), QStringLiteral("cell2"), QStringLiteral("cell3"), QStringLiteral("cell4"),
            QStringLiteral("cell5"), QStringLiteral("cell6"), QStringLiteral("cell7"), QStringLiteral("cell8")
        };
        const int activeCell = m_cell % std::max(1, m_activeLength);
        for (int c = 0; c < 8; ++c)
            m_leds[kCellLeds[c]] = (c == activeCell) ? 1.0 : 0.0;
        m_leds[QStringLiteral("substep")] = (m_substep & 1) ? 1.0 : 0.0;
        m_leds[QStringLiteral("anchor")] = m_hasAnchor ? 1.0 : 0.0;
        m_leds[QStringLiteral("pending")] = (m_pendingReset || m_queuedMutate || m_queuedRecall || reqLength != m_activeLength) ? 1.0 : 0.0;
        m_leds[QStringLiteral("seedPending")] = seedPending ? 1.0 : 0.0;
        m_leds[QStringLiteral("mutation")] = mutated ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_cell = 0;
        m_substep = 0;
        m_hydrated = false;
        m_hasAnchor = false;
        m_wasHeld = false;
        m_seedKnobChanged = false;
        m_pendingReset = false;
        m_queuedMutate = false;
        m_queuedRecall = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastMutTrig = false;
        m_lastRecTrig = false;
        m_lastMutBtn = false;
        m_lastRecBtn = false;
    }

private:
    struct Cell {
        int key = 0;
        int harm = 10;
        int energy = 0;
        int mod = 0;
    };

    static int reflectStep(int val, int delta, int lo, int hi) {
        int next = val + delta;
        if (next > hi) next = hi - (next - hi);
        if (next < lo) next = lo + (lo - next);
        return std::clamp(next, lo, hi);
    }

    void regenerate(int seed) {
        m_currentSeed = seed;
        m_rng.reseed(seed);
        for (int i = 0; i < 8; ++i) {
            m_cells[static_cast<size_t>(i)] = {
                static_cast<int>(m_rng.bounded(25)) - 12,
                static_cast<int>(m_rng.bounded(21)),
                static_cast<int>(m_rng.bounded(41)) - 20,
                static_cast<int>(m_rng.bounded(41)) - 20,
            };
        }
    }

    void mutateCells(int count, bool doKey, bool doHarm, bool doEnergy, bool doMod) {
        const int len = std::clamp(m_activeLength, 1, 8);
        std::array<int, 8> order = {0, 1, 2, 3, 4, 5, 6, 7};
        for (int i = len - 1; i > 0; --i) {
            const int j = static_cast<int>(m_rng.bounded(static_cast<uint32_t>(i + 1)));
            std::swap(order[static_cast<size_t>(i)], order[static_cast<size_t>(j)]);
        }
        const int picks = std::min(count, len);
        auto randDelta = [this](int maxD) {
            const int mag = 1 + static_cast<int>(m_rng.bounded(static_cast<uint32_t>(maxD)));
            return (m_rng.bounded(2) == 0) ? -mag : mag;
        };
        for (int n = 0; n < picks; ++n) {
            Cell &c = m_cells[static_cast<size_t>(order[static_cast<size_t>(n)])];
            if (doKey) c.key = reflectStep(c.key, randDelta(4), -12, 12);
            if (doHarm) c.harm = reflectStep(c.harm, randDelta(3), 0, 20);
            if (doEnergy) c.energy = reflectStep(c.energy, randDelta(4), -20, 20);
            if (doMod) c.mod = reflectStep(c.mod, randDelta(4), -20, 20);
        }
    }

    Pcg32 m_rng{0};
    std::array<Cell, 8> m_anchorCells{};
    std::array<Cell, 8> m_cells{};
    int m_currentSeed = -1;
    int m_lastSeedKnob = -1;
    int m_activeLength = 8;
    int m_cell = 0;
    int m_substep = 0;
    bool m_hydrated = false;
    bool m_hasAnchor = false;
    bool m_wasHeld = false;
    bool m_seedKnobChanged = false;
    bool m_pendingReset = false;
    bool m_queuedMutate = false;
    bool m_queuedRecall = false;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_lastMutTrig = false;
    bool m_lastRecTrig = false;
    bool m_lastMutBtn = false;
    bool m_lastRecBtn = false;
};

} // namespace

void appendSequencerModules(QList<ModuleDefinition> &out) {
    // ARP
    {
        UiContract ui;
        ui.leds = {QStringLiteral("step")};
        ui.knobs = {
            makeKnob(QStringLiteral("root"), QStringLiteral("Root"), 0.0, 11.0, 0.0, 1.0),
            makeKnob(QStringLiteral("chord"), QStringLiteral("Chord"), 0.0, 12.0, 1.0, 1.0),
            makeKnob(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, 3.0, 0.0, 1.0),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("octaves"), QStringLiteral("Oct"), 1.0, {1.0, 2.0},
                       {QStringLiteral("1"), QStringLiteral("2")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("rootCV"), QStringLiteral("Root"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("chordCV"), QStringLiteral("Chrd"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("cv"), QStringLiteral("V/Oct"), SignalType::Cv, false, -5.0, 7.83333333),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("arp");
        def.name = QStringLiteral("ARP");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ArpModule>(ui, sr, bs); };
        out.append(def);
    }

    // EUCLID
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 1.0, 16.0, 8.0, 1.0),
            makeKnob(QStringLiteral("hits"), QStringLiteral("Hits"), 0.0, 16.0, 3.0, 1.0),
            makeKnob(QStringLiteral("rotate"), QStringLiteral("Rot"), 0.0, 15.0, 0.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("lenCV"), QStringLiteral("Len"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("hitsCV"), QStringLiteral("Hits"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("euclid");
        def.name = QStringLiteral("EUCLID");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<EuclidModule>(ui, sr, bs); };
        out.append(def);
    }

    // TURING
    {
        UiContract ui;
        for (int b = 0; b < 8; ++b)
            ui.leds.append(QStringLiteral("bit%1").arg(b));
        ui.knobs = {
            makeKnob(QStringLiteral("lock"), QStringLiteral("Lock"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("scale"), QStringLiteral("Scale"), 0.0, 1.0, 0.8),
            makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 0.0, 7.0, 5.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("lockCV"), QStringLiteral("CV"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("cv"), QStringLiteral("CV"), SignalType::Cv, false, 0.0, 5.0),
            makePort(QStringLiteral("pulse"), QStringLiteral("Pulse"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("turing");
        def.name = QStringLiteral("TURING");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<TuringModule>(ui, sr, bs); };
        out.append(def);
    }

    // SEQ-SW
    {
        UiContract ui;
        ui.leds = {QStringLiteral("stage1"), QStringLiteral("stage2"),
                   QStringLiteral("stage3"), QStringLiteral("stage4")};
        ui.knobs = {
            makeKnob(QStringLiteral("steps"), QStringLiteral("Steps"), 2.0, 4.0, 4.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("commonIn"), QStringLiteral("Com I"), SignalType::Any, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("in1"), QStringLiteral("In1"), SignalType::Any, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In2"), SignalType::Any, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("in3"), QStringLiteral("In3"), SignalType::Any, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("in4"), QStringLiteral("In4"), SignalType::Any, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("commonOut"), QStringLiteral("Com O"), SignalType::Any, false, -5.0, 5.0),
            makePort(QStringLiteral("out1"), QStringLiteral("Out1"), SignalType::Any, false, -5.0, 5.0),
            makePort(QStringLiteral("out2"), QStringLiteral("Out2"), SignalType::Any, false, -5.0, 5.0),
            makePort(QStringLiteral("out3"), QStringLiteral("Out3"), SignalType::Any, false, -5.0, 5.0),
            makePort(QStringLiteral("out4"), QStringLiteral("Out4"), SignalType::Any, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("seq-switch");
        def.name = QStringLiteral("SEQ-SW");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SeqSwitchModule>(ui, sr, bs); };
        out.append(def);
    }

    // PROB SEQ
    {
        UiContract ui;
        for (int s = 1; s <= 8; ++s)
            ui.leds.append(QStringLiteral("step%1").arg(s));
        ui.leds.append({QStringLiteral("hit"), QStringLiteral("miss"),
                        QStringLiteral("eoc"), QStringLiteral("pending")});
        ui.knobs = {
            makeKnob(QStringLiteral("seed"), QStringLiteral("Seed"), 0.0, 65535.0, 0.0, 1.0),
            makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 1.0, 8.0, 8.0, 1.0),
            makeKnob(QStringLiteral("fallbackBpm"), QStringLiteral("BPM"), 30.0, 300.0, 120.0, 1.0),
        };
        ui.state = {
            StateDef{QStringLiteral("steps"), defaultProbSeqStepsJson(), {}},
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("fill"), QStringLiteral("Fill"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("probabilityCv"), QStringLiteral("Prob"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("eoc"), QStringLiteral("EOC"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("prob-seq");
        def.name = QStringLiteral("PROB SEQ");
        def.hp = 14;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ProbSeqModule>(ui, sr, bs); };
        out.append(def);
    }

    // GATE SEQ
    {
        UiContract ui;
        ui.leds = {QStringLiteral("clock"), QStringLiteral("reset"),
                   QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("d")};
        ui.knobs = {
            makeKnob(QStringLiteral("fillFirst"), QStringLiteral("Fill 1"), 1.0, 64.0, 1.0, 1.0),
            makeKnob(QStringLiteral("fillLast"), QStringLiteral("Fill 2"), 1.0, 64.0, 1.0, 1.0),
        };
        ui.buttons = {
            makeButton(QStringLiteral("fill"), QStringLiteral("Fill"), 0.0, true, true),
        };
        ui.state = {
            StateDef{QStringLiteral("pattern"), defaultGateSeqPatternJson(), {}},
            StateDef{QStringLiteral("presets"), defaultGateSeqPresetsJson(), {}},
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("CLK"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("RST"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("a"), QStringLiteral("A"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("b"), QStringLiteral("B"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("c"), QStringLiteral("C"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("d"), QStringLiteral("D"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("velA"), QStringLiteral("VA"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("velB"), QStringLiteral("VB"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("velC"), QStringLiteral("VC"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("velD"), QStringLiteral("VD"), SignalType::Cv, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("gate-seq");
        def.name = QStringLiteral("GATE SEQ");
        def.hp = 16;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<GateSeqModule>(ui, sr, bs); };
        out.append(def);
    }

    // CHANGES
    {
        UiContract ui;
        ui.leds = {QStringLiteral("chord1"), QStringLiteral("chord2"),
                   QStringLiteral("chord3"), QStringLiteral("chord4"), QStringLiteral("pending")};
        ui.knobs = {
            makeKnob(QStringLiteral("key"), QStringLiteral("Key"), 0.0, 11.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("scale"), QStringLiteral("Scale"), 0.0, 7.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("changes"), QStringLiteral("Chgs"), 0.0, 7.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("motion"), QStringLiteral("Motn"), 0.0, 7.0, 0.0, 1.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("chordDiv"), QStringLiteral("Hold"), 1.0, {1.0, 2.0, 4.0, 8.0},
                       {QStringLiteral("1x"), QStringLiteral("2x"), QStringLiteral("4x"), QStringLiteral("8x")}),
        };
        ui.buttons = {
            makeButton(QStringLiteral("resetAction"), QStringLiteral("Rst"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("keyCV"), QStringLiteral("Key"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("changesCV"), QStringLiteral("Chg"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("pitch"), QStringLiteral("Pitch"), SignalType::Cv, false, -6.0, 7.91666667),
            makePort(QStringLiteral("root"), QStringLiteral("Root"), SignalType::Cv, false, -5.0, 6.83333333),
            makePort(QStringLiteral("change"), QStringLiteral("Chg"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("changes");
        def.name = QStringLiteral("CHANGES");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-nine");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ChangesModule>(ui, sr, bs); };
        out.append(def);
    }

    // REFRAIN
    {
        UiContract ui;
        for (int c = 1; c <= 8; ++c)
            ui.leds.append(QStringLiteral("cell%1").arg(c));
        ui.leds.append({QStringLiteral("substep"), QStringLiteral("anchor"),
                        QStringLiteral("pending"), QStringLiteral("seedPending"), QStringLiteral("mutation")});
        ui.knobs = {
            makeKnob(QStringLiteral("seed"), QStringLiteral("Seed"), 0.0, 65535.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 1.0, 8.0, 4.0, 1.0, true),
            makeKnob(QStringLiteral("amount"), QStringLiteral("Amt"), 1.0, 8.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("chance"), QStringLiteral("Chnc"), 0.0, 100.0, 20.0, 1.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("anchor"), QStringLiteral("Hold"), 0.0, {0.0, 1.0}),
        };
        ui.buttons = {
            makeButton(QStringLiteral("mutateKey"), QStringLiteral("Key"), 1.0, true, false),
            makeButton(QStringLiteral("mutateHarm"), QStringLiteral("Harm"), 1.0, true, false),
            makeButton(QStringLiteral("mutateEnergy"), QStringLiteral("Enrg"), 1.0, true, false),
            makeButton(QStringLiteral("mutateMod"), QStringLiteral("Mod"), 1.0, true, false),
            makeButton(QStringLiteral("mutate"), QStringLiteral("Mut"), 0.0, true, true),
            makeButton(QStringLiteral("recall"), QStringLiteral("Rcl"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("seedCV"), QStringLiteral("Seed"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("mutateTrig"), QStringLiteral("Mut"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("recallTrig"), QStringLiteral("Rcl"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("hold"), QStringLiteral("Hold"), SignalType::Gate, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("key"), QStringLiteral("Key"), SignalType::Cv, false, -1.0, 1.0),
            makePort(QStringLiteral("harm"), QStringLiteral("Harm"), SignalType::Cv, false, 0.0, 5.0),
            makePort(QStringLiteral("energy"), QStringLiteral("Enrg"), SignalType::Cv, false, -5.0, 5.0),
            makePort(QStringLiteral("mod"), QStringLiteral("Mod"), SignalType::Cv, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("refrain");
        def.name = QStringLiteral("REFRAIN");
        def.hp = 12;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("sequencer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<RefrainModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
