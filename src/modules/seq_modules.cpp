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
// ARP - 13-Chord Arpeggiator (Up / Down / UpDown / Random, 1-2 Octaves)
// ---------------------------------------------------------------------------
class ArpModule : public CoreModuleBase {
public:
    ArpModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("arp"), ui, false, sr, bs),
          m_rng(2025),
          m_gateWidth(std::max(4, static_cast<int>(sr * 0.04))) {}

    void process() override {
        static const std::array<std::vector<int>, 13> kChords = {{
            {0, 4, 7},          // 0: Major
            {0, 3, 7},          // 1: Minor
            {0, 4, 7, 11},      // 2: Maj7
            {0, 3, 7, 10},      // 3: Min7
            {0, 4, 7, 10},      // 4: Dom7
            {0, 3, 6},          // 5: Dim
            {0, 4, 8},          // 6: Aug
            {0, 2, 7},          // 7: Sus2
            {0, 5, 7},          // 8: Sus4
            {0, 7, 12},         // 9: Power
            {0, 2, 4, 7, 9},    // 10: PentMaj
            {0, 3, 5, 7, 10},   // 11: PentMin
            {0, 4, 7, 11, 14},  // 12: Maj9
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

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset) {
                m_step = 0;
                m_dir = 1;
            }
            m_lastReset = rHigh;

            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                const int cIdx = static_cast<int>(
                    clampVal(std::round(chordKnob + finiteOr(chordCv[i]) * 2.4), 0.0, 12.0));
                const auto &notes = kChords[static_cast<size_t>(cIdx)];
                const int total = static_cast<int>(notes.size()) * octaves;

                if (mode == 0) {
                    m_step = (m_step + 1) % total;
                } else if (mode == 1) {
                    m_step = (m_step - 1 + total) % total;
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

                const int deg = m_step % static_cast<int>(notes.size());
                const int oct = m_step / static_cast<int>(notes.size());
                const double semi = static_cast<double>(rootKnob + notes[static_cast<size_t>(deg)] + oct * 12);
                m_currentCv = clampVal(semi / 12.0 + finiteOr(rootCv[i]), -5.0, 7.83333333);
                m_gateLeft = m_gateWidth;
            }
            m_lastTrig = tHigh;

            cvOut[i] = static_cast<float>(m_currentCv);
            gateOut[i] = m_gateLeft > 0 ? 10.0f : 0.0f;
            if (m_gateLeft > 0)
                --m_gateLeft;
        }

        m_leds[QStringLiteral("step")] = m_gateLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = 0;
        m_dir = 1;
        m_currentCv = 0.0;
        m_gateLeft = 0;
        m_lastTrig = false;
        m_lastReset = false;
    }

private:
    Pcg32 m_rng;
    int m_gateWidth;
    int m_step = 0;
    int m_dir = 1;
    double m_currentCv = 0.0;
    int m_gateLeft = 0;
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
            if (rHigh && !m_lastReset)
                m_step = 0;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                const int len = static_cast<int>(
                    clampVal(std::round(lenKnob + finiteOr(lenCv[i]) * 1.6), 1.0, 16.0));
                const int hits = static_cast<int>(
                    clampVal(std::round(hitsKnob + finiteOr(hitsCv[i]) * 1.6), 0.0, static_cast<double>(len)));
                const int idx = ((m_step - rotate) % len + len) % len;
                // Classic Euclidean Bresenham distribution
                const bool hit = hits > 0 && (((idx * hits) % len) < hits);
                if (hit)
                    m_pulseLeft = m_pulseWidth;
                m_step = (m_step + 1) % len;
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
        m_step = 0;
        m_pulseLeft = 0;
        m_lastClock = false;
        m_lastReset = false;
    }

