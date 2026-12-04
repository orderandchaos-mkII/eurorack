#include "dsp.h"
#include "midiservice.h"

#include <array>

namespace eurorack {

namespace {

// Base helper implementing the DspModule contract for built-in core modules.
class CoreModuleBase : public DspModule {
public:
    CoreModuleBase(const QString &typeId, const UiContract &ui, bool audioOutput, int sampleRate, int blockSize)
        : DspModule(sampleRate, blockSize),
          m_typeId(typeId),
          m_ui(ui),
          m_audioOutput(audioOutput) {
        for (const ControlDef &p : m_ui.knobs)
            m_params.insert(p.param, p.defaultValue);
        for (const ControlDef &p : m_ui.switches)
            m_params.insert(p.param, p.defaultValue);
        for (const ControlDef &p : m_ui.buttons)
            m_params.insert(p.param, p.defaultValue);
        for (const PortDef &raw : m_ui.inputs) {
            PortDef p = PluginRegistry::normalizePort(raw, true);
            m_inputs.insert(p.port, std::vector<float>(static_cast<size_t>(blockSize),
                                                       static_cast<float>(p.normalVoltage)));
        }
        for (const PortDef &raw : m_ui.outputs) {
            PortDef p = PluginRegistry::normalizePort(raw, false);
            m_outputs.insert(p.port, std::vector<float>(static_cast<size_t>(blockSize), 0.0f));
        }
        for (const QString &led : m_ui.leds)
            m_leds.insert(led, 0.0);
    }

    QString typeId() const override { return m_typeId; }
    bool isAudioOutput() const override { return m_audioOutput; }

    bool hasParam(const QString &id) const override { return m_params.contains(id); }
    QHash<QString, double> allParams() const override { return m_params; }

    void setParam(const QString &id, double value) override {
        auto applyFrom = [&](const QList<ControlDef> &list) -> bool {
            for (const ControlDef &ctrl : list) {
                if (ctrl.param != id)
                    continue;
                double clamped = clampVal(finiteOr(value, ctrl.defaultValue), ctrl.min, ctrl.max);
                if (ctrl.step > 0.0)
                    clamped = std::round((clamped - ctrl.min) / ctrl.step) * ctrl.step + ctrl.min;
                m_params.insert(id, clampVal(clamped, ctrl.min, ctrl.max));
                return true;
            }
            return false;
        };
        if (applyFrom(m_ui.knobs) || applyFrom(m_ui.switches) || applyFrom(m_ui.buttons))
            return;
    }

    double param(const QString &id) const override { return m_params.value(id, 0.0); }

    float *inputBuffer(const QString &port) override {
        auto it = m_inputs.find(port);
        return it != m_inputs.end() ? it.value().data() : nullptr;
    }

    int inputBufferLength(const QString &port) const override {
        auto it = m_inputs.constFind(port);
        return it != m_inputs.constEnd() ? static_cast<int>(it.value().size()) : 0;
    }

    const float *outputBuffer(const QString &port) const override {
        auto it = m_outputs.constFind(port);
        return it != m_outputs.constEnd() ? it.value().data() : nullptr;
    }

    int outputBufferLength(const QString &port) const override {
        auto it = m_outputs.constFind(port);
        return it != m_outputs.constEnd() ? static_cast<int>(it.value().size()) : 0;
    }

    QHash<QString, double> leds() const override { return m_leds; }
    double ledValue(const QString &ledId) const override { return m_leds.value(ledId, 0.0); }

