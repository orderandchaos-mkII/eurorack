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
}

} // namespace eurorack