private:
    int m_pulseWidth;
    int m_step = 0;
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
          m_rng(1984),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.01))) {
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
                const double lock = clampVal(lockKnob + finiteOr(lockCv[i]) * 0.1, 0.0, 1.0);
                uint16_t bit = (m_reg >> (loopLen - 1)) & 1u;
                // lock == 1 -> fully locked loop, lock == 0 -> inverted double-length loop, 0.5 -> random
                if (lock < 0.02) {
                    bit ^= 1u;
                } else if (lock < 0.98) {
                    const double flipProb = 1.0 - std::abs(lock * 2.0 - 1.0);
                    if (m_rng.nextUnit() < flipProb * 0.5)
                        bit ^= 1u;
                }
                m_reg = static_cast<uint16_t>(((m_reg << 1u) | bit) & 0xFFFFu);
                const uint8_t dac = static_cast<uint8_t>(m_reg & 0xFFu);
                m_cv = (static_cast<double>(dac) / 255.0) * 5.0 * scale;
                if (bit)
                    m_pulseLeft = m_pulseWidth;
            }
            m_lastClock = cHigh;

            cvOut[i] = static_cast<float>(m_cv);
            pulseOut[i] = m_pulseLeft > 0 ? 10.0f : 0.0f;
            if (m_pulseLeft > 0)
                --m_pulseLeft;
        }

        for (int b = 0; b < 8; ++b)
            m_leds[QStringLiteral("bit%1").arg(b)] = ((m_reg >> b) & 1u) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_reg = 0b1011001011010101u;
        m_cv = 0.0;
        m_pulseLeft = 0;
        m_lastClock = false;
    }

private:
    Pcg32 m_rng;
    int m_pulseWidth;
    uint16_t m_reg = 0xB2D5u;
    double m_cv = 0.0;
    int m_pulseLeft = 0;
    bool m_lastClock = false;
};

// ---------------------------------------------------------------------------
// SEQ-SW - 4-Stage Bidirectional Sequential Switch (4->1 & 1->4)
// ---------------------------------------------------------------------------
class SeqSwitchModule : public CoreModuleBase {
public:
    SeqSwitchModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("seq-switch"), ui, false, sr, bs) {
        m_leds[QStringLiteral("stage1")] = 1.0;
    }

    void process() override {
        const int steps = static_cast<int>(clampVal(std::round(param(QStringLiteral("steps"))), 2.0, 4.0));
        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();
        const float *comIn = m_inputs[QStringLiteral("commonIn")].data();
        const float *ins[4] = {
            m_inputs[QStringLiteral("in1")].data(),
            m_inputs[QStringLiteral("in2")].data(),
            m_inputs[QStringLiteral("in3")].data(),
            m_inputs[QStringLiteral("in4")].data(),
        };
        float *comOut = m_outputs[QStringLiteral("commonOut")].data();
        float *outs[4] = {
            m_outputs[QStringLiteral("out1")].data(),
            m_outputs[QStringLiteral("out2")].data(),
            m_outputs[QStringLiteral("out3")].data(),
            m_outputs[QStringLiteral("out4")].data(),
        };

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_stage = 0;
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock)
                m_stage = (m_stage + 1) % steps;
            m_lastClock = cHigh;

            const int st = m_stage % steps;
            comOut[i] = static_cast<float>(finiteOr(ins[st][i]));
            const float cv = static_cast<float>(finiteOr(comIn[i]));
            for (int k = 0; k < 4; ++k)
                outs[k][i] = (k == st) ? cv : 0.0f;
        }

        for (int k = 0; k < 4; ++k)
            m_leds[QStringLiteral("stage%1").arg(k + 1)] = (k == (m_stage % steps)) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_stage = 0;
        m_lastClock = false;
        m_lastReset = false;
        m_leds[QStringLiteral("stage1")] = 1.0;
    }