    void resetBaseBuffers() {
        for (const PortDef &raw : m_ui.inputs) {
            PortDef p = PluginRegistry::normalizePort(raw, true);
            auto &buf = m_inputs[p.port];
            std::fill(buf.begin(), buf.end(), static_cast<float>(p.normalVoltage));
        }
        for (auto it = m_outputs.begin(); it != m_outputs.end(); ++it)
            std::fill(it.value().begin(), it.value().end(), 0.0f);
        for (auto it = m_leds.begin(); it != m_leds.end(); ++it)
            it.value() = 0.0;
    }

protected:
    QString m_typeId;
    UiContract m_ui;
    bool m_audioOutput = false;
    QHash<QString, double> m_params;
    QHash<QString, std::vector<float>> m_inputs;
    QHash<QString, std::vector<float>> m_outputs;
    QHash<QString, double> m_leds;
};

// 1. CLK - Voltage Controlled Clock Generator (0.1 Hz to 10 kHz exponential)
class ClkModule : public CoreModuleBase {
public:
    ClkModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("clk"), ui, false, sr, bs),
          m_maxPulseWidth(std::max(1, static_cast<int>(std::floor(0.01 * sr)))),
          m_ledHoldSamples(std::max(1, static_cast<int>(std::round(0.05 * sr)))) {}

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

// 2. SEQ - 8 Step Analog Sequencer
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
            m_rngState = m_rngState * 1664525u + 1013904223u;
            m_currentStep = static_cast<int>((m_rngState >> 16) % static_cast<uint32_t>(seqLength));
            break;
        default:
            m_currentStep = (m_currentStep + 1) % seqLength;
            break;
        }
    }

    int m_currentStep = 0;
    bool m_lastClock = false;
    bool m_lastReset = false;
    int m_pendulumDir = 1;
    int m_playsOnStep = 1;
    int m_lastDirection = -1;
    uint32_t m_rngState = 0x51a7b3c9u;
};

// 3. VCO - CEM3340 PolyBLEP Analog Oscillator (±5V outputs)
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

// 4. VCF - 24dB/oct Transistor Ladder Filter
class VcfModule : public CoreModuleBase {
public:
    VcfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vcf"), ui, false, sr, bs),
          m_cutoffSlew(sr, 2.0) {}

    void process() override {
        double cutoffKnob = clampVal(param(QStringLiteral("cutoff")), 0.0, 1.0);
        double cutoffHz = 20.0 * std::pow(1000.0, cutoffKnob);
        double baseRes = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);

        const float *audioIn = m_inputs[QStringLiteral("audio")].data();
        const float *cutoffCV = m_inputs[QStringLiteral("cutoffCV")].data();
        const float *resCV = m_inputs[QStringLiteral("resCV")].data();
        float *lpf = m_outputs[QStringLiteral("lpf")].data();
        float *bpf = m_outputs[QStringLiteral("bpf")].data();
        float *hpf = m_outputs[QStringLiteral("hpf")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            double cvMod = clampVal(finiteOr(cutoffCV[i]), 0.0, 5.0) / 5.0;
            double modulatedHz = cutoffHz * std::pow(4.0, cvMod);
            double res = clampVal(baseRes + finiteOr(resCV[i]) / 10.0, 0.0, 1.1);
            double k = res * 4.0;

            double cutoffSmooth = m_cutoffSlew.process(modulatedHz);
            double fc = clampVal(cutoffSmooth / m_sampleRate, 0.0001, 0.45);
            double g = std::tan(kPi * fc);
            double G = g / (1.0 + g);

            double compensation = 1.0 + k * 0.5;
            double input = (finiteOr(audioIn[i]) / 5.0) * compensation;
            if (res >= 0.98 && !m_selfOscSeeded) {
                input += 1e-9;
                m_selfOscSeeded = true;
            } else if (res < 0.9) {
                m_selfOscSeeded = false;
            }

            double feedback = std::isfinite(m_delay[3]) ? m_delay[3] : 0.0;
            double u = input - std::tanh(feedback * k);

            for (int p = 0; p < 4; ++p) {
                double prevStage = (p == 0) ? u : m_stage[static_cast<size_t>(p - 1)];
                double prevDelay = std::isfinite(m_delay[static_cast<size_t>(p)])
                                       ? m_delay[static_cast<size_t>(p)]
                                       : 0.0;
                double v = G * (prevStage - prevDelay);
                double nextStage = v + prevDelay;
                double nextDelay = nextStage + v;
                m_stage[static_cast<size_t>(p)] = std::isfinite(nextStage) ? quietVal(nextStage) : 0.0;
                m_delay[static_cast<size_t>(p)] = std::isfinite(nextDelay) ? quietVal(nextDelay) : 0.0;
            }

            lpf[i] = static_cast<float>(softLimitVoltage(m_stage[3] * 5.0, 5.0));
            bpf[i] = static_cast<float>(softLimitVoltage((m_stage[1] - m_stage[3]) * 5.0, 5.0));
            hpf[i] = static_cast<float>(softLimitVoltage((u - m_stage[1]) * 5.0, 5.0));
        }