private:
    int m_stage = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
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
                const int roll = static_cast<int>(m_rng.nextUint32() % 100u);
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

        for (int s = 0; s < kStepCount; ++s)
            m_leds[QStringLiteral("step%1").arg(s + 1)] = (s == m_step && s < m_activeLength) ? 1.0 : 0.0;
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

    GateSeqModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("gate-seq"), ui, false, sr, bs),
          m_gateWidth(std::max(4, static_cast<int>(sr * 0.025))) {
        initDefaultPatterns();
    }

    bool setGateVelocity(int track, int step, double velocity) override {
        if (track < 0 || track >= kTracks || step < 0 || step >= kSteps)
            return false;
        const double clamped = clampVal(velocity, 0.0, 10.0);
        m_velocities[static_cast<size_t>(track * kSteps + step)].store(static_cast<float>(clamped),
                                                                       std::memory_order_relaxed);
        m_cells[static_cast<size_t>(track * kSteps + step)].store(clamped > 0.0 ? 1 : 0,
                                                                  std::memory_order_relaxed);
        return true;
    }

    void setStateParam(const QString &id, const QJsonValue &value) override {
        if (id != QStringLiteral("pattern") || !value.isArray())
            return;
        const QJsonArray arr = value.toArray();
        for (int t = 0; t < kTracks && t < arr.size(); ++t) {
            if (!arr.at(t).isObject())
                continue;
            const QJsonObject tr = arr.at(t).toObject();
            const QJsonArray cells = tr.value(QStringLiteral("cells")).toArray();
            const QJsonArray vels = tr.value(QStringLiteral("velocities")).toArray();
            for (int s = 0; s < kSteps; ++s) {
                const size_t idx = static_cast<size_t>(t * kSteps + s);
                if (s < cells.size() && cells.at(s).isDouble())
                    m_cells[idx].store(cells.at(s).toDouble() > 0.0 ? 1 : 0, std::memory_order_relaxed);
                if (s < vels.size() && vels.at(s).isDouble())
                    m_velocities[idx].store(static_cast<float>(clampVal(vels.at(s).toDouble(), 0.0, 10.0)),
                                            std::memory_order_relaxed);
            }
        }
    }

    void process() override {
        const bool fillHold = param(QStringLiteral("fill")) >= 0.5;
        const int fillFirst = static_cast<int>(clampVal(std::round(param(QStringLiteral("fillFirst"))), 1.0, 64.0));
        const int fillLast = static_cast<int>(clampVal(std::round(param(QStringLiteral("fillLast"))), 1.0, 64.0));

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

        bool clkFlash = false;
        bool rstFlash = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset) {
                m_step = -1;
                rstFlash = true;
            }
            m_lastReset = rHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                m_step = (m_step + 1) % 16;
                clkFlash = true;
                const int oneBased = m_step + 1;
                const bool inFillRange = (fillFirst <= fillLast)
                                             ? (oneBased >= fillFirst && oneBased <= fillLast)
                                             : (oneBased >= fillFirst || oneBased <= fillLast);
                for (int t = 0; t < kTracks; ++t) {
                    const size_t idx = static_cast<size_t>(t * kSteps + m_step);
                    const bool active = m_cells[idx].load(std::memory_order_relaxed) > 0
                                        || (fillHold && inFillRange);
                    if (active) {
                        m_gateLeft[static_cast<size_t>(t)] = m_gateWidth;
                        m_currentVel[static_cast<size_t>(t)] = m_velocities[idx].load(std::memory_order_relaxed);
                    }
                }
            }
            m_lastClock = cHigh;

            for (int t = 0; t < kTracks; ++t) {
                gateOuts[t][i] = m_gateLeft[static_cast<size_t>(t)] > 0 ? 10.0f : 0.0f;
                velOuts[t][i] = m_currentVel[static_cast<size_t>(t)];
                if (m_gateLeft[static_cast<size_t>(t)] > 0)
                    --m_gateLeft[static_cast<size_t>(t)];
            }
        }

        m_leds[QStringLiteral("clock")] = clkFlash ? 1.0 : 0.0;
        m_leds[QStringLiteral("reset")] = rstFlash ? 1.0 : 0.0;
        m_leds[QStringLiteral("a")] = m_gateLeft[0] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("b")] = m_gateLeft[1] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("c")] = m_gateLeft[2] > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("d")] = m_gateLeft[3] > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_step = -1;
        m_lastClock = false;
        m_lastReset = false;
        m_gateLeft.fill(0);
        m_currentVel.fill(10.0f);
    }

private:
    void initDefaultPatterns() {
        for (auto &c : m_cells)
            c.store(0, std::memory_order_relaxed);
        for (auto &v : m_velocities)
            v.store(10.0f, std::memory_order_relaxed);
        // Classic 4-track groove: A=four-on-the-floor kick, B=backbeat snare, C=8th hats, D=syncopated perc
        for (int s = 0; s < 16; ++s) {
            if (s % 4 == 0)
                m_cells[static_cast<size_t>(0 * kSteps + s)].store(1, std::memory_order_relaxed);
            if (s == 4 || s == 12)
                m_cells[static_cast<size_t>(1 * kSteps + s)].store(1, std::memory_order_relaxed);
            if (s % 2 == 0) {
                m_cells[static_cast<size_t>(2 * kSteps + s)].store(1, std::memory_order_relaxed);
                m_velocities[static_cast<size_t>(2 * kSteps + s)].store((s % 4 == 0) ? 9.0f : 6.0f,
                                                                         std::memory_order_relaxed);
            }
            if (s == 3 || s == 10 || s == 14)
                m_cells[static_cast<size_t>(3 * kSteps + s)].store(1, std::memory_order_relaxed);
        }
        m_currentVel.fill(10.0f);
    }

    int m_gateWidth;
    std::array<std::atomic<int>, kTracks * kSteps> m_cells{};
    std::array<std::atomic<float>, kTracks * kSteps> m_velocities{};
    std::array<int, kTracks> m_gateLeft{};
    std::array<float, kTracks> m_currentVel{};
    int m_step = -1;
    bool m_lastClock = false;
    bool m_lastReset = false;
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
            {0, 2, 4, 5, 7, 9, 11}, // Major
            {0, 2, 3, 5, 7, 8, 10}, // Minor
            {0, 2, 3, 5, 7, 9, 10}, // Dorian
            {0, 1, 3, 5, 7, 8, 10}, // Phrygian
            {0, 2, 4, 6, 7, 9, 11}, // Lydian
            {0, 2, 4, 5, 7, 9, 10}, // Mixolydian
            {0, 2, 3, 5, 7, 8, 11}, // Harmonic Min
            {0, 2, 4, 7, 9, 12, 14} // Pentatonic
        };
        static const int kProgs[8][4] = {
            {0, 4, 5, 3}, // I - V - vi - IV
            {0, 5, 3, 4}, // I - vi - IV - V
            {1, 4, 0, 5}, // ii - V - I - vi
            {0, 3, 4, 0}, // I - IV - V - I
            {5, 3, 0, 4}, // vi - IV - I - V
            {0, 2, 3, 4}, // I - iii - IV - V
            {0, 6, 5, 4}, // Andalusian
            {0, 3, 1, 4}, // I - IV - ii - V
        };
        static const int kMotions[8][4] = {
            {0, 2, 4, 2}, {0, 4, 2, 7}, {4, 2, 0, 2}, {0, 2, 4, 6},
            {0, 0, 4, 4}, {2, 4, 6, 4}, {0, 4, 7, 4}, {6, 4, 2, 0}
        };

        const int keyKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("key"))), 0.0, 11.0));
        const int scaleIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("scale"))), 0.0, 7.0));
        const int changesKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("changes"))), 0.0, 7.0));
        const int motionIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("motion"))), 0.0, 7.0));
        const int chordDiv = std::max(1, static_cast<int>(std::round(param(QStringLiteral("chordDiv")))));
        const bool rstBtn = param(QStringLiteral("resetAction")) >= 0.5;
        if (rstBtn && !m_lastResetBtn)
            m_pendingReset = true;
        m_lastResetBtn = rstBtn;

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

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                if (m_pendingReset) {
                    m_tick = 0;
                    m_pendingReset = false;
                }
                const int prevChord = m_chordSlot;
                m_chordSlot = (m_tick / chordDiv) & 3;
                const int subStep = m_tick & 3;
                if (m_chordSlot != prevChord)
                    m_changeLeft = m_pulseWidth;

                const int progIdx = static_cast<int>(
                    clampVal(std::round(changesKnob + finiteOr(chgCv[i]) * 1.4), 0.0, 7.0));
                const int keySemi = keyKnob + static_cast<int>(std::round(finiteOr(keyCv[i]) * 12.0));
                const int rootDeg = kProgs[progIdx][m_chordSlot];
                const int noteDeg = (rootDeg + kMotions[motionIdx][subStep]) % 7;
                const int octShift = (rootDeg + kMotions[motionIdx][subStep]) / 7;

                const int rootSemi = keySemi + kScales[scaleIdx][rootDeg];
                const int pitchSemi = keySemi + kScales[scaleIdx][noteDeg] + octShift * 12;
                m_rootCv = clampVal(static_cast<double>(rootSemi) / 12.0, -5.0, 6.83333333);
                m_pitchCv = clampVal(static_cast<double>(pitchSemi) / 12.0, -6.0, 7.91666667);
                ++m_tick;
            }
            m_lastClock = cHigh;

            pitchOut[i] = static_cast<float>(m_pitchCv);
            rootOut[i] = static_cast<float>(m_rootCv);
            chgOut[i] = m_changeLeft > 0 ? 10.0f : 0.0f;
            if (m_changeLeft > 0)
                --m_changeLeft;
        }

        for (int c = 0; c < 4; ++c)
            m_leds[QStringLiteral("chord%1").arg(c + 1)] = (c == m_chordSlot) ? 1.0 : 0.0;
        m_leds[QStringLiteral("pending")] = m_pendingReset ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_tick = 0;
        m_chordSlot = 0;
        m_pitchCv = 0.0;
        m_rootCv = 0.0;
        m_changeLeft = 0;
        m_pendingReset = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastResetBtn = false;
    }