        m_leds[QStringLiteral("cutoff")] = cutoffKnob;
    }

    void reset() override {
        resetBaseBuffers();
        m_stage.fill(0.0);
        m_delay.fill(0.0);
        m_cutoffSlew.reset(0.0);
        m_selfOscSeeded = false;
    }

private:
    std::array<double, 4> m_stage{};
    std::array<double, 4> m_delay{};
    SlewFilter m_cutoffSlew;
    bool m_selfOscSeeded = false;
};

// 5. ADSR - 4-Stage Envelope Generator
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

// 6. VCA - Dual DC-Coupled Linear VCA
class VcaModule : public CoreModuleBase {
public:
    VcaModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vca"), ui, false, sr, bs),
          m_cv1Slew(sr, 3.0),
          m_cv2Slew(sr, 3.0),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {
        m_cv1Slew.reset(5.0);
        m_cv2Slew.reset(5.0);
    }

    void process() override {
        double g1 = clampVal(param(QStringLiteral("ch1Gain")), 0.0, 1.0);
        double g2 = clampVal(param(QStringLiteral("ch2Gain")), 0.0, 1.0);
        const float *in1 = m_inputs[QStringLiteral("ch1In")].data();
        const float *cv1 = m_inputs[QStringLiteral("ch1CV")].data();
        const float *in2 = m_inputs[QStringLiteral("ch2In")].data();
        const float *cv2 = m_inputs[QStringLiteral("ch2CV")].data();
        float *out1 = m_outputs[QStringLiteral("ch1Out")].data();
        float *out2 = m_outputs[QStringLiteral("ch2Out")].data();

        double pk1 = 0.0;
        double pk2 = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            double cv1Gain = clampVal(m_cv1Slew.process(finiteOr(cv1[i], 5.0)), 0.0, 5.0) / 5.0;
            double cv2Gain = clampVal(m_cv2Slew.process(finiteOr(cv2[i], 5.0)), 0.0, 5.0) / 5.0;
            double s1 = finiteOr(in1[i]) * g1 * cv1Gain;
            double s2 = finiteOr(in2[i]) * g2 * cv2Gain;
            out1[i] = static_cast<float>(s1);
            out2[i] = static_cast<float>(s2);
            pk1 = std::max(pk1, std::abs(s1));
            pk2 = std::max(pk2, std::abs(s2));
        }

        m_leds[QStringLiteral("ch1")] =
            clampVal(std::max(pk1 / 5.0, m_leds[QStringLiteral("ch1")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("ch2")] =
            clampVal(std::max(pk2 / 5.0, m_leds[QStringLiteral("ch2")] * m_ledDecay), 0.0, 1.0);
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("ch1CV") && !m_cv1Connected) {
            m_cv1Connected = true;
            m_cv1Slew.reset(0.0);
        } else if (port == QStringLiteral("ch2CV") && !m_cv2Connected) {
            m_cv2Connected = true;
            m_cv2Slew.reset(0.0);
        }
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("ch1CV") && m_cv1Connected) {
            m_cv1Connected = false;
            m_cv1Slew.reset(5.0);
        } else if (port == QStringLiteral("ch2CV") && m_cv2Connected) {
            m_cv2Connected = false;
            m_cv2Slew.reset(5.0);
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_cv1Slew.reset(m_cv1Connected ? 0.0 : 5.0);
        m_cv2Slew.reset(m_cv2Connected ? 0.0 : 5.0);
    }

private:
    SlewFilter m_cv1Slew;
    SlewFilter m_cv2Slew;
    double m_ledDecay;
    bool m_cv1Connected = false;
    bool m_cv2Connected = false;
};

// 7. MIDI-CV - Monophonic MIDI to CV/Gate/Velocity/Mod Converter
class MidiCvModule : public CoreModuleBase {
public:
    MidiCvModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-cv"), ui, false, sr, bs),
          m_retriggerLength(std::max(1, static_cast<int>(std::floor(0.005 * sr)))) {}

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        float *pitchOut = m_outputs[QStringLiteral("pitch")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();
        float *velOut = m_outputs[QStringLiteral("velocity")].data();
        float *modOut = m_outputs[QStringLiteral("mod")].data();

        if (!m_midi) {
            std::fill(pitchOut, pitchOut + m_blockSize, 0.0f);
            std::fill(gateOut, gateOut + m_blockSize, 0.0f);
            std::fill(velOut, velOut + m_blockSize, 0.0f);
            std::fill(modOut, modOut + m_blockSize, 0.0f);
            m_leds[QStringLiteral("gate")] = 0.0;
            return;
        }

        const int channel = static_cast<int>(clampVal(std::floor(param(QStringLiteral("channel"))), 0.0, 15.0));
        const int transpose = static_cast<int>(clampVal(std::floor(param(QStringLiteral("transpose"))), -24.0, 24.0));
        const double bendRange = clampVal(param(QStringLiteral("bendRange")), 0.0, 12.0);
        const bool legato = param(QStringLiteral("legato")) > 0.5;

        const auto &events = m_midi->blockNoteEvents(channel);
        size_t eventIdx = 0;

        const double bendSemitones = (clampVal(m_midi->pitchBend(channel), -8192.0, 8192.0) / 8192.0) * bendRange;
        const double modCV = (clampVal(m_midi->modWheel(channel), 0.0, 127.0) / 127.0) * 10.0;

        for (int i = 0; i < m_blockSize; ++i) {
            while (eventIdx < events.size() && events[eventIdx].sampleOffset <= i) {
                const MidiNoteEvent &ev = events[eventIdx++];
                if (ev.isNoteOn) {
                    const int note = std::clamp(ev.note, 0, 127);
                    const int vel = std::clamp(ev.velocity, 0, 127);
                    if (m_heldCount < kMaxHeld) {
                        m_heldNotes[static_cast<size_t>(m_heldCount)] = note;
                        m_heldVels[static_cast<size_t>(m_heldCount)] = vel;
                        ++m_heldCount;
                    } else {
                        for (int s = 1; s < kMaxHeld; ++s) {
                            m_heldNotes[static_cast<size_t>(s - 1)] = m_heldNotes[static_cast<size_t>(s)];
                            m_heldVels[static_cast<size_t>(s - 1)] = m_heldVels[static_cast<size_t>(s)];
                        }
                        m_heldNotes[kMaxHeld - 1] = note;
                        m_heldVels[kMaxHeld - 1] = vel;
                    }
                    const bool wasPlaying = m_currentNote >= 0;
                    m_currentNote = note;
                    m_currentVelocity = vel;
                    if (!legato || !wasPlaying)
                        m_retriggerSamples = m_retriggerLength;
                    m_gateHigh = true;
                } else {
                    int idx = -1;
                    for (int s = 0; s < m_heldCount; ++s) {
                        if (m_heldNotes[static_cast<size_t>(s)] == ev.note) {
                            idx = s;
                            break;
                        }
                    }
                    if (idx >= 0) {
                        for (int s = idx + 1; s < m_heldCount; ++s) {
                            m_heldNotes[static_cast<size_t>(s - 1)] = m_heldNotes[static_cast<size_t>(s)];
                            m_heldVels[static_cast<size_t>(s - 1)] = m_heldVels[static_cast<size_t>(s)];
                        }
                        --m_heldCount;
                    }
                    if (ev.note == m_currentNote) {
                        if (m_heldCount > 0) {
                            m_currentNote = m_heldNotes[static_cast<size_t>(m_heldCount - 1)];
                            m_currentVelocity = m_heldVels[static_cast<size_t>(m_heldCount - 1)];
                            m_gateHigh = true;
                        } else {
                            m_currentNote = -1;
                            m_currentVelocity = 0;
                            m_gateHigh = false;
                        }
                    }
                }
            }

            const double noteWithTrans = m_currentNote >= 0 ? static_cast<double>(m_currentNote + transpose) : 60.0;
            const double pitchCV = (noteWithTrans - 60.0 + bendSemitones) / 12.0;
            pitchOut[i] = static_cast<float>(m_currentNote >= 0 ? pitchCV : 0.0);

            if (m_retriggerSamples > 0) {
                gateOut[i] = 0.0f;
                --m_retriggerSamples;
            } else {
                gateOut[i] = m_gateHigh ? 10.0f : 0.0f;
            }
            velOut[i] = static_cast<float>((static_cast<double>(m_currentVelocity) / 127.0) * 10.0);
            modOut[i] = static_cast<float>(modCV);
        }

        m_leds[QStringLiteral("gate")] = m_gateHigh ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_currentNote = -1;
        m_currentVelocity = 0;
        m_heldCount = 0;
        m_gateHigh = false;
        m_retriggerSamples = 0;
    }

private:
    static constexpr int kMaxHeld = 128;
    MidiService *m_midi = nullptr;
    int m_retriggerLength;
    int m_currentNote = -1;
    int m_currentVelocity = 0;
    std::array<int, kMaxHeld> m_heldNotes{};
    std::array<int, kMaxHeld> m_heldVels{};
    int m_heldCount = 0;
    bool m_gateHigh = false;
    int m_retriggerSamples = 0;
};