private:
    int m_pulseWidth;
    int m_tick = 0;
    int m_chordSlot = 0;
    double m_pitchCv = 0.0;
    double m_rootCv = 0.0;
    int m_changeLeft = 0;
    bool m_pendingReset = false;
    bool m_lastClock = false;
    bool m_lastReset = false;
    bool m_lastResetBtn = false;
};

// ---------------------------------------------------------------------------
// REFRAIN - Seeded Evolving 4-Lane Macro Phrase Sequencer (Key/Harm/Energy/Mod)
// ---------------------------------------------------------------------------
class RefrainModule : public CoreModuleBase {
public:
    RefrainModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("refrain"), ui, false, sr, bs) {
        regenerate(0);
    }

    void process() override {
        const int seedKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("seed"))), 0.0, 65535.0));
        const int length = static_cast<int>(clampVal(std::round(param(QStringLiteral("length"))), 1.0, 8.0));
        const int amount = static_cast<int>(clampVal(std::round(param(QStringLiteral("amount"))), 1.0, 8.0));
        const double chance = clampVal(param(QStringLiteral("chance")), 0.0, 100.0) / 100.0;
        const bool anchor = param(QStringLiteral("anchor")) >= 0.5;
        const bool mutKey = param(QStringLiteral("mutateKey")) >= 0.5;
        const bool mutHarm = param(QStringLiteral("mutateHarm")) >= 0.5;
        const bool mutEnergy = param(QStringLiteral("mutateEnergy")) >= 0.5;
        const bool mutMod = param(QStringLiteral("mutateMod")) >= 0.5;
        const bool mutBtn = param(QStringLiteral("mutate")) >= 0.5;
        const bool recBtn = param(QStringLiteral("recall")) >= 0.5;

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

        if (mutBtn && !m_lastMutBtn)
            mutateCells(amount, mutKey, mutHarm, mutEnergy, mutMod);
        m_lastMutBtn = mutBtn;

        if (recBtn && !m_lastRecBtn)
            m_cells = m_anchorCells;
        m_lastRecBtn = recBtn;

        bool mutated = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const int effSeed = std::clamp(seedKnob + static_cast<int>(std::round(finiteOr(seedCv[i]) * 100.0)),
                                           0, 65535);
            if (effSeed != m_currentSeed)
                regenerate(effSeed);

            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_pendingReset = true;
            m_lastReset = rHigh;

            const bool mHigh = std::isfinite(mutTrig[i]) && mutTrig[i] >= 1.0f;
            if (mHigh && !m_lastMutTrig) {
                mutateCells(amount, mutKey, mutHarm, mutEnergy, mutMod);
                mutated = true;
            }
            m_lastMutTrig = mHigh;

            const bool rcHigh = std::isfinite(recTrig[i]) && recTrig[i] >= 1.0f;
            if (rcHigh && !m_lastRecTrig)
                m_cells = m_anchorCells;
            m_lastRecTrig = rcHigh;

            const bool held = anchor || (std::isfinite(holdIn[i]) && holdIn[i] >= 1.0f);
            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClock) {
                if (m_pendingReset) {
                    m_cell = 0;
                    m_pendingReset = false;
                } else {
                    m_cell = (m_cell + 1) % length;
                    if (m_cell == 0 && !held && m_rng.nextUnit() < chance) {
                        mutateCells(amount, mutKey, mutHarm, mutEnergy, mutMod);
                        mutated = true;
                    }
                }
            }
            m_lastClock = cHigh;

            const Cell &c = m_cells[static_cast<size_t>(m_cell % length)];
            outKey[i] = static_cast<float>(c.key);
            outHarm[i] = static_cast<float>(c.harm);
            outEnergy[i] = static_cast<float>(c.energy);
            outMod[i] = static_cast<float>(c.mod);
        }

        for (int c = 0; c < 8; ++c)
            m_leds[QStringLiteral("cell%1").arg(c + 1)] = (c == (m_cell % length)) ? 1.0 : 0.0;
        m_leds[QStringLiteral("substep")] = (m_cell & 1) ? 1.0 : 0.0;
        m_leds[QStringLiteral("anchor")] = anchor ? 1.0 : 0.0;
        m_leds[QStringLiteral("pending")] = m_pendingReset ? 1.0 : 0.0;
        m_leds[QStringLiteral("seedPending")] = 0.0;
        m_leds[QStringLiteral("mutation")] = mutated ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_cell = 0;
        m_pendingReset = false;
        m_lastClock = false;
        m_lastReset = false;
        m_lastMutTrig = false;
        m_lastRecTrig = false;
        m_lastMutBtn = false;
        m_lastRecBtn = false;
        m_cells = m_anchorCells;
    }