// 8. OUT - Stereo Audio Output Sink & Peak Meter
class OutModule : public CoreModuleBase {
public:
    OutModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("out"), ui, true, sr, bs) {}

    void process() override {
        const float *inL = m_inputs[QStringLiteral("L")].data();
        const float *inR = m_inputs[QStringLiteral("R")].data();
        double peakL = 0.0;
        double peakR = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            peakL = std::max(peakL, std::abs(finiteOr(inL[i])));
            peakR = std::max(peakR, std::abs(finiteOr(inR[i])));
        }
        m_leds[QStringLiteral("L")] = clampVal(peakL / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("R")] = clampVal(peakR / 5.0, 0.0, 1.0);
    }

    void reset() override { resetBaseBuffers(); }
};

PortDef makePort(const QString &id, const QString &label, SignalType signal, bool isInput,
                 double minV, double maxV, double normalV = 0.0) {
    PortDef p;
    p.id = id;
    p.label = label;
    p.port = id;
    p.signal = signal;
    p.hasExplicitVoltage = true;
    p.minVoltage = minV;
    p.maxVoltage = maxV;
    p.normalVoltage = isInput ? normalV : 0.0;
    return p;
}

} // namespace

PluginManifest corePluginManifest() {
    PluginManifest manifest;
    manifest.id = QStringLiteral("core");
    manifest.name = QStringLiteral("Core Eurorack");
    manifest.version = QStringLiteral("1.0.0");
    manifest.apiVersion = kPluginApiVersion;
    manifest.patchVersion = 1;

    // CLK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("clock")};
        ui.knobs = {{QStringLiteral("rate"), QStringLiteral("Rate"), QStringLiteral("rate"),
                     ControlKind::Knob, 0.0, 1.0, 0.3, 0.0, {}, {}, false}};
        ui.switches = {{QStringLiteral("pause"), QStringLiteral("Pause"), QStringLiteral("pause"),
                        ControlKind::Switch, 0.0, 1.0, 0.0, 1.0, {0.0, 1.0},
                        {QStringLiteral("Run"), QStringLiteral("Pause")}, false}};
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
        manifest.modules.append(def);
    }

    // SEQ
    {
        UiContract ui;
        for (int s = 1; s <= 8; ++s) {
            ui.leds.append(QStringLiteral("step%1").arg(s));
            ui.knobs.append({QStringLiteral("step%1").arg(s), QString::number(s),
                             QStringLiteral("step%1").arg(s), ControlKind::Knob,
                             0.0, 1.0, 0.0, 0.0, {}, {}, true});
            ui.buttons.append({QStringLiteral("gate%1").arg(s), QStringLiteral("G%1").arg(s),
                               QStringLiteral("gate%1").arg(s), ControlKind::Button,
                               0.0, 1.0, 1.0, 1.0, {0.0, 1.0}, {}, true});
        }
        ui.knobs.append({QStringLiteral("length"), QStringLiteral("Len"), QStringLiteral("length"),
                         ControlKind::Knob, 1.0, 8.0, 8.0, 1.0, {}, {}, true});
        ui.knobs.append({QStringLiteral("range"), QStringLiteral("Rng"), QStringLiteral("range"),
                         ControlKind::Knob, 0.0, 2.0, 1.0, 1.0, {},
                         {QStringLiteral("1V"), QStringLiteral("2V"), QStringLiteral("4V")}, true});
        ui.knobs.append({QStringLiteral("direction"), QStringLiteral("Dir"), QStringLiteral("direction"),
                         ControlKind::Knob, 0.0, 7.0, 0.0, 1.0, {},
                         {QStringLiteral("Up"), QStringLiteral("Down"), QStringLiteral("2xUp"),
                          QStringLiteral("2xDn"), QStringLiteral("Pend1"), QStringLiteral("2xP1"),
                          QStringLiteral("Pend2"), QStringLiteral("Rnd")}, true});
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
        manifest.modules.append(def);
    }

    // VCO
    {
        UiContract ui;
        ui.knobs = {
            {QStringLiteral("coarse"), QStringLiteral("Coarse"), QStringLiteral("coarse"),
             ControlKind::Knob, 0.0, 1.0, 0.4, 0.0, {}, {}, false},
            {QStringLiteral("fine"), QStringLiteral("Fine"), QStringLiteral("fine"),
             ControlKind::Knob, -6.0, 6.0, 0.0, 0.0, {}, {}, false},
            {QStringLiteral("glide"), QStringLiteral("Glide"), QStringLiteral("glide"),
             ControlKind::Knob, 0.0, 100.0, 5.0, 0.0, {}, {}, false},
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
        manifest.modules.append(def);
    }

    // VCF
    {
        UiContract ui;
        ui.leds = {QStringLiteral("cutoff")};
        ui.knobs = {
            {QStringLiteral("cutoff"), QStringLiteral("Freq"), QStringLiteral("cutoff"),
             ControlKind::Knob, 0.0, 1.0, 0.5, 0.0, {}, {}, false},
            {QStringLiteral("resonance"), QStringLiteral("Res"), QStringLiteral("resonance"),
             ControlKind::Knob, 0.0, 1.0, 0.3, 0.0, {}, {}, false},
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cutoffCV"), QStringLiteral("Freq"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("resCV"), QStringLiteral("Res"), SignalType::Cv, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("lpf"), QStringLiteral("LP"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("bpf"), QStringLiteral("BP"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("hpf"), QStringLiteral("HP"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("vcf");
        def.name = QStringLiteral("VCF");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("filter");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<VcfModule>(ui, sr, bs); };
        manifest.modules.append(def);
    }

    // ADSR
    {
        UiContract ui;
        ui.leds = {QStringLiteral("env")};
        ui.knobs = {
            {QStringLiteral("attack"), QStringLiteral("Atk"), QStringLiteral("attack"),
             ControlKind::Knob, 0.0, 1.0, 0.2, 0.0, {}, {}, false},
            {QStringLiteral("decay"), QStringLiteral("Dec"), QStringLiteral("decay"),
             ControlKind::Knob, 0.0, 1.0, 0.3, 0.0, {}, {}, false},
            {QStringLiteral("sustain"), QStringLiteral("Sus"), QStringLiteral("sustain"),
             ControlKind::Knob, 0.0, 1.0, 0.7, 0.0, {}, {}, false},
            {QStringLiteral("release"), QStringLiteral("Rel"), QStringLiteral("release"),
             ControlKind::Knob, 0.0, 1.0, 0.4, 0.0, {}, {}, false},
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
        manifest.modules.append(def);
    }

    // VCA
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            {QStringLiteral("ch1Gain"), QStringLiteral("Ch1"), QStringLiteral("ch1Gain"),
             ControlKind::Knob, 0.0, 1.0, 0.8, 0.0, {}, {}, false},
            {QStringLiteral("ch2Gain"), QStringLiteral("Ch2"), QStringLiteral("ch2Gain"),
             ControlKind::Knob, 0.0, 1.0, 0.8, 0.0, {}, {}, false},
        };
        ui.inputs = {
            makePort(QStringLiteral("ch1In"), QStringLiteral("In 1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("ch1CV"), QStringLiteral("CV 1"), SignalType::Cv, true, 0.0, 5.0, 5.0),
            makePort(QStringLiteral("ch2In"), QStringLiteral("In 2"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("ch2CV"), QStringLiteral("CV 2"), SignalType::Cv, true, 0.0, 5.0, 5.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("ch1Out"), QStringLiteral("Out1"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("ch2Out"), QStringLiteral("Out2"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("vca");
        def.name = QStringLiteral("VCA");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<VcaModule>(ui, sr, bs); };
        manifest.modules.append(def);
    }

    // MIDI-CV
    {
        UiContract ui;
        ui.leds = {QStringLiteral("gate")};
        ui.knobs = {
            {QStringLiteral("channel"), QStringLiteral("Chan"), QStringLiteral("channel"),
             ControlKind::Knob, 0.0, 15.0, 0.0, 1.0, {}, {}, false},
            {QStringLiteral("transpose"), QStringLiteral("Trans"), QStringLiteral("transpose"),
             ControlKind::Knob, -24.0, 24.0, 0.0, 1.0, {}, {}, false},
            {QStringLiteral("bendRange"), QStringLiteral("Bend"), QStringLiteral("bendRange"),
             ControlKind::Knob, 0.0, 12.0, 2.0, 1.0, {}, {}, false},
        };
        ui.switches = {
            {QStringLiteral("legato"), QStringLiteral("Legato"), QStringLiteral("legato"),
             ControlKind::Switch, 0.0, 1.0, 0.0, 1.0, {0.0, 1.0},
             {QStringLiteral("Retrig"), QStringLiteral("Legato")}, false},
        };
        ui.outputs = {
            makePort(QStringLiteral("pitch"), QStringLiteral("Pitch"), SignalType::Cv, false, -8.0, 103.0 / 12.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("velocity"), QStringLiteral("Vel"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("mod"), QStringLiteral("Mod"), SignalType::Cv, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("midi-cv");
        def.name = QStringLiteral("MIDI-CV");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("midi");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MidiCvModule>(ui, sr, bs); };
        manifest.modules.append(def);
    }

    // OUT (audio output sink)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("L"), QStringLiteral("R")};
        ui.knobs = {
            {QStringLiteral("volume"), QStringLiteral("Vol"), QStringLiteral("volume"),
             ControlKind::Knob, 0.0, 1.0, 0.8, 0.0, {}, {}, false},
        };
        ui.inputs = {
            makePort(QStringLiteral("L"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("R"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("out");
        def.name = QStringLiteral("OUT");
        def.hp = 3;
        def.role = ModuleRole::AudioOutput;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("output");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<OutModule>(ui, sr, bs); };
        manifest.modules.append(def);
    }

    return manifest;
}

bool registerCorePlugin(PluginRegistry &registry, QString *error) {
    return registry.registerPlugin(corePluginManifest(), error);
}

} // namespace eurorack