private:
    struct Cell {
        double key = 0.0;
        double harm = 2.5;
        double energy = 0.0;
        double mod = 0.0;
    };

    void regenerate(int seed) {
        m_currentSeed = seed;
        m_rng.reseed(seed + 101);
        for (int i = 0; i < 8; ++i) {
            m_anchorCells[static_cast<size_t>(i)] = {
                std::round(m_rng.nextBipolar() * 12.0) / 12.0,
                m_rng.nextUnit() * 5.0,
                m_rng.nextBipolar() * 5.0,
                m_rng.nextBipolar() * 5.0,
            };
        }
        m_cells = m_anchorCells;
    }

    void mutateCells(int count, bool doKey, bool doHarm, bool doEnergy, bool doMod) {
        for (int n = 0; n < count; ++n) {
            const size_t idx = static_cast<size_t>(m_rng.bounded(8));
            if (doKey)
                m_cells[idx].key = std::round(m_rng.nextBipolar() * 12.0) / 12.0;
            if (doHarm)
                m_cells[idx].harm = m_rng.nextUnit() * 5.0;
            if (doEnergy)
                m_cells[idx].energy = m_rng.nextBipolar() * 5.0;
            if (doMod)
                m_cells[idx].mod = m_rng.nextBipolar() * 5.0;
        }
    }

    Pcg32 m_rng;
    std::array<Cell, 8> m_anchorCells{};
    std::array<Cell, 8> m_cells{};
    int m_currentSeed = -1;
    int m_cell = 0;
    bool m_pendingReset = false;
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
