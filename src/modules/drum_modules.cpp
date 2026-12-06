#include "core_modules.h"
#include "drum_synthesis.h"
#include "module_base.h"

#include <QJsonArray>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// KICK - Classic 808 / Beater Analog Bass Drum (Exact eurorack-js DSP)
// ---------------------------------------------------------------------------
class KickModule : public CoreModuleBase {
public:
    KickModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("kick"), ui, false, sr, bs),
          m_beaterDecay(std::exp(-4.5 / (0.012 * sr))),
          m_releaseDecay(std::exp(-4.5 / (0.002 * sr))),
          m_dcTracking(1.0 - std::exp(-2.0 * kPi * 8.0 / sr)),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        const bool selectedModel = param(QStringLiteral("model")) >= 0.5;
        bool modeled = m_hasHitModel ? m_hitModel : selectedModel;
        const double basePitch = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double decayParam = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double toneParam = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double clickParam = clampVal(param(QStringLiteral("click")), 0.0, 1.0);
        const double pitchSweepOctaves = clickParam * 4.0;

        const float *trigIn = m_inputs[QStringLiteral("trigger")].data();
        const float *pitchCvIn = m_inputs[QStringLiteral("pitchCV")].data();
        const float *decayCvIn = m_inputs[QStringLiteral("decayCV")].data();
        const float *toneCvIn = m_inputs[QStringLiteral("toneCV")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double trig = finiteOr(trigIn[i]);
            if (trig >= 1.0 && m_lastTrig < 1.0) {
                if (modeled != selectedModel)
                    m_dc = 0.0;
                modeled = m_hitModel = selectedModel;
                m_hasHitModel = true;
                m_velocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                if (m_velocity == 0.0)
                    m_dc = 0.0;
                m_beater = 1.0;
                m_released = (modeled && m_velocity > 0.0) ? m_previousOutput : 0.0;
                if (modeled)
                    m_antialias.reset();
                m_phase = 0.0;
                m_ampEnv = 1.0;
                m_pitchEnv = 1.0;

                const double decayCv = finiteOr(decayCvIn[i]) / 5.0;
                const double totalDecay = clampVal(decayParam + decayCv * 0.5, 0.05, 1.0);
                const double ampDecayMs = 20.0 + totalDecay * 480.0;
                m_ampDecayRate = std::exp(-4.5 / ((ampDecayMs * 0.001) * sr));
                const double pitchDecayMs = 5.0 + totalDecay * 95.0;
                m_pitchDecayRate = std::exp(-4.5 / ((pitchDecayMs * 0.001) * sr));
            }
            m_lastTrig = trig;

            const double pitchCv = clampVal(finiteOr(pitchCvIn[i]), -5.0, 5.0);
            const double baseFreq = 30.0 + basePitch * 120.0;
            const double freqWithCv = baseFreq * std::pow(2.0, pitchCv);
            const double pitchSweepMult = modeled
                ? (1.0 + clickParam * ((0.45 + 0.65 * m_velocity) * m_pitchEnv + (1.0 + 5.0 * m_velocity) * m_beater))
                : (1.0 + m_pitchEnv * pitchSweepOctaves);
            const double freq = std::min(freqWithCv * pitchSweepMult, sr * 0.45);

            const double phaseInc = (freq / sr) * kTwoPi;
            m_phase = std::fmod(m_phase + phaseInc, kTwoPi);
            double sample = std::sin(m_phase);

            const double toneCv = finiteOr(toneCvIn[i]) / 5.0;
            const double totalTone = clampVal(toneParam + toneCv * 0.5, 0.0, 1.0);
            if (modeled) {
                const double drive = 1.0 + totalTone * 4.0;
                const double halfWave = std::sin(m_phase - phaseInc * 0.5);
                sample = m_antialias.down(std::tanh(halfWave * drive), std::tanh(sample * drive)) / std::tanh(drive);
                m_beater *= m_beaterDecay;
            } else if (totalTone > 0.0) {
                const double drive = 1.0 + totalTone * 4.0;
                sample = std::tanh(sample * drive) / std::tanh(drive);
            }

            sample *= m_ampEnv;
            double volts = sample * 5.0 * m_velocity;
            if (modeled) {
                volts += m_released;
                m_dc += m_dcTracking * (volts - m_dc);
                volts = clampVal(volts - m_dc, -5.0, 5.0);
            }
            out[i] = static_cast<float>(volts);
            m_previousOutput = volts;
            m_released *= m_releaseDecay;
            if (std::abs(m_released) < 1e-9)
                m_released = 0.0;

            peak = std::max(peak, std::abs(volts));
            m_ampEnv *= m_ampDecayRate;
            m_pitchEnv *= m_pitchDecayRate;
            if (m_ampEnv < 1e-6) m_ampEnv = 0.0;
            if (m_pitchEnv < 1e-6) m_pitchEnv = 0.0;
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 10.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_antialias.reset();
        m_phase = 0.0;
        m_ampEnv = 0.0;
        m_pitchEnv = 0.0;
        m_beater = 0.0;
        m_released = 0.0;
        m_previousOutput = 0.0;
        m_velocity = 1.0;
        m_hasHitModel = false;
        m_hitModel = false;
        m_dc = 0.0;
        m_lastTrig = 0.0;
        m_ampDecayRate = 0.0;
        m_pitchDecayRate = 0.0;
    }

private:
    Oversampler2x m_antialias;
    double m_beaterDecay;
    double m_releaseDecay;
    double m_dcTracking;
    double m_ledDecay;
    double m_phase = 0.0;
    double m_ampEnv = 0.0;
    double m_pitchEnv = 0.0;
    double m_beater = 0.0;
    double m_released = 0.0;
    double m_previousOutput = 0.0;
    double m_velocity = 1.0;
    double m_dc = 0.0;
    double m_lastTrig = 0.0;
    double m_ampDecayRate = 0.0;
    double m_pitchDecayRate = 0.0;
    bool m_hasHitModel = false;
    bool m_hitModel = false;
};

// ---------------------------------------------------------------------------
// BD9 - 909 Club Bass Drum (Dual Sweep + 350Hz Scoop + 4x ADAA1 Saturator)
// ---------------------------------------------------------------------------
class Bd9Module : public CoreModuleBase {
public:
    Bd9Module(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("bd9"), ui, false, sr, bs),
          m_rng(909),
          m_clickRate(drumReleaseRate(0.012, sr)),
          m_joinRate(drumReleaseRate(0.0025, sr)),
          m_noiseRate(1.0 - std::exp((-2.0 * kPi * 1800.0) / sr)),
          m_ledRate(std::exp(-static_cast<double>(bs) / (0.05 * sr))) {
        m_scoop.setSampleRate(sr);
        m_scoop.tune(350.0, 0.85);
        m_output.setup(sr, 3.8);
        for (auto &s : m_slews)
            s.setup(sr, 8.0);
    }

    void process() override {
        const double targets[7] = {
            clampVal(param(QStringLiteral("pitch")), 0.0, 1.0),
            clampVal(param(QStringLiteral("decay")), 0.0, 1.0),
            clampVal(param(QStringLiteral("sweepAmt")), 0.0, 1.0),
            clampVal(param(QStringLiteral("sweepDecay")), 0.0, 1.0),
            clampVal(param(QStringLiteral("click")), 0.0, 1.0),
            clampVal(param(QStringLiteral("scoop")), 0.0, 1.0),
            clampVal(param(QStringLiteral("drive")), 0.0, 1.0),
        };

        const float *trigIn = m_inputs[QStringLiteral("trig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *dcyCvIn = m_inputs[QStringLiteral("decayCV")].data();
        const float *drvCvIn = m_inputs[QStringLiteral("driveCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        bool resting = (m_amplitude == 0.0 && m_click == 0.0 && m_retriggerTail == 0.0
                        && m_previousSample == 0.0 && m_scoop.silent() && m_output.silent());
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double pPitch = m_slews[0].process(targets[0]);
            const double pDecay = m_slews[1].process(targets[1]);
            const double pSweepAmt = m_slews[2].process(targets[2]);
            const double pSweepDcy = m_slews[3].process(targets[3]);
            const double pClick = m_slews[4].process(targets[4]);
            const double pScoop = m_slews[5].process(targets[5]);
            const double pDrive = m_slews[6].process(targets[6]);

            const double gate = finiteOr(trigIn[i]);
            const bool hit = (gate >= 1.0 && m_lastTrig < 1.0);
            m_lastTrig = gate;
            if (hit) {
                resting = false;
                m_velocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                m_phase = 0.0;
                m_amplitude = m_beaterPitch = m_bodyPitch = m_click = (m_velocity > 0.0) ? 1.0 : 0.0;
            }
            if (resting) {
                out[i] = 0.0f;
                continue;
            }

            const double decay = clampVal(pDecay + finiteOr(dcyCvIn[i]) / 5.0, 0.0, 1.0);
            const double drive = clampVal(pDrive + finiteOr(drvCvIn[i]) / 5.0, 0.0, 1.0);
            const double base = 25.0 * std::pow(4.8, pPitch) * std::pow(2.0, clampVal(finiteOr(vOctIn[i]), -5.0, 5.0));
            const double freq = std::min(
                0.42 * sr,
                base * (1.0 + pSweepAmt * (0.5 + 0.8 * m_velocity) * (3.5 * m_beaterPitch + 1.3 * m_bodyPitch)));

            const double angle = kTwoPi * m_phase;
            const double sine = std::sin(angle);
            const double third = clampVal((0.45 * sr - 3.0 * freq) / (0.05 * sr), 0.0, 1.0);
            const double fifth = clampVal((0.45 * sr - 5.0 * freq) / (0.05 * sr), 0.0, 1.0);
            const double triangle = 0.81 * (sine - (third * std::sin(3.0 * angle)) / 9.0
                                            + (fifth * std::sin(5.0 * angle)) / 25.0);

            double source = m_velocity * m_amplitude * (0.72 * sine + 0.28 * triangle);
            if (m_click > 0.0) {
                const double noise = static_cast<double>(m_rng.nextUint32()) / 2147483648.0 - 1.0;
                m_lowNoise += m_noiseRate * (noise - m_lowNoise);
                const double impulse = hit ? 1.0 : 0.0;
                source += m_velocity * m_click * pClick * (0.12 + 0.9 * m_velocity)
                          * (0.86 * (noise - m_lowNoise) + 0.7 * impulse);
            }

            if (hit)
                m_retriggerTail = (m_previousSample == 0.0) ? 0.0 : (m_previousSample - source);
            source += m_retriggerTail;
            m_previousSample = source;
            m_retriggerTail = drumClean(m_retriggerTail * m_joinRate);

            const double lowMid = m_scoop.process(source);
            const double shaped = source + (std::pow(10.0, (-9.0 * pScoop) / 20.0) - 1.0) * lowMid;
            const double volts = m_output.process(shaped, drive);
            out[i] = static_cast<float>(volts);
            peak = std::max(peak, std::abs(volts));

            m_phase += freq / sr;
            m_phase -= std::floor(m_phase);
            m_amplitude = drumEnvelope(m_amplitude, drumReleaseRate(0.1 * std::pow(22.0, decay), sr));
            m_beaterPitch = drumEnvelope(m_beaterPitch, drumReleaseRate(0.005 + 0.035 * pSweepDcy, sr));
            m_bodyPitch = drumEnvelope(m_bodyPitch, drumReleaseRate(0.025 + 0.26 * pSweepDcy, sr));
            m_click = drumEnvelope(m_click, m_clickRate);
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, drumClean(m_leds[QStringLiteral("active")] * m_ledRate)), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_rng.reseed(909);
        m_scoop.reset();
        m_output.reset();
        for (auto &s : m_slews)
            s.reset();
        m_phase = m_amplitude = m_beaterPitch = m_bodyPitch = 0.0;
        m_click = m_velocity = m_lastTrig = 0.0;
        m_previousSample = m_retriggerTail = m_lowNoise = 0.0;
    }

private:
    Pcg32 m_rng;
    DrumBandpass m_scoop;
    DrumOutput m_output;
    std::array<DrumSlew, 7> m_slews{};
    double m_clickRate;
    double m_joinRate;
    double m_noiseRate;
    double m_ledRate;
    double m_phase = 0.0;
    double m_amplitude = 0.0;
    double m_beaterPitch = 0.0;
    double m_bodyPitch = 0.0;
    double m_click = 0.0;
    double m_velocity = 0.0;
    double m_lastTrig = 0.0;
    double m_previousSample = 0.0;
    double m_retriggerTail = 0.0;
    double m_lowNoise = 0.0;
};

// ---------------------------------------------------------------------------
// SNARE - Classic / Shell Analog Snare Drum (Exact eurorack-js DSP)
// ---------------------------------------------------------------------------
class SnareModule : public CoreModuleBase {
public:
    SnareModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("snare"), ui, false, sr, bs),
          m_wireHp(1.0 - std::exp(-2.0 * kPi * 1800.0 / sr)),
          m_wireLp(1.0 - std::exp(-2.0 * kPi * 5000.0 / sr)),
          m_stickRate(std::exp(-4.5 / (0.0025 * sr))),
          m_dcTracking(1.0 - std::exp(-2.0 * kPi * 8.0 / sr)),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))),
          m_noiseTracking(1.0 - std::pow(0.85, 44100.0 / sr)) {}

    void process() override {
        const bool selectedModel = param(QStringLiteral("model")) >= 0.5;
        bool modeled = m_hasHitModel ? m_hitModel : selectedModel;
        const double snapParam = clampVal(param(QStringLiteral("snap")), 0.0, 1.0);
        const double decayParam = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double pitchParam = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);

        const float *trigIn = m_inputs[QStringLiteral("trigger")].data();
        const float *pitchCvIn = m_inputs[QStringLiteral("pitchCV")].data();
        const float *dcyCvIn = m_inputs[QStringLiteral("decayCV")].data();
        const float *snapCvIn = m_inputs[QStringLiteral("snapCV")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double trig = finiteOr(trigIn[i]);
            if (trig >= 1.0 && m_lastTrig < 1.0) {
                if (modeled != selectedModel) {
                    m_antialias.reset();
                    m_dc = 0.0;
                    m_wireLow = m_wireHigh = 0.0;
                }
                modeled = m_hitModel = selectedModel;
                m_hasHitModel = true;
                m_velocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                if (m_velocity == 0.0)
                    m_dc = 0.0;
                m_overtonePhase = m_stickPhase = 0.0;
                m_stick = m_overtone = 1.0;
                m_phase = 0.0;
                m_ampEnv = 1.0;
                m_noiseEnv = 1.0;

                const double decayCv = finiteOr(dcyCvIn[i]) / 5.0;
                const double totalDecay = clampVal(decayParam + decayCv * 0.5, 0.05, 1.0);
                const double ampDecayMs = 30.0 + totalDecay * 270.0;
                m_ampDecayRate = std::exp(-4.5 / ((ampDecayMs * 0.001) * sr));
                const double noiseDecayMs = 10.0 + totalDecay * 140.0;
                m_noiseDecayRate = std::exp(-4.5 / ((noiseDecayMs * 0.001) * sr));
            }
            m_lastTrig = trig;

            const double pitchCv = clampVal(finiteOr(pitchCvIn[i]), -5.0, 5.0);
            const double baseFreq = 100.0 + pitchParam * 300.0;
            const double freq = std::min(baseFreq * std::pow(2.0, pitchCv), sr * 0.45);

            const double phaseInc = freq / sr;
            m_phase = std::fmod(m_phase + phaseInc, 1.0);
            const double triSample = 4.0 * std::abs(m_phase - 0.5) - 1.0;

            m_noiseState = m_noiseState * 1664525u + 1013904223u;
            const double noise = static_cast<double>(m_noiseState >> 16) / 32768.0 - 1.0;
            const double filteredNoise = noise - m_noiseFilterState;
            m_noiseFilterState += m_noiseTracking * filteredNoise;

            const double snapCv = finiteOr(snapCvIn[i]) / 5.0;
            const double totalSnap = clampVal(snapParam + snapCv * 0.5, 0.0, 1.0);
            const double body = triSample * m_ampEnv * (1.0 - totalSnap * 0.5);
            const double snareNoise = filteredNoise * m_noiseEnv * totalSnap;

            double sample = body + snareNoise * 1.5;
            if (modeled) {
                m_overtonePhase = std::fmod(m_overtonePhase + std::min(0.45, phaseInc * 1.55), 1.0);
                m_stickPhase = std::fmod(m_stickPhase + std::min(0.45, phaseInc * 7.5), 1.0);
                const double shell = 0.75 * std::sin(kTwoPi * m_phase) * m_ampEnv
                                     + 0.32 * std::sin(kTwoPi * m_overtonePhase) * m_overtone;
                m_wireLow += m_wireHp * (noise - m_wireLow);
                const double high = noise - m_wireLow;
                m_wireHigh += m_wireLp * (high - m_wireHigh);
                const double air = (high - m_wireHigh) * (0.08 + 0.35 * m_velocity);
                const double wires = (m_wireHigh + air) * m_noiseEnv * totalSnap * (1.0 + m_velocity);
                const double stickHit = std::sin(kTwoPi * m_stickPhase) * m_stick * (0.12 + 0.55 * m_velocity);
                const double excitation = 1.15 * (shell * (1.0 - 0.5 * totalSnap) + wires + stickHit);
                const double even = m_antialias.up(excitation);
                sample = m_antialias.down(std::tanh(even), std::tanh(m_antialias.odd));
                m_stick *= m_stickRate;
                m_overtone *= m_ampDecayRate * m_ampDecayRate;
                if (m_stick < 1e-7) m_stick = 0.0;
                if (m_overtone < 1e-7) m_overtone = 0.0;
            } else {
                sample = std::tanh(sample * 1.2);
            }

            double volts = sample * 5.0 * m_velocity;
            if (modeled) {
                m_dc += m_dcTracking * (volts - m_dc);
                volts = clampVal(volts - m_dc, -5.0, 5.0);
            }
            out[i] = static_cast<float>(volts);
            peak = std::max(peak, std::abs(volts));

            m_ampEnv *= m_ampDecayRate;
            m_noiseEnv *= m_noiseDecayRate;
            if (m_ampEnv < 1e-6) m_ampEnv = 0.0;
            if (m_noiseEnv < 1e-6) m_noiseEnv = 0.0;
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 10.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_antialias.reset();
        m_velocity = 1.0;
        m_hasHitModel = false;
        m_hitModel = false;
        m_dc = 0.0;
        m_overtonePhase = m_stickPhase = m_overtone = m_stick = m_wireLow = m_wireHigh = 0.0;
        m_phase = m_ampEnv = m_noiseEnv = m_lastTrig = m_noiseFilterState = 0.0;
        m_noiseState = 0u;
    }

private:
    Oversampler2x m_antialias;
    double m_wireHp;
    double m_wireLp;
    double m_stickRate;
    double m_dcTracking;
    double m_ledDecay;
    double m_noiseTracking;
    double m_phase = 0.0;
    double m_overtonePhase = 0.0;
    double m_stickPhase = 0.0;
    double m_stick = 0.0;
    double m_overtone = 0.0;
    double m_wireLow = 0.0;
    double m_wireHigh = 0.0;
    double m_ampEnv = 0.0;
    double m_noiseEnv = 0.0;
    double m_velocity = 1.0;
    double m_dc = 0.0;
    double m_lastTrig = 0.0;
    double m_ampDecayRate = 0.0;
    double m_noiseDecayRate = 0.0;
    double m_noiseFilterState = 0.0;
    uint32_t m_noiseState = 0u;
    bool m_hasHitModel = false;
    bool m_hitModel = false;
};

// ---------------------------------------------------------------------------
// SNARE PRO - Head + Rimshot Studio Snare (4x ADAA1 Saturator)
// ---------------------------------------------------------------------------
class SnareProModule : public CoreModuleBase {
public:
    SnareProModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("snare-pro"), ui, false, sr, bs),
          m_rng(922),
          m_pitchRate(drumReleaseRate(0.041, sr)),
          m_stickRate(drumReleaseRate(0.008, sr)),
          m_rimRateA(drumReleaseRate(0.115, sr)),
          m_rimRateB(drumReleaseRate(0.061, sr)),
          m_joinRate(drumReleaseRate(0.002, sr)),
          m_ledRate(std::exp(-static_cast<double>(bs) / (0.05 * sr))) {
        m_wires.setSampleRate(sr);
        m_output.setup(sr, 3.8);
        for (auto &s : m_slews)
            s.setup(sr, 8.0);
    }

    void process() override {
        const double targets[6] = {
            clampVal(param(QStringLiteral("tune")), 0.0, 1.0),
            clampVal(param(QStringLiteral("body")), 0.0, 1.0),
            clampVal(param(QStringLiteral("snappy")), 0.0, 1.0),
            clampVal(param(QStringLiteral("wireDecay")), 0.0, 1.0),
            clampVal(param(QStringLiteral("tone")), 0.0, 1.0),
            clampVal(param(QStringLiteral("drive")), 0.0, 1.0),
        };

        const float *trigIn = m_inputs[QStringLiteral("trig")].data();
        const float *rimIn = m_inputs[QStringLiteral("rimTrig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *tuneCvIn = m_inputs[QStringLiteral("tuneCV")].data();
        const float *snapCvIn = m_inputs[QStringLiteral("snappyCV")].data();
        const float *wireCvIn = m_inputs[QStringLiteral("wireDecayCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        bool resting = (m_shell == 0.0 && m_overtone == 0.0 && m_stick == 0.0 && m_wire == 0.0
                        && m_rimLevelA == 0.0 && m_rimLevelB == 0.0 && m_previousHead == 0.0
                        && m_previousRim == 0.0 && m_headJoin == 0.0 && m_rimJoin == 0.0
                        && m_wires.silent() && m_output.silent());
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double pTune = m_slews[0].process(targets[0]);
            const double pBody = m_slews[1].process(targets[1]);
            const double pSnappy = m_slews[2].process(targets[2]);
            const double pWireDecay = m_slews[3].process(targets[3]);
            const double pTone = m_slews[4].process(targets[4]);
            const double pDrive = m_slews[5].process(targets[5]);

            const double gate = finiteOr(trigIn[i]);
            const double rimGate = finiteOr(rimIn[i]);
            const bool headHit = (gate >= 1.0 && m_lastTrig < 1.0);
            const bool rimHit = (rimGate >= 1.0 && m_lastRim < 1.0);
            m_lastTrig = gate;
            m_lastRim = rimGate;

            if (headHit) {
                resting = false;
                m_headVelocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                m_phase = m_upperPhase = m_stickPhase = 0.0;
                m_shell = m_overtone = m_pitchEnv = m_stick = m_wire = (m_headVelocity > 0.0) ? 1.0 : 0.0;
            }
            if (rimHit) {
                resting = false;
                m_rimVelocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                m_rimLowPhase = m_rimHighPhase = 0.0;
                m_rimLevelA = m_rimLevelB = (m_rimVelocity > 0.0) ? 1.0 : 0.0;
            }
            if (resting) {
                out[i] = 0.0f;
                continue;
            }

            const double tune = 112.0 * std::pow(3.0, pTune) * std::pow(2.0, clampVal(finiteOr(tuneCvIn[i]), -5.0, 5.0));
            const double hz = std::min(0.42 * sr, tune * (1.0 + (0.14 + 0.24 * m_headVelocity) * m_pitchEnv));
            const double snappy = clampVal(pSnappy + finiteOr(snapCvIn[i]) / 5.0, 0.0, 1.0);
            const double wireDecay = clampVal(pWireDecay + finiteOr(wireCvIn[i]) / 5.0, 0.0, 1.0);
            const double noise = (m_wire > 0.0) ? (static_cast<double>(m_rng.nextUint32()) / 2147483648.0 - 1.0) : 0.0;
            m_wires.tune((1800.0 + 2700.0 * pTone) * (0.78 + 0.3 * m_headVelocity), 1.3);
            const double band = m_wires.process(noise);

            const double head = (0.32 + 0.53 * pBody) * m_shell * std::sin(kTwoPi * m_phase)
                                + (0.17 + 0.15 * m_headVelocity) * m_overtone * std::sin(kTwoPi * m_upperPhase)
                                + (0.1 + 0.28 * m_headVelocity) * m_stick * std::sin(kTwoPi * m_stickPhase);
            const double wireSignal = m_wire * snappy * (2.3 * band + (0.055 + 0.26 * m_headVelocity) * m_wires.high);
            double headSignal = m_headVelocity * (head + wireSignal);
            double rimSignal = m_rimVelocity
                               * (0.7 * m_rimLevelA * std::sin(kTwoPi * m_rimLowPhase)
                                  + (0.22 + 0.28 * m_rimVelocity) * m_rimLevelB * std::sin(kTwoPi * m_rimHighPhase));

            if (headHit) m_headJoin = (m_previousHead == 0.0) ? 0.0 : (m_previousHead - headSignal);
            if (rimHit) m_rimJoin = (m_previousRim == 0.0) ? 0.0 : (m_previousRim - rimSignal);
            headSignal += m_headJoin;
            rimSignal += m_rimJoin;
            m_previousHead = headSignal;
            m_previousRim = rimSignal;
            m_headJoin = drumClean(m_headJoin * m_joinRate);
            m_rimJoin = drumClean(m_rimJoin * m_joinRate);

            const double volts = m_output.process(headSignal + rimSignal, pDrive);
            out[i] = static_cast<float>(volts);
            peak = std::max(peak, std::abs(volts));

            m_phase = wrapPhase(m_phase + hz / sr);
            m_upperPhase = wrapPhase(m_upperPhase + std::min(0.43 * sr, 1.55 * hz) / sr);
            m_stickPhase = wrapPhase(m_stickPhase + (1700.0 + 2000.0 * pTone) / sr);
            m_rimLowPhase = wrapPhase(m_rimLowPhase + std::min(0.4 * sr, 3.6 * tune) / sr);
            m_rimHighPhase = wrapPhase(m_rimHighPhase + std::min(0.43 * sr, 6.17 * tune) / sr);

            const double bodyTime = 0.085 * std::pow(8.0, pBody);
            m_shell = drumEnvelope(m_shell, drumReleaseRate(bodyTime, sr));
            m_overtone = drumEnvelope(m_overtone, drumReleaseRate(0.6 * bodyTime, sr));
            m_wire = drumEnvelope(m_wire, drumReleaseRate(0.075 * std::pow(14.0, wireDecay), sr));
            m_pitchEnv = drumEnvelope(m_pitchEnv, m_pitchRate);
            m_stick = drumEnvelope(m_stick, m_stickRate);
            m_rimLevelA = drumEnvelope(m_rimLevelA, m_rimRateA);
            m_rimLevelB = drumEnvelope(m_rimLevelB, m_rimRateB);
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, drumClean(m_leds[QStringLiteral("active")] * m_ledRate)), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_wires.reset();
        m_output.reset();
        m_rng.reseed(922);
        for (auto &s : m_slews)
            s.reset();
        m_phase = m_upperPhase = m_stickPhase = m_rimLowPhase = m_rimHighPhase = 0.0;
        m_shell = m_overtone = m_pitchEnv = m_stick = m_wire = m_rimLevelA = m_rimLevelB = 0.0;
        m_headVelocity = m_rimVelocity = m_lastTrig = m_lastRim = 0.0;
        m_previousHead = m_previousRim = m_headJoin = m_rimJoin = 0.0;
    }

private:
    Pcg32 m_rng;
    DrumBandpass m_wires;
    DrumOutput m_output;
    std::array<DrumSlew, 6> m_slews{};
    double m_pitchRate;
    double m_stickRate;
    double m_rimRateA;
    double m_rimRateB;
    double m_joinRate;
    double m_ledRate;
    double m_phase = 0.0;
    double m_upperPhase = 0.0;
    double m_stickPhase = 0.0;
    double m_rimLowPhase = 0.0;
    double m_rimHighPhase = 0.0;
    double m_shell = 0.0;
    double m_overtone = 0.0;
    double m_pitchEnv = 0.0;
    double m_stick = 0.0;
    double m_wire = 0.0;
    double m_rimLevelA = 0.0;
    double m_rimLevelB = 0.0;
    double m_headVelocity = 0.0;
    double m_rimVelocity = 0.0;
    double m_lastTrig = 0.0;
    double m_lastRim = 0.0;
    double m_previousHead = 0.0;
    double m_previousRim = 0.0;
    double m_headJoin = 0.0;
    double m_rimJoin = 0.0;
};

// ---------------------------------------------------------------------------
// HAT - Classic / Metal Choked Metallic Hi-Hat (Exact eurorack-js DSP)
// ---------------------------------------------------------------------------
class HatModule : public CoreModuleBase {
public:
    HatModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("hat"), ui, false, sr, bs),
          m_airTracking(1.0 - std::exp(-2.0 * kPi * 7500.0 / sr)),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        static constexpr std::array<double, 6> kBaseFreqs = {205.0, 295.0, 370.0, 523.0, 620.0, 840.0};
        const bool selectedModel = param(QStringLiteral("model")) >= 0.5;
        bool modeled = m_hasHitModel ? m_hitModel : selectedModel;
        const double decayParam = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double sizzleParam = clampVal(param(QStringLiteral("sizzle")), 0.0, 1.0);
        const double blendParam = clampVal(param(QStringLiteral("blend")), 0.0, 1.0);

        const float *trigOpenIn = m_inputs[QStringLiteral("trigOpen")].data();
        const float *trigClosedIn = m_inputs[QStringLiteral("trigClosed")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double freqMult = 0.5 + sizzleParam * 1.5;
        std::array<double, 6> phaseInc{};
        for (size_t o = 0; o < 6; ++o)
            phaseInc[o] = kBaseFreqs[o] * freqMult / sr;

        const double bpFreq = std::min(4000.0 + sizzleParam * 8000.0, sr * 0.45);
        const double bpQ = 2.0 + sizzleParam * 4.0;
        const double w0 = (kTwoPi * bpFreq) / sr;
        const double alpha = std::sin(w0) / (2.0 * bpQ);
        const double b0 = alpha;
        const double a1 = -2.0 * std::cos(w0);
        const double a2 = 1.0 - alpha;
        const double norm = 1.0 + alpha;

        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double trigOpen = finiteOr(trigOpenIn[i]);
            const double trigClosed = finiteOr(trigClosedIn[i]);

            if (trigOpen >= 1.0 && m_lastTrigOpen < 1.0) {
                m_ampEnv = 1.0;
                modeled = m_hitModel = selectedModel;
                m_hasHitModel = true;
                m_velocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                m_attackEnv = 1.0;
                m_attackRate = std::exp(-4.5 / (sr * 0.035));
                const double decayMs = (100.0 + decayParam * 700.0) * (modeled ? (0.55 + 0.45 * m_velocity) : 1.0);
                m_decayRate = std::exp(-4.5 / ((decayMs * 0.001) * sr));
            }
            m_lastTrigOpen = trigOpen;

            if (trigClosed >= 1.0 && m_lastTrigClosed < 1.0) {
                m_ampEnv = 1.0;
                modeled = m_hitModel = selectedModel;
                m_hasHitModel = true;
                m_velocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                m_attackEnv = 1.0;
                m_attackRate = std::exp(-4.5 / (sr * 0.009));
                const double decayMs = (10.0 + decayParam * 70.0) * (modeled ? (0.55 + 0.45 * m_velocity) : 1.0);
                m_decayRate = std::exp(-4.5 / ((decayMs * 0.001) * sr));
            }
            m_lastTrigClosed = trigClosed;

            double metallic = 0.0;
            for (size_t o = 0; o < 6; ++o) {
                const double inc = phaseInc[o];
                m_oscPhases[o] += inc;
                if (m_oscPhases[o] > 1.0) m_oscPhases[o] -= 1.0;
                const double p = m_oscPhases[o];
                double square = (p < 0.5) ? 1.0 : -1.0;
                if (modeled)
                    square += polyBlep(p, inc) - polyBlep(p < 0.5 ? p + 0.5 : p - 0.5, inc);
                metallic += square;
            }
            metallic /= 6.0;

            m_noiseState = m_noiseState * 1664525u + 1013904223u;
            const double noise = static_cast<double>(m_noiseState >> 16) / 32768.0 - 1.0;

            const double input = metallic * (1.0 - blendParam * 0.5) + noise * blendParam;
            const double filtered = (b0 * (input - m_twoSamplesAgo) - a1 * m_bpState1 - a2 * m_bpState2) / norm;
            m_twoSamplesAgo = m_previousInput;
            m_previousInput = input;
            m_bpState2 = m_bpState1;
            m_bpState1 = quietVal(filtered);

            double sample = filtered * m_ampEnv;
            if (modeled) {
                m_airState += m_airTracking * (noise - m_airState);
                const double air = (noise - m_airState) * blendParam * 0.2 * m_velocity;
                sample = (filtered + air) * (0.35 * m_ampEnv + (0.35 + 0.3 * m_velocity) * m_attackEnv);
                m_attackEnv *= m_attackRate;
                if (m_attackEnv < 1e-7) m_attackEnv = 0.0;
            }

            if (sample != 0.0)
                sample = std::tanh(sample * 2.0);
            const double volts = sample * 5.0 * m_velocity;
            out[i] = static_cast<float>(volts);
            peak = std::max(peak, std::abs(volts));

            m_ampEnv *= m_decayRate;
            if (m_ampEnv < 1e-6) m_ampEnv = 0.0;
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 10.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_oscPhases.fill(0.0);
        m_velocity = 1.0;
        m_hasHitModel = false;
        m_hitModel = false;
        m_ampEnv = m_attackEnv = m_airState = 0.0;
        m_lastTrigOpen = m_lastTrigClosed = 0.0;
        m_noiseState = 12345u;
        m_bpState1 = m_bpState2 = m_previousInput = m_twoSamplesAgo = 0.0;
    }

private:
    std::array<double, 6> m_oscPhases{};
    double m_airTracking;
    double m_ledDecay;
    double m_ampEnv = 0.0;
    double m_attackEnv = 0.0;
    double m_airState = 0.0;
    double m_attackRate = 0.0;
    double m_decayRate = 0.0;
    double m_velocity = 1.0;
    double m_lastTrigOpen = 0.0;
    double m_lastTrigClosed = 0.0;
    double m_bpState1 = 0.0;
    double m_bpState2 = 0.0;
    double m_previousInput = 0.0;
    double m_twoSamplesAgo = 0.0;
    uint32_t m_noiseState = 12345u;
    bool m_hasHitModel = false;
    bool m_hitModel = false;
};

// ---------------------------------------------------------------------------
// CLAP - Stereo Multi-Tap Analog Handclap (909 / 808 / Slap + 4x ADAA1)
// ---------------------------------------------------------------------------
class ClapModule : public CoreModuleBase {
public:
    ClapModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("clap"), ui, false, sr, bs),
          m_centerNoise(808),
          m_sideNoise(1561),
          m_attackCoeff(1.0 - std::exp(-1.0 / (0.0003 * sr))),
          m_gainStep(1.0 - std::exp(-1.0 / (0.0005 * sr))),
          m_ledRate(std::exp(-static_cast<double>(bs) / (0.05 * sr))) {
        m_center.setSampleRate(sr);
        m_side.setSampleRate(sr);
        m_left.setup(sr, 4.65);
        m_right.setup(sr, 4.65);
        for (auto &s : m_slews)
            s.setup(sr, 8.0);
    }

    void process() override {
        static constexpr std::array<double, 3> kBurstSeconds = {0.008, 0.013, 0.016};
        const double targets[5] = {
            clampVal(param(QStringLiteral("tone")), 0.0, 1.0),
            clampVal(param(QStringLiteral("spread")), 0.0, 1.0),
            clampVal(param(QStringLiteral("decay")), 0.0, 1.0),
            clampVal(param(QStringLiteral("res")), 0.0, 1.0),
            clampVal(param(QStringLiteral("drive")), 0.0, 1.0),
        };
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *trigIn = m_inputs[QStringLiteral("trig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *toneCvIn = m_inputs[QStringLiteral("toneCV")].data();
        const float *dcyCvIn = m_inputs[QStringLiteral("decayCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        bool resting = (m_burstsRemaining == 0 && m_burst == 0.0 && m_attackEnv == 0.0
                        && m_tail == 0.0 && m_sideTail == 0.0 && m_center.silent()
                        && m_side.silent() && m_left.silent() && m_right.silent());
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double pTone = m_slews[0].process(targets[0]);
            const double pSpread = m_slews[1].process(targets[1]);
            const double pDecay = m_slews[2].process(targets[2]);
            const double pRes = m_slews[3].process(targets[3]);
            const double pDrive = m_slews[4].process(targets[4]);

            const double gate = finiteOr(trigIn[i]);
            if (gate >= 1.0 && m_gateBefore < 1.0) {
                resting = false;
                m_velocity = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.0, 1.0);
                m_hitMode = mode;
                m_burstsRemaining = (m_velocity > 0.0) ? (mode == 2 ? 4 : 3) : 0;
                m_spacing = std::max(1, static_cast<int>(std::llround((0.005 + 0.023 * pSpread) * sr)));
                m_samplesUntilBurst = 0;
                m_burstRate = drumReleaseRate(kBurstSeconds[static_cast<size_t>(mode)], sr);
                m_burst = m_tail = m_sideTail = 0.0;
            }
            m_gateBefore = gate;
            m_velocityGain = drumClean(m_velocityGain + m_gainStep * (m_velocity - m_velocityGain));

            if (resting) {
                outL[i] = outR[i] = 0.0f;
                continue;
            }

            if (m_burstsRemaining > 0 && m_samplesUntilBurst == 0) {
                m_burst = 1.0;
                --m_burstsRemaining;
                m_samplesUntilBurst = m_spacing;
                if (m_burstsRemaining == 0) {
                    m_tail = 1.0;
                    m_sideTail = 1.0;
                }
            }
            if (m_samplesUntilBurst > 0)
                --m_samplesUntilBurst;

            const double tone = clampVal(pTone + finiteOr(toneCvIn[i]) / 5.0, 0.0, 1.0);
            const double decay = clampVal(pDecay + finiteOr(dcyCvIn[i]) / 5.0, 0.0, 1.0);
            const double frequency = 800.0 * std::pow(2500.0 / 800.0, tone);
            const double accent = 0.76 + 0.4 * m_velocity;
            const double modeTone = (m_hitMode == 1) ? 0.86 : 1.0;
            m_center.tune(frequency * accent * modeTone, 0.65 + 3.4 * pRes);
            m_side.tune(frequency * accent * 0.87, 0.7 + 2.5 * pRes);

            m_attackEnv = drumClean(m_attackEnv + m_attackCoeff * (m_burst - m_attackEnv));
            const bool active = (m_attackEnv + m_tail + m_sideTail) > 0.0;
            const double noise = active ? (static_cast<double>(m_centerNoise.nextUint32()) / 2147483648.0 - 1.0) : 0.0;
            const double diffuse = (active && m_hitMode == 2)
                                       ? (static_cast<double>(m_sideNoise.nextUint32()) / 2147483648.0 - 1.0)
                                       : 0.0;
            const double band = m_center.process(noise);
            const double width = m_side.process(diffuse);

            const double body = (3.6 * band + m_center.high * (0.065 + 0.2 * m_velocity))
                                * (m_attackEnv + 0.24 * m_tail);
            const double sides = (m_hitMode == 2) ? (width * (0.7 * m_attackEnv + 1.55 * m_sideTail)) : 0.0;
            const double leftVolts = m_left.process(m_velocityGain * (body + sides), pDrive);
            const double rightVolts = m_right.process(m_velocityGain * (body - sides), pDrive);
            outL[i] = static_cast<float>(leftVolts);
            outR[i] = static_cast<float>(rightVolts);
            peak = std::max(peak, std::max(std::abs(leftVolts), std::abs(rightVolts)));

            m_burst = drumEnvelope(m_burst, m_burstRate);
            const double tailSeconds = ((m_hitMode == 0) ? 0.12 : ((m_hitMode == 1) ? 0.18 : 0.25)) * std::pow(5.0, decay);
            m_tail = drumEnvelope(m_tail, drumReleaseRate(tailSeconds, sr));
            m_sideTail = drumEnvelope(m_sideTail, drumReleaseRate(tailSeconds * 0.82, sr));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, drumClean(m_leds[QStringLiteral("active")] * m_ledRate)), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_center.reset();
        m_side.reset();
        m_left.reset();
        m_right.reset();
        m_centerNoise.reseed(808);
        m_sideNoise.reseed(1561);
        for (auto &s : m_slews)
            s.reset();
        m_gateBefore = m_velocity = 0.0;
        m_hitMode = 0;
        m_burstsRemaining = m_samplesUntilBurst = 0;
        m_burst = m_attackEnv = m_tail = m_sideTail = m_velocityGain = 0.0;
    }

private:
    DrumBandpass m_center;
    DrumBandpass m_side;
    DrumOutput m_left;
    DrumOutput m_right;
    Pcg32 m_centerNoise;
    Pcg32 m_sideNoise;
    std::array<DrumSlew, 5> m_slews{};
    double m_attackCoeff;
    double m_gainStep;
    double m_ledRate;
    double m_gateBefore = 0.0;
    double m_velocity = 0.0;
    int m_hitMode = 0;
    int m_burstsRemaining = 0;
    int m_samplesUntilBurst = 0;
    int m_spacing = 1;
    double m_burst = 0.0;
    double m_attackEnv = 0.0;
    double m_tail = 0.0;
    double m_sideTail = 0.0;
    double m_burstRate = 1.0;
    double m_velocityGain = 0.0;
};

// ---------------------------------------------------------------------------
// ANVIL - 6-Op Modal Additive / FM Wavefold Percussion (Skin / Liquid / Metal)
// ---------------------------------------------------------------------------
class AnvilModule : public CoreModuleBase {
public:
    AnvilModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("anvil"), ui, false, sr, bs),
          m_slew(-std::expm1(-1.0 / (0.008 * sr))),
          m_dcCoeff(-std::expm1((-2.0 * kPi * 10.0) / sr)),
          m_bendFall(std::exp(-1.0 / (0.026 * sr))),
          m_noiseFall(std::exp(-1.0 / (0.012 * sr))),
          m_fadeFrames(std::max(1, static_cast<int>(std::llround(0.0008 * sr)))) {}

    static double anvilWave(double phase, double inc, double morph) {
        const double s = fastSinTurns(phase);
        const double bright = clampVal((0.46 - 2.0 * inc) * 10.0, 0.0, 1.0);
        if (morph == 0.0 || bright == 0.0)
            return s;
        const double half = wrapPhase(phase + 0.5);
        const double tri = 1.0 - 4.0 * std::abs(wrapPhase(phase + 0.25) - 0.5);
        const double t = morph * 3.0;
        if (t <= 1.0)
            return s + (tri - s) * t * bright;
        const double ramp = 2.0 * half - 1.0 - polyBlep(half, inc);
        const double square = (phase < 0.5 ? 1.0 : -1.0) + polyBlep(phase, inc) - polyBlep(half, inc);
        const double shape = (t <= 2.0) ? (tri + (ramp - tri) * (t - 1.0)) : (ramp + (square - ramp) * (t - 2.0));
        return s + bright * (shape - s);
    }

    void strike(double velVolts, int requestedMode) {
        m_from = m_previous + m_dc;
        m_fade = m_fadeFrames;
        m_velocity = clampVal(velVolts / 10.0, 0.0, 1.0);
        m_mode = std::clamp(requestedMode, 0, 2);
        m_phases.fill(0.0);
        m_envelopes.fill(1.0);
        m_aligned.fill(0.0);
        m_folder.reset();
        m_head = 0;
        m_attack = m_noiseState = 0.0;
        m_bend = m_exciter = 1.0;
        m_random = 0x1ab31c7u;
        m_playing = (m_velocity > 0.0);
        m_light = m_playing ? static_cast<int>(std::llround(0.035 * m_sampleRate)) : 0;
    }

    void process() override {
        static constexpr std::array<double, 6> kStruck = {1.0, 1.56, 2.29, 3.64, 5.85, 8.71};
        static constexpr std::array<double, 6> kMetal = {1.0, 1.43, 2.16, 2.91, 4.27, 6.79};
        static constexpr std::array<double, 6> kStretchedMetal = {1.0, 2.37, 3.82, 5.49, 7.61, 10.68};
        static constexpr std::array<double, 6> kUpperLevel = {1.0, 0.57, 0.43, 0.35, 0.28, 0.22};

        const double targets[7] = {
            clampVal(param(QStringLiteral("pitch")), 0.0, 1.0),
            clampVal(param(QStringLiteral("morph")), 0.0, 1.0),
            clampVal(param(QStringLiteral("harm")), 0.0, 1.0),
            clampVal(param(QStringLiteral("fold")), 0.0, 1.0),
            clampVal(param(QStringLiteral("attack")), 0.0, 1.0),
            clampVal(param(QStringLiteral("decay")), 0.0, 1.0),
            clampVal(param(QStringLiteral("noise")), 0.0, 1.0),
        };
        const int reqMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));
        if (!m_initialized) {
            for (int j = 0; j < 7; ++j)
                m_smooth[static_cast<size_t>(j)] = targets[j];
            m_initialized = true;
        }

        const float *trigIn = m_inputs[QStringLiteral("trig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *morphCvIn = m_inputs[QStringLiteral("morphCV")].data();
        const float *harmCvIn = m_inputs[QStringLiteral("harmCV")].data();
        const float *foldCvIn = m_inputs[QStringLiteral("foldCV")].data();
        const float *dcyCvIn = m_inputs[QStringLiteral("decayCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);

        for (int i = 0; i < m_blockSize; ++i) {
            for (int j = 0; j < 7; ++j)
                m_smooth[static_cast<size_t>(j)] += m_slew * (targets[j] - m_smooth[static_cast<size_t>(j)]);

            const bool gate = std::isfinite(trigIn[i]) && trigIn[i] >= 1.0f;
            if (gate && !m_high)
                strike(finiteOr(velIn[i], 10.0), reqMode);
            m_high = gate;

            double sample = 0.0;
            if (m_playing) {
                const double shape = clampVal(m_smooth[1] + finiteOr(morphCvIn[i]) / 5.0, 0.0, 1.0);
                const double harm = clampVal(m_smooth[2] + finiteOr(harmCvIn[i]) / 5.0, 0.0, 1.0);
                const double fold = clampVal(m_smooth[3] + finiteOr(foldCvIn[i]) / 5.0, 0.0, 1.0);
                const double decay = clampVal(m_smooth[5] + finiteOr(dcyCvIn[i]) / 5.0, 0.0, 1.0);
                static constexpr double kLog2Of34_44 = 5.106013250693965;
                static constexpr double kLog2Of100 = 6.643856189774724;
                const double pitch = 32.70319566 * fastExp2(5.0 * m_smooth[0] + clampVal(finiteOr(vOctIn[i]), -5.0, 5.0));
                const double fundamental = pitch * (1.0 + ((m_mode == 1) ? 2.3 : ((m_mode == 0) ? 0.055 : 0.012)) * m_bend);
                const double loss = 6.907755 / (sr * 0.045 * fastExp2(decay * kLog2Of34_44));
                const double attackStep = 4.60517 / (sr * 0.0005 * fastExp2(m_smooth[4] * kLog2Of100));
                m_attack = std::min(1.0, m_attack + (1.0 - m_attack) * std::min(1.0, attackStep));

                double body = 0.0;
                double modulator = 0.0;
                double weightSum = 0.0;
                for (int j = 5; j >= 0; --j) {
                    const size_t idx = static_cast<size_t>(j);
                    const double ratio = (m_mode == 2)
                        ? (kMetal[idx] + (kStretchedMetal[idx] - kMetal[idx]) * harm)
                        : (static_cast<double>(j + 1) + (kStruck[idx] - static_cast<double>(j + 1)) * harm);
                    const double inc = std::min(0.49, (fundamental * ratio) / sr);
                    const double audible = clampVal((0.47 - inc) * 16.0, 0.0, 1.0);
                    const double weight = (j == 0)
                        ? 1.0
                        : (kUpperLevel[idx] * (0.12 + 0.88 * m_velocity)
                           * (((m_mode == 2) ? 0.65 : 0.16) + ((m_mode == 0) ? 0.58 : 0.8) * harm));
                    const double fm = (m_mode == 1) ? (0.16 * m_bend) : ((m_mode == 2) ? (0.11 * harm) : 0.0);
                    const double phase = wrapPhase(m_phases[idx] + fm * modulator * clampVal((0.3 - inc) * 8.0, 0.0, 1.0));
                    const double val = anvilWave(phase, inc, shape);
                    body += weight * audible * m_envelopes[idx] * val;
                    weightSum += weight;
                    modulator = audible * m_envelopes[idx] * std::sin(kTwoPi * m_phases[idx]);
                    m_phases[idx] = wrapPhase(m_phases[idx] + inc);
                    const double damping = 1.0 + static_cast<double>(j) * ((m_mode == 1) ? 0.91 : ((m_mode == 2) ? 0.095 : 0.42));
                    m_envelopes[idx] *= std::max(0.0, 1.0 - loss * damping);
                    if (m_envelopes[idx] < 1e-14) m_envelopes[idx] = 0.0;
                }

                m_random = m_random * 1664525u + 1013904223u;
                const double nVal = static_cast<double>(m_random) / 2147483648.0 - 1.0;
                m_noiseState += (0.23 + 0.53 * m_velocity) * (nVal - m_noiseState);
                const double dry = m_attack * (body / weightSum + 0.34 * m_smooth[6] * m_velocity * m_exciter * m_noiseState);

                const double clean = m_aligned[static_cast<size_t>(m_head)];
                m_aligned[static_cast<size_t>(m_head)] = dry;
                m_head = (m_head + 1) % Oversampler2x::kLatency;

                double shaped = clean;
                const double even = m_folder.up(dry);
                if (fold > 1e-5) {
                    const double mult = 1.0 + 7.0 * fold;
                    const double wet = m_folder.down(std::sin(even * mult), std::sin(m_folder.odd * mult));
                    shaped += (wet - clean) * fold;
                } else {
                    m_folder.down(even, m_folder.odd);
                }

                sample = 4.65 * m_velocity * shaped;
                if (m_envelopes[0] == 0.0 && m_exciter == 0.0)
                    m_playing = false;
                m_bend = (m_bend < 1e-14) ? 0.0 : (m_bend * m_bendFall);
                m_exciter = (m_exciter < 1e-14) ? 0.0 : (m_exciter * m_noiseFall);
            }

            if (m_fade > 0) {
                sample += ((m_from - sample) * static_cast<double>(m_fade)) / static_cast<double>(m_fadeFrames);
                --m_fade;
            }
            const double delivered = clampVal(sample - m_dc, -5.0, 5.0);
            m_previous = (std::abs(delivered) < 1e-15) ? 0.0 : delivered;
            m_dc += m_dcCoeff * m_previous;
            if (std::abs(m_dc) < 1e-15) m_dc = 0.0;
            out[i] = static_cast<float>(m_previous);
            if (m_light > 0) --m_light;
        }

        m_leds[QStringLiteral("active")] = (m_light > 0 || m_envelopes[0] * m_velocity > 0.05) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phases.fill(0.0);
        m_envelopes.fill(0.0);
        m_aligned.fill(0.0);
        m_folder.reset();
        m_initialized = m_high = m_playing = false;
        m_head = m_fade = m_light = m_mode = 0;
        m_dc = m_previous = m_from = m_bend = m_attack = m_exciter = m_noiseState = 0.0;
        m_random = 1u;
        m_velocity = 1.0;
    }

private:
    Oversampler2x m_folder;
    std::array<double, 7> m_smooth{};
    std::array<double, 6> m_phases{};
    std::array<double, 6> m_envelopes{};
    std::array<double, Oversampler2x::kLatency> m_aligned{};
    double m_slew;
    double m_dcCoeff;
    double m_bendFall;
    double m_noiseFall;
    int m_fadeFrames;
    bool m_initialized = false;
    bool m_high = false;
    bool m_playing = false;
    int m_mode = 0;
    double m_velocity = 1.0;
    double m_bend = 0.0;
    double m_attack = 0.0;
    double m_exciter = 0.0;
    double m_noiseState = 0.0;
    uint32_t m_random = 1u;
    int m_head = 0;
    double m_dc = 0.0;
    double m_previous = 0.0;
    double m_from = 0.0;
    int m_fade = 0;
    int m_light = 0;
};

// ---------------------------------------------------------------------------
// FOLD PERC - 6-Op Prime-Ratio Additive + ADAA1 Wavefolder Percussion (BIA)
// ---------------------------------------------------------------------------
class FoldPercModule : public CoreModuleBase {
public:
    static constexpr int kOperators = 6;
    static constexpr uint32_t kNoiseSeed = 0x42d0a531u;

    FoldPercModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("fold-perc"), ui, false, sr, bs),
          m_ledDuration(static_cast<int>(std::llround(0.05 * sr))),
          m_transitionLength(std::max(1, static_cast<int>(std::llround(0.0008 * sr)))),
          m_pitchDecay(std::exp(-1.0 / (0.025 * sr))),
          m_noiseDecay(std::exp(-1.0 / (0.009 * sr))),
          m_dampSlew(-std::expm1(-1.0 / (sr * 0.008))) {}

    static int selectBand(int knob, double cv) {
        static const double kMid = static_cast<double>(static_cast<float>(5.0 / 3.0));
        static const double kHigh = static_cast<double>(static_cast<float>(10.0 / 3.0));
        return std::min(2, knob + (cv >= kMid ? 1 : 0) + (cv >= kHigh ? 1 : 0));
    }

    static double morphWave(double phase, double inc, double morph) {
        const double sine = std::sin(kTwoPi * phase);
        if (morph == 0.0)
            return sine;
        const double pos = 3.0 * morph;
        const double half = wrapPhase(phase + 0.5);
        const double tri = 1.0 - 4.0 * std::abs(wrapPhase(phase + 0.25) - 0.5);
        double shaped = 0.0;
        if (pos <= 1.0) {
            shaped = sine + pos * (tri - sine);
        } else {
            const double dt = std::abs(inc);
            const double edge = polyBlep(half, dt);
            const double saw = 2.0 * half - 1.0 - edge;
            if (pos <= 2.0) {
                shaped = tri + (pos - 1.0) * (saw - tri);
            } else {
                const double sq = (phase < 0.5 ? 1.0 : -1.0) + polyBlep(phase, dt) - edge;
                shaped = saw + (pos - 2.0) * (sq - saw);
            }
        }
        return shaped + clampVal((std::abs(inc) - 0.12) / 0.24, 0.0, 1.0) * (sine - shaped);
    }

    static double reflection(double x, double buzz, bool integrated) {
        const double u = x + 1.0 - 4.0 * std::floor((x + 1.0) / 4.0);
        const double tri = 1.0 - std::abs(u - 2.0);
        const double tip = std::max(0.0, std::abs(tri) - 0.76);
        if (!integrated) {
            const double sgn = (tri > 0.0) ? 1.0 : ((tri < 0.0) ? -1.0 : 0.0);
            return (tri + buzz * sgn * tip / 0.24) / (1.0 + buzz);
        }
        const double prim = 0.5 * tri * tri;
        const double pulsePrim = tip * tip / 0.48;
        return (u < 2.0)
            ? ((prim + buzz * pulsePrim) / (1.0 + buzz))
            : ((1.0 - prim + buzz * (0.24 - pulsePrim)) / (1.0 + buzz));
    }

    static double foldInterval(double cur, double prev, double buzz) {
        const double delta = cur - prev;
        return (std::abs(delta) > 1e-6)
            ? ((reflection(cur, buzz, true) - reflection(prev, buzz, true)) / delta)
            : reflection(0.5 * (cur + prev), buzz, false);
    }

    void setEnvelopeRates(double harmonic, double decay) {
        static constexpr std::array<double, kOperators> kPartialLevels = {1.0, 0.74, 0.52, 0.42, 0.34, 0.29};
        if (harmonic != m_cachedHarmonic) {
            m_levels[0] = 1.0;
            m_levelSum = 1.0;
            for (int op = 1; op < kOperators; ++op) {
                const double gain = (op == 1)
                    ? clampVal(4.0 * harmonic, 0.0, 1.0)
                    : clampVal((harmonic - 0.25) * 2.0 - static_cast<double>(op - 2) * 0.1, 0.0, 1.0);
                m_levels[static_cast<size_t>(op)] = kPartialLevels[static_cast<size_t>(op)] * gain;
                m_levelSum += m_levels[static_cast<size_t>(op)];
            }
        }
        const double duration = 0.06 * std::pow(40.0, decay);
        const double exponent = std::log(0.001) / (duration * static_cast<double>(m_sampleRate));
        m_halfDecay = std::exp(0.5 * exponent);
        const double perPartial = std::exp(exponent * (1.7 - 1.45 * harmonic));
        m_partialDecay[0] = 1.0;
        for (int op = 1; op < kOperators; ++op)
            m_partialDecay[static_cast<size_t>(op)] = m_partialDecay[static_cast<size_t>(op - 1)] * perPartial;
        m_cachedDecay = decay;
        m_cachedHarmonic = harmonic;
    }

    void strike() {
        m_transitionFrom = m_lastOutput;
        m_transitionLeft = (m_halfEnvelope > 0.0) ? m_transitionLength : 0;
        m_halfEnvelope = 1.0;
        m_noiseEnvelope = 1.0;
        m_sweep = 1.0;
        m_age = 0;
        m_phases.fill(0.0);
        m_envelopes.fill(1.0);
        m_previousDriven = 0.0;
        m_ledSamples = m_ledDuration;
    }

    void process() override {
        static constexpr std::array<int, kOperators> kPrimeRatios = {1, 3, 5, 7, 11, 13};
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double attackKnob = clampVal(param(QStringLiteral("attack")), 0.0, 1.0);
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double harmonicKnob = clampVal(param(QStringLiteral("harmonic")), 0.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double morphKnob = clampVal(param(QStringLiteral("morph")), 0.0, 1.0);
        const double foldKnob = clampVal(param(QStringLiteral("fold")), 0.0, 1.0);
        const int modeKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));
        const int rangeKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("range"))), 0.0, 2.0));
        const double targetDamp = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double targetStudio = (param(QStringLiteral("studio")) >= 0.5) ? 1.0 : 0.0;
        const bool hit = param(QStringLiteral("hit")) >= 0.5;

        if (!m_dampInit) {
            m_damp = targetDamp;
            m_dampInit = true;
        }
        if (!m_studioInit) {
            m_studio = targetStudio;
            m_studioInit = true;
        }

        const float *trigIn = m_inputs[QStringLiteral("trigger")].data();
        const float *pitchCvIn = m_inputs[QStringLiteral("pitchCV")].data();
        const float *atkCvIn = m_inputs[QStringLiteral("attackCV")].data();
        const float *dcyCvIn = m_inputs[QStringLiteral("decayCV")].data();
        const float *morphCvIn = m_inputs[QStringLiteral("morphCV")].data();
        const float *harmCvIn = m_inputs[QStringLiteral("harmonicCV")].data();
        const float *spreadCvIn = m_inputs[QStringLiteral("spreadCV")].data();
        const float *foldCvIn = m_inputs[QStringLiteral("foldCV")].data();
        const float *modeCvIn = m_inputs[QStringLiteral("modeCV")].data();
        const float *rangeCvIn = m_inputs[QStringLiteral("rangeCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        auto modCv = [](double knob, float cv) {
            return clampVal(knob + clampVal(finiteOr(cv), 0.0, 5.0) / 5.0, 0.0, 1.0);
        };

        for (int i = 0; i < m_blockSize; ++i) {
            m_damp += m_dampSlew * (targetDamp - m_damp);
            m_studio += m_dampSlew * (targetStudio - m_studio);
            if (std::abs(m_studio - targetStudio) < 1e-6)
                m_studio = targetStudio;

            const bool trig = std::isfinite(trigIn[i]) && trigIn[i] >= 3.0f;
            if ((trig && !m_lastTrig) || (hit && !m_lastHit))
                strike();
            m_lastTrig = trig;
            m_lastHit = hit;
            if (m_ledSamples > 0) --m_ledSamples;

            if ((m_halfEnvelope == 0.0 || m_studio == 0.0) && m_studioActive) {
                m_os.reset();
                m_previousHigh = 0.0;
                m_studioActive = false;
            }
            if (m_halfEnvelope == 0.0) {
                out[i] = 0.0f;
                continue;
            }

            const int mode = selectBand(modeKnob, finiteOr(modeCvIn[i]));
            const int range = selectBand(rangeKnob, finiteOr(rangeCvIn[i]));
            const double octaves = 4.0 * pitchKnob + 2.0 * static_cast<double>(range)
                                   + clampVal(finiteOr(pitchCvIn[i]), 0.0, 8.0);
            if (octaves != m_cachedPitch) {
                m_baseStep = 27.5 * std::pow(2.0, octaves) / sr;
                m_cachedPitch = octaves;
            }
            const double fundamental = std::min(0.4, m_baseStep * ((mode == 1) ? (1.0 + 3.0 * m_sweep) : 1.0));
            const double decay = modCv(decayKnob, dcyCvIn[i]);
            const double harmonic = modCv(harmonicKnob, harmCvIn[i]);
            const double morph = modCv(morphKnob, morphCvIn[i]);
            const double spread = modCv(spreadKnob, spreadCvIn[i]);
            if (decay != m_cachedDecay || harmonic != m_cachedHarmonic)
                setEnvelopeRates(harmonic, decay);

            double sum = 0.0;
            double modulator = 0.0;
            for (int op = kOperators - 1; op >= 0; --op) {
                const size_t idx = static_cast<size_t>(op);
                const double ratio = static_cast<double>(op + 1)
                                     + spread * static_cast<double>(kPrimeRatios[idx] - op - 1);
                const double nominal = fundamental * ratio;
                const double bandGain = (op == 0) ? 1.0 : clampVal((0.46 - nominal) / 0.14, 0.0, 1.0);
                const double shift = (mode == 2) ? (2.4 * modulator * m_halfEnvelope) : 0.0;
                const double inc = clampVal(nominal * (1.0 + shift), -0.46, 0.46);
                m_phases[idx] = wrapPhase(m_phases[idx] + inc);
                modulator = 0.0;
                if (bandGain > 0.0 && m_levels[idx] > 0.0) {
                    modulator = morphWave(m_phases[idx], inc, morph) * m_levels[idx] * m_envelopes[idx] * bandGain;
                    if (op > 0 && m_damp > 0.0) {
                        const double hz = nominal * sr;
                        modulator /= 1.0 + m_damp * (static_cast<double>(op) * 0.20 + (hz * hz) / 1600000.0);
                    }
                    sum += modulator;
                }
                m_envelopes[idx] *= m_partialDecay[idx];
            }

            double mix = sum / m_levelSum;
            const double attack = modCv(attackKnob, atkCvIn[i]);
            if (attack < 0.5 && m_noiseEnvelope > 1e-6) {
                m_randomState = m_randomState * 1664525u + 1013904223u;
                const double noise = static_cast<double>(m_randomState) / 2147483648.0 - 1.0;
                const double noiseLevel = (0.5 - attack) * 1.4 * m_noiseEnvelope;
                mix += noiseLevel * (noise - mix);
            }
            const double soft = std::max(0.0, 2.0 * attack - 1.0);
            const double onset = std::min(1.0, static_cast<double>(m_age + 1) / (sr * (0.0005 + 0.0995 * soft * soft)));
            const double dry = mix * onset * m_halfEnvelope;

            const double fold = modCv(foldKnob, foldCvIn[i]);
            const double gain = 1.0 + 6.0 * std::min(fold / 0.75, 1.0);
            const double driven = dry * gain;
            const double wet = std::min(1.0, fold * 12.0);
            const double buzz = 0.9 * std::max(0.0, 4.0 * fold - 3.0);

            double shaped = dry;
            if (fold > 0.0 && m_studio < 1.0)
                shaped += wet * (foldInterval(driven, m_previousDriven, buzz) - dry);
            m_previousDriven = driven;

            if (m_studio > 0.0) {
                m_studioActive = true;
                const double even = m_os.up(dry);
                const double odd = m_os.odd;
                const double wetEven = foldInterval(even * gain, m_previousHigh, buzz);
                const double wetOdd = foldInterval(odd * gain, even * gain, buzz);
                const double oversampled = m_os.down(even + wet * (wetEven - even), odd + wet * (wetOdd - odd));
                m_previousHigh = odd * gain;
                shaped += m_studio * (oversampled - shaped);
            }

            double value = 5.0 * shaped * m_halfEnvelope;
            if (m_transitionLeft > 0) {
                value += (m_transitionFrom - value) * static_cast<double>(m_transitionLeft)
                         / static_cast<double>(m_transitionLength);
                --m_transitionLeft;
            }
            m_lastOutput = clampVal(value, -5.0, 5.0);
            out[i] = static_cast<float>(m_lastOutput);
            ++m_age;
            m_halfEnvelope *= m_halfDecay;
            if (m_halfEnvelope < 1e-5) m_halfEnvelope = 0.0;
            m_sweep *= m_pitchDecay;
            m_noiseEnvelope *= m_noiseDecay;
        }

        m_leds[QStringLiteral("active")] = (m_ledSamples > 0) ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phases.fill(0.0);
        m_levels.fill(0.0);
        m_envelopes.fill(0.0);
        m_partialDecay.fill(0.0);
        m_os.reset();
        m_dampInit = m_studioInit = m_studioActive = false;
        m_previousHigh = m_halfEnvelope = m_halfDecay = m_noiseEnvelope = m_sweep = 0.0;
        m_randomState = kNoiseSeed;
        m_age = m_ledSamples = m_transitionLeft = 0;
        m_lastTrig = m_lastHit = false;
        m_lastOutput = m_transitionFrom = m_previousDriven = 0.0;
        m_cachedPitch = m_cachedHarmonic = m_cachedDecay = -1e9;
        m_baseStep = 0.0;
        m_levelSum = 1.0;
    }

private:
    Oversampler2x m_os;
    std::array<double, kOperators> m_phases{};
    std::array<double, kOperators> m_levels{};
    std::array<double, kOperators> m_envelopes{};
    std::array<double, kOperators> m_partialDecay{};
    int m_ledDuration;
    int m_transitionLength;
    double m_pitchDecay;
    double m_noiseDecay;
    double m_dampSlew;
    bool m_dampInit = false;
    bool m_studioInit = false;
    bool m_studioActive = false;
    double m_damp = 0.0;
    double m_studio = 0.0;
    double m_previousHigh = 0.0;
    double m_halfEnvelope = 0.0;
    double m_halfDecay = 0.0;
    double m_noiseEnvelope = 0.0;
    double m_sweep = 0.0;
    uint32_t m_randomState = kNoiseSeed;
    int m_age = 0;
    int m_ledSamples = 0;
    bool m_lastTrig = false;
    bool m_lastHit = false;
    double m_lastOutput = 0.0;
    double m_transitionFrom = 0.0;
    int m_transitionLeft = 0;
    double m_previousDriven = 0.0;
    double m_cachedPitch = -1e9;
    double m_baseStep = 0.0;
    double m_cachedHarmonic = -1e9;
    double m_cachedDecay = -1e9;
    double m_levelSum = 1.0;
};

// ---------------------------------------------------------------------------
// SLICE SAMPLER - Dual-Deck Kit & 30s Live-Recording Breakbeat Slicer
// (Exact order/playMode/assign CV matrix + windowed-sinc upward transposition)
// ---------------------------------------------------------------------------
class SliceSamplerModule : public CoreModuleBase {
public:
    static constexpr int kMaxRecSeconds = 30;

    SliceSamplerModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("slice-sampler"), ui, false, sr, bs),
          m_fadeFrames(std::max(1, static_cast<int>(std::llround(sr * 0.001)))),
          m_kitDcCoeff(-std::expm1(-2.0 * kPi * 5.0 / sr)) {
        buildFactoryKits(sr);
        m_decks[0].random = 103939u;
        m_decks[1].random = 141241u;
        m_pKit = bindParam(QStringLiteral("kit"));
        static const QString kSuf[2] = {QStringLiteral("A"), QStringLiteral("B")};
        for (int d = 0; d < 2; ++d) {
            m_recBuf[static_cast<size_t>(d)].assign(static_cast<size_t>(sr * kMaxRecSeconds), 0.0f);
            const QString &suf = kSuf[d];
            auto &b = m_deckBindings[static_cast<size_t>(d)];
            b.tune = bindParam(QStringLiteral("tune") + suf);
            b.level = bindParam(QStringLiteral("level") + suf);
            b.slice = bindParam(QStringLiteral("slice") + suf);
            b.count = bindParam(QStringLiteral("count") + suf);
            b.source = bindParam(QStringLiteral("source") + suf);
            b.playMode = bindParam(QStringLiteral("playMode") + suf);
            b.order = bindParam(QStringLiteral("order") + suf);
            b.method = bindParam(QStringLiteral("method") + suf);
            b.assign1 = bindParam(QStringLiteral("assign1") + suf);
            b.assign2 = bindParam(QStringLiteral("assign2") + suf);
            b.assign3 = bindParam(QStringLiteral("assign3") + suf);
            b.audition = bindParam(QStringLiteral("audition") + suf);
            b.stop = bindParam(QStringLiteral("stop") + suf);
            b.record = bindParam(QStringLiteral("record") + suf);
            b.trig = bindInput(QStringLiteral("trig") + suf);
            b.cv1 = bindInput(QStringLiteral("cv1") + suf);
            b.cv2 = bindInput(QStringLiteral("cv2") + suf);
            b.cv3 = bindInput(QStringLiteral("cv3") + suf);
            b.recIn = bindInput(QStringLiteral("rec") + suf);
            b.out = bindOutput(QStringLiteral("out") + suf);
            b.ledPlaying = bindLed(QStringLiteral("playing") + suf);
            b.ledRecording = bindLed(QStringLiteral("recording") + suf);
        }
    }

    void setStateParam(const QString &id, const QJsonValue &value) override {
        const int deckIdx = (id == QStringLiteral("markersA")) ? 0 : ((id == QStringLiteral("markersB")) ? 1 : -1);
        if (deckIdx < 0 || !value.isArray())
            return;
        auto &markers = m_decks[static_cast<size_t>(deckIdx)].manualMarkers;
        markers.clear();
        const QJsonArray arr = value.toArray();
        for (const auto &v : arr) {
            if (v.isDouble()) {
                const double f = v.toDouble();
                if (std::isfinite(f) && f >= 0.0)
                    markers.push_back(static_cast<int>(std::llround(f)));
            }
        }
        std::sort(markers.begin(), markers.end());
        markers.erase(std::unique(markers.begin(), markers.end()), markers.end());
        m_decks[static_cast<size_t>(deckIdx)].startsDirty = true;
    }

    static std::vector<int> computeSliceStarts(const std::vector<float> &buf, int len, int count, int method,
                                               const std::vector<int> &manualMarkers) {
        std::vector<int> starts;
        if (len <= 0)
            return starts;
        count = std::clamp(count, 1, 32);

        if (method == 2 && !manualMarkers.empty()) {
            starts.push_back(0);
            for (int m : manualMarkers) {
                if (m > 0 && m < len && m != starts.back())
                    starts.push_back(m);
            }
            return starts;
        }

        if (method == 1 && count > 1 && len > 256) {
            // Transient-onset slicing via short-window RMS energy jumps.
            const int hop = std::max(32, len / 256);
            const int minGap = std::max(hop * 2, len / (count * 2));
            std::vector<std::pair<double, int>> peaks;
            double prevEnergy = 0.0;
            for (int pos = 0; pos + hop < len; pos += hop) {
                double e = 0.0;
                for (int k = 0; k < hop; ++k) {
                    const double s = buf[static_cast<size_t>(pos + k)];
                    e += s * s;
                }
                e = std::sqrt(e / static_cast<double>(hop));
                const double diff = e - prevEnergy;
                if (diff > 0.03)
                    peaks.push_back({diff, pos});
                prevEnergy = e * 0.7 + prevEnergy * 0.3;
            }
            std::sort(peaks.begin(), peaks.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
            starts.push_back(0);
            for (const auto &p : peaks) {
                if (static_cast<int>(starts.size()) >= count)
                    break;
                bool far = true;
                for (int s : starts) {
                    if (std::abs(p.second - s) < minGap) {
                        far = false;
                        break;
                    }
                }
                if (far && p.second > minGap / 2 && p.second < len - minGap / 2)
                    starts.push_back(p.second);
            }
            std::sort(starts.begin(), starts.end());
            if (static_cast<int>(starts.size()) >= 2)
                return starts;
            starts.clear();
        }

        for (int s = 0; s < count; ++s) {
            const int pos = (s * len) / count;
            if (pos < len)
                starts.push_back(pos);
        }
        return starts;
    }

    void process() override {
        const int kitIdx = static_cast<int>(clampVal(std::round(*m_pKit), 0.0, 4.0));

        for (int d = 0; d < 2; ++d) {
            const DeckBindings &b = m_deckBindings[static_cast<size_t>(d)];
            const double tuneSemi = clampVal(*b.tune, -24.0, 24.0);
            const double levelKnob = clampVal(*b.level, 0.0, 1.0);
            const int sliceKnob = static_cast<int>(clampVal(std::round(*b.slice), 1.0, 32.0));
            const int count = static_cast<int>(clampVal(std::round(*b.count), 1.0, 32.0));
            const bool useRec = *b.source >= 0.5;
            const int playMode = static_cast<int>(clampVal(std::round(*b.playMode), 0.0, 3.0));
            const int order = static_cast<int>(clampVal(std::round(*b.order), 0.0, 3.0));
            const int method = static_cast<int>(clampVal(std::round(*b.method), 0.0, 3.0));
            const int assign1 = static_cast<int>(clampVal(std::round(*b.assign1), 0.0, 4.0));
            const int assign2 = static_cast<int>(clampVal(std::round(*b.assign2), 0.0, 4.0));
            const int assign3 = static_cast<int>(clampVal(std::round(*b.assign3), 0.0, 4.0));
            const bool audBtn = *b.audition >= 0.5;
            const bool stopBtn = *b.stop >= 0.5;
            const bool recBtn = *b.record >= 0.5;

            const float *trig = b.trig;
            const float *cv1 = b.cv1;
            const float *cv2 = b.cv2;
            const float *cv3 = b.cv3;
            const float *recIn = b.recIn;
            float *out = b.out;

            Deck &dk = m_decks[static_cast<size_t>(d)];
            const bool usingRecNow = useRec && dk.recLength > 64;
            const auto &srcBuf = usingRecNow ? m_recBuf[static_cast<size_t>(d)] : m_factoryKits[static_cast<size_t>(kitIdx)];
            const int srcLen = usingRecNow ? dk.recLength : static_cast<int>(srcBuf.size());

            if (dk.lastKit != kitIdx || dk.lastUseRec != usingRecNow || dk.lastCount != count
                || dk.lastMethod != method || dk.startsDirty) {
                if (dk.lastKit != kitIdx || dk.lastUseRec != usingRecNow) {
                    dk.playing = false;
                    dk.cursor = -1;
                    dk.random = (d == 0) ? 103939u : 141241u;
                }
                dk.starts = computeSliceStarts(srcBuf, srcLen, count, method, dk.manualMarkers);
                dk.lastKit = kitIdx;
                dk.lastUseRec = usingRecNow;
                dk.lastCount = count;
                dk.lastMethod = method;
                dk.startsDirty = false;
            }

            const bool stopping = stopBtn && !dk.lastStopBtn;
            if (stopping) {
                dk.previous = clampVal(dk.previous - dk.kitLoopDc, -5.0, 5.0);
                dk.kitLoopDc = 0.0;
                if (dk.playing) {
                    dk.from = dk.previous;
                    dk.remaining = dk.fadeLength = dk.regionFade;
                }
                dk.playing = false;
                dk.recording = false;
                dk.cursor = -1;
            }
            dk.lastStopBtn = stopBtn;

            if (dk.initialized && recBtn && !dk.lastRecBtn) {
                if (dk.recording) {
                    dk.recording = false;
                    dk.startsDirty = true;
                } else {
                    dk.recording = true;
                    dk.recPos = 0;
                    dk.recLength = 0;
                }
            }
            dk.lastRecBtn = recBtn;

            const bool audRise = audBtn && !dk.lastAudBtn;
            dk.lastAudBtn = audBtn;
            dk.initialized = true;

            const double tuneOct = tuneSemi / 12.0;
            bool sounded = false;

            for (int i = 0; i < m_blockSize; ++i) {
                if (dk.recording) {
                    if (dk.recPos < static_cast<int>(m_recBuf[static_cast<size_t>(d)].size())) {
                        m_recBuf[static_cast<size_t>(d)][static_cast<size_t>(dk.recPos)] =
                            static_cast<float>(clampVal(finiteOr(recIn[i]) / 5.0, -1.0, 1.0));
                        ++dk.recPos;
                        dk.recLength = dk.recPos;
                    } else {
                        dk.recording = false;
                        dk.startsDirty = true;
                    }
                }

                const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
                const bool fire = ((tHigh && !dk.lastTrig) || (i == 0 && audRise)) && !(i == 0 && stopping);
                dk.lastTrig = tHigh;

                if (dk.playing || fire) {
                    const double a = finiteOr(cv1[i]);
                    const double b = finiteOr(cv2[i]);
                    const double c = finiteOr(cv3[i]);
                    const double pitchCv = (assign1 == 1 ? a : 0.0) + (assign2 == 1 ? b : 0.0) + (assign3 == 1 ? c : 0.0);
                    const double speed = fastExp2(clampVal(tuneOct + pitchCv, -4.0, 4.0));

                    if (fire && !dk.starts.empty() && srcLen > 0) {
                        const int sc = static_cast<int>(dk.starts.size());
                        if (order != dk.lastOrder)
                            dk.cursor = -1;
                        dk.lastOrder = order;
                        const double addrCv = (assign1 == 2 ? a : 0.0) + (assign2 == 2 ? b : 0.0) + (assign3 == 2 ? c : 0.0);
                        const bool revGate = (assign1 == 4 && a >= 1.0) || (assign2 == 4 && b >= 1.0) || (assign3 == 4 && c >= 1.0);

                        if (order == 3) {
                            const int off = static_cast<int>(std::floor(clampVal(addrCv, 0.0, 5.0) * sc / 5.0));
                            dk.cursor = std::clamp(sliceKnob - 1 + off, 0, sc - 1);
                        } else if (order == 2) {
                            dk.random = dk.random * 1664525u + 1013904223u;
                            dk.cursor = static_cast<int>((static_cast<double>(dk.random) / 4294967296.0) * sc);
                            dk.cursor = std::clamp(dk.cursor, 0, sc - 1);
                        } else if (order == 1) {
                            dk.cursor = (dk.cursor < 0) ? (sc - 1) : ((dk.cursor + sc - 1) % sc);
                        } else {
                            dk.cursor = (dk.cursor + 1) % sc;
                        }

                        dk.start = dk.starts[static_cast<size_t>(dk.cursor)];
                        dk.end = (dk.cursor + 1 < sc) ? dk.starts[static_cast<size_t>(dk.cursor + 1)] : srcLen;
                        dk.end = std::max(dk.start + 1, std::min(srcLen, dk.end));
                        dk.reverse = ((playMode % 2) != 0) != revGate;
                        dk.loop = (playMode >= 2);
                        if (!dk.loop) {
                            dk.previous = clampVal(dk.previous - dk.kitLoopDc, -5.0, 5.0);
                            dk.kitLoopDc = 0.0;
                        }
                        dk.playPos = dk.reverse ? static_cast<double>(dk.end - 1) : static_cast<double>(dk.start);
                        dk.regionFade = std::min(m_fadeFrames,
                            static_cast<int>(std::floor(static_cast<double>(dk.end - dk.start) / std::max(1.0, speed) / 8.0)));
                        dk.from = dk.previous;
                        dk.remaining = dk.fadeLength = dk.regionFade;
                        dk.playing = true;
                    }

                    if (dk.playing && srcLen > 0) {
                        const double lvlCv = (assign1 == 3 ? a : 0.0) + (assign2 == 3 ? b : 0.0) + (assign3 == 3 ? c : 0.0);
                        const double gain = clampVal(levelKnob + lvlCv / 5.0, 0.0, 1.0);

                        double sample = 0.0;
                        if (speed > 1.0) {
                            sample = windowedSincRead(srcBuf, dk.start, dk.end, dk.playPos, speed);
                        } else {
                            const int left = std::clamp(static_cast<int>(std::floor(dk.playPos)), dk.start, dk.end - 1);
                            const int right = std::min(dk.end - 1, left + 1);
                            const double frac = dk.playPos - std::floor(dk.playPos);
                            sample = linearInterpolate(srcBuf[static_cast<size_t>(left)],
                                                       srcBuf[static_cast<size_t>(right)], frac);
                        }

                        double raw = clampVal(sample, -1.0, 1.0) * 5.0 * gain;
                        if (!dk.loop && dk.regionFade > 0) {
                            const double toEdge = dk.reverse
                                ? (dk.playPos - static_cast<double>(dk.start))
                                : (static_cast<double>(dk.end - 1) - dk.playPos);
                            raw *= clampVal(toEdge / (speed * static_cast<double>(dk.regionFade)), 0.0, 1.0);
                        }
                        if (dk.remaining > 0 && dk.fadeLength > 0) {
                            const double w = static_cast<double>(dk.remaining--) / static_cast<double>(dk.fadeLength);
                            dk.previous = raw + (dk.from - raw) * w;
                        } else {
                            dk.previous = raw;
                        }

                        dk.playPos += dk.reverse ? -speed : speed;
                        if (dk.playPos < dk.start || dk.playPos >= dk.end) {
                            if (dk.loop) {
                                const double length = static_cast<double>(std::max(1, dk.end - dk.start));
                                dk.playPos = static_cast<double>(dk.start)
                                             + std::fmod(std::fmod(dk.playPos - dk.start, length) + length, length);
                                dk.regionFade = std::min(m_fadeFrames,
                                    static_cast<int>(std::floor(length / std::max(1.0, speed) / 8.0)));
                                dk.from = dk.previous;
                                dk.remaining = dk.fadeLength = dk.regionFade;
                            } else {
                                dk.playing = false;
                            }
                        }

                        double delivered = dk.previous;
                        if (dk.loop && !usingRecNow) {
                            dk.kitLoopDc += m_kitDcCoeff * (dk.previous - dk.kitLoopDc);
                            delivered = clampVal(dk.previous - dk.kitLoopDc, -5.0, 5.0);
                        }
                        out[i] = static_cast<float>(clampVal(delivered, -5.0, 5.0));
                        sounded = true;
                        continue;
                    }
                }

                if (dk.remaining > 0 && dk.fadeLength > 0) {
                    const double w = static_cast<double>(dk.remaining--) / static_cast<double>(dk.fadeLength);
                    dk.previous = dk.from * w;
                } else {
                    dk.previous = 0.0;
                }
                out[i] = static_cast<float>(dk.previous);
            }

            *b.ledPlaying = sounded ? 1.0 : 0.0;
            *b.ledRecording = dk.recording ? 1.0 : 0.0;
        }
    }

    void reset() override {
        resetBaseBuffers();
        for (int d = 0; d < 2; ++d) {
            auto &dk = m_decks[static_cast<size_t>(d)];
            dk.playing = false;
            dk.recording = false;
            dk.lastTrig = false;
            dk.lastAudBtn = false;
            dk.lastStopBtn = false;
            dk.lastRecBtn = false;
            dk.initialized = false;
            dk.cursor = -1;
            dk.lastOrder = -1;
            dk.previous = dk.from = dk.kitLoopDc = 0.0;
            dk.remaining = dk.fadeLength = dk.regionFade = 0;
            dk.random = (d == 0) ? 103939u : 141241u;
        }
    }

private:
    struct DeckBindings {
        const double *tune = nullptr;
        const double *level = nullptr;
        const double *slice = nullptr;
        const double *count = nullptr;
        const double *source = nullptr;
        const double *playMode = nullptr;
        const double *order = nullptr;
        const double *method = nullptr;
        const double *assign1 = nullptr;
        const double *assign2 = nullptr;
        const double *assign3 = nullptr;
        const double *audition = nullptr;
        const double *stop = nullptr;
        const double *record = nullptr;
        const float *trig = nullptr;
        const float *cv1 = nullptr;
        const float *cv2 = nullptr;
        const float *cv3 = nullptr;
        const float *recIn = nullptr;
        float *out = nullptr;
        double *ledPlaying = nullptr;
        double *ledRecording = nullptr;
    };

    const double *m_pKit = nullptr;
    std::array<DeckBindings, 2> m_deckBindings{};

    struct Deck {
        bool playing = false;
        bool recording = false;
        bool reverse = false;
        bool loop = false;
        bool initialized = false;
        bool startsDirty = true;
        bool lastUseRec = false;
        int lastKit = -1;
        int lastCount = -1;
        int lastMethod = -1;
        int lastOrder = -1;
        double playPos = 0.0;
        int start = 0;
        int end = 0;
        int cursor = -1;
        int recPos = 0;
        int recLength = 0;
        uint32_t random = 103939u;
        double previous = 0.0;
        double from = 0.0;
        double kitLoopDc = 0.0;
        int fadeLength = 0;
        int remaining = 0;
        int regionFade = 0;
        bool lastTrig = false;
        bool lastAudBtn = false;
        bool lastStopBtn = false;
        bool lastRecBtn = false;
        std::vector<int> starts;
        std::vector<int> manualMarkers;
    };

    void buildFactoryKits(int sr) {
        const int sliceSamples = std::max(512, sr / 4);
        const int kitLen = sliceSamples * 4;
        Pcg32 rng(707);
        for (int k = 0; k < 5; ++k) {
            auto &buf = m_factoryKits[static_cast<size_t>(k)];
            buf.assign(static_cast<size_t>(kitLen), 0.0f);
            for (int s = 0; s < 4; ++s) {
                double ph = 0.0;
                for (int i = 0; i < sliceSamples; ++i) {
                    const double t = static_cast<double>(i) / sr;
                    double v = 0.0;
                    if (s == 0) {
                        const double f = 45.0 + k * 6.0 + 180.0 * std::exp(-t * 38.0);
                        ph = wrapPhase(ph + f / sr);
                        v = std::sin(kTwoPi * ph) * std::exp(-t * 9.0);
                    } else if (s == 1) {
                        ph = wrapPhase(ph + (170.0 + k * 20.0) / sr);
                        v = (std::sin(kTwoPi * ph) * 0.5 + rng.nextBipolar() * 0.65) * std::exp(-t * 16.0);
                    } else if (s == 2) {
                        v = (rng.nextBipolar() - (i > 0 ? buf[static_cast<size_t>(s * sliceSamples + i - 1)] * 0.5 : 0.0))
                            * std::exp(-t * 28.0);
                    } else {
                        const double f = 220.0 * std::pow(2.0, k * 2.0 / 12.0);
                        ph = wrapPhase(ph + f / sr);
                        v = (std::sin(kTwoPi * ph) + 0.5 * std::sin(kTwoPi * ph * 1.5)) * 0.6 * std::exp(-t * 12.0);
                    }
                    buf[static_cast<size_t>(s * sliceSamples + i)] = static_cast<float>(clampVal(v, -1.0, 1.0));
                }
            }
        }
    }

    int m_fadeFrames;
    double m_kitDcCoeff;
    std::array<std::vector<float>, 5> m_factoryKits;
    std::array<std::vector<float>, 2> m_recBuf;
    std::array<Deck, 2> m_decks{};
};

} // namespace

void appendDrumModules(QList<ModuleDefinition> &out) {
    // KICK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("click"), QStringLiteral("Click"), 0.0, 1.0, 0.5),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("model"), QStringLiteral("Beater"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Classic"), QStringLiteral("Beater")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("pitchCV"), QStringLiteral("V/O"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("toneCV"), QStringLiteral("Tone"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("kick");
        def.name = QStringLiteral("KICK");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<KickModule>(ui, sr, bs); };
        out.append(def);
    }

    // BD9
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.43, 0.0, true),
            makeKnob(QStringLiteral("sweepAmt"), QStringLiteral("Sweep"), 0.0, 1.0, 0.52, 0.0, true),
            makeKnob(QStringLiteral("sweepDecay"), QStringLiteral("Swp D"), 0.0, 1.0, 0.37, 0.0, true),
            makeKnob(QStringLiteral("click"), QStringLiteral("Click"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("scoop"), QStringLiteral("Scoop"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.32, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
            makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("driveCV"), QStringLiteral("Drv"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("bd9");
        def.name = QStringLiteral("BD9");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<Bd9Module>(ui, sr, bs); };
        out.append(def);
    }

    // SNARE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("snap"), QStringLiteral("Snap"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), 0.0, 1.0, 0.5),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("model"), QStringLiteral("Shell"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Classic"), QStringLiteral("Shell")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("pitchCV"), QStringLiteral("V/O"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("snapCV"), QStringLiteral("Snp"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("snare");
        def.name = QStringLiteral("SNARE");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SnareModule>(ui, sr, bs); };
        out.append(def);
    }

    // SNARE PRO
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("tune"), QStringLiteral("Tune"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("body"), QStringLiteral("Body"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("snappy"), QStringLiteral("Snap"), 0.0, 1.0, 0.54, 0.0, true),
            makeKnob(QStringLiteral("wireDecay"), QStringLiteral("Wire"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.27, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("trig"), QStringLiteral("Head"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("rimTrig"), QStringLiteral("Rim"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
            makePort(QStringLiteral("tuneCV"), QStringLiteral("V/Oct"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("snappyCV"), QStringLiteral("Snap"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("wireDecayCV"), QStringLiteral("Wire"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("snare-pro");
        def.name = QStringLiteral("SNARE PRO");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SnareProModule>(ui, sr, bs); };
        out.append(def);
    }

    // HAT
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("sizzle"), QStringLiteral("Sizzle"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("blend"), QStringLiteral("Blend"), 0.0, 1.0, 0.5),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("model"), QStringLiteral("Metal"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Classic"), QStringLiteral("Metal")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigOpen"), QStringLiteral("Open"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("trigClosed"), QStringLiteral("Clsd"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("hat");
        def.name = QStringLiteral("HAT");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-five");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<HatModule>(ui, sr, bs); };
        out.append(def);
    }

    // CLAP
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("spread"), QStringLiteral("Sprd"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.42, 0.0, true),
            makeKnob(QStringLiteral("res"), QStringLiteral("Res"), 0.0, 1.0, 0.38, 0.0, true),
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.28, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("909"), QStringLiteral("808"), QStringLiteral("Slap")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
            makePort(QStringLiteral("toneCV"), QStringLiteral("Tone"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("clap");
        def.name = QStringLiteral("CLAP");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ClapModule>(ui, sr, bs); };
        out.append(def);
    }

    // ANVIL
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), 0.0, 1.0, 0.2, 0.0, true),
            makeKnob(QStringLiteral("morph"), QStringLiteral("Morph"), 0.0, 1.0, 0.12, 0.0, true),
            makeKnob(QStringLiteral("harm"), QStringLiteral("Harm"), 0.0, 1.0, 0.48, 0.0, true),
            makeKnob(QStringLiteral("fold"), QStringLiteral("Fold"), 0.0, 1.0, 0.15, 0.0, true),
            makeKnob(QStringLiteral("attack"), QStringLiteral("Atk"), 0.0, 1.0, 0.08, 0.0, true),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.48, 0.0, true),
            makeKnob(QStringLiteral("noise"), QStringLiteral("Noise"), 0.0, 1.0, 0.12, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Skin"), QStringLiteral("Liq"), QStringLiteral("Mtl")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("vel"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
            makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("morphCV"), QStringLiteral("Mrph"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("harmCV"), QStringLiteral("Harm"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("foldCV"), QStringLiteral("Fold"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("anvil");
        def.name = QStringLiteral("ANVIL");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<AnvilModule>(ui, sr, bs); };
        out.append(def);
    }

    // FOLD PERC
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), 0.0, 1.0, 0.25, 0.0, true),
            makeKnob(QStringLiteral("attack"), QStringLiteral("Atk"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("damp"), QStringLiteral("Damp"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("morph"), QStringLiteral("Morph"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("harmonic"), QStringLiteral("Harm"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("spread"), QStringLiteral("Sprd"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("fold"), QStringLiteral("Fold"), 0.0, 1.0, 0.15, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Skin"), QStringLiteral("Liq"), QStringLiteral("Mtl")}),
            makeSwitch(QStringLiteral("studio"), QStringLiteral("2x"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("range"), QStringLiteral("Rng"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Bass"), QStringLiteral("Alto"), QStringLiteral("Trbl")}),
        };
        ui.buttons = {
            makeButton(QStringLiteral("hit"), QStringLiteral("Hit"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("pitchCV"), QStringLiteral("V/Oct"), SignalType::Cv, true, 0.0, 8.0, 0.0),
            makePort(QStringLiteral("attackCV"), QStringLiteral("Atk"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("morphCV"), QStringLiteral("Mrph"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("harmonicCV"), QStringLiteral("Harm"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("spreadCV"), QStringLiteral("Sprd"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("foldCV"), QStringLiteral("Fold"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("modeCV"), QStringLiteral("S/L/M"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("rangeCV"), QStringLiteral("B/A/T"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("fold-perc");
        def.name = QStringLiteral("FOLD PERC");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-seven");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<FoldPercModule>(ui, sr, bs); };
        out.append(def);
    }

    // SLICE SAMPLER
    {
        UiContract ui;
        ui.leds = {QStringLiteral("playingA"), QStringLiteral("recordingA"),
                   QStringLiteral("playingB"), QStringLiteral("recordingB")};
        ui.knobs = {
            makeKnob(QStringLiteral("tuneA"), QStringLiteral("Tn A"), -24.0, 24.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("levelA"), QStringLiteral("Lv A"), 0.0, 1.0, 0.8, 0.0, true),
            makeKnob(QStringLiteral("sliceA"), QStringLiteral("Sl A"), 1.0, 32.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("countA"), QStringLiteral("Ct A"), 1.0, 32.0, 4.0, 1.0, true),
            makeKnob(QStringLiteral("tuneB"), QStringLiteral("Tn B"), -24.0, 24.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("levelB"), QStringLiteral("Lv B"), 0.0, 1.0, 0.8, 0.0, true),
            makeKnob(QStringLiteral("sliceB"), QStringLiteral("Sl B"), 1.0, 32.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("countB"), QStringLiteral("Ct B"), 1.0, 32.0, 4.0, 1.0, true),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("kit"), QStringLiteral("Kit"), 0.0, {0.0, 1.0, 2.0, 3.0, 4.0},
                           {QStringLiteral("K1"), QStringLiteral("K2"), QStringLiteral("K3"), QStringLiteral("K4"), QStringLiteral("K5")}),
            makeModeButton(QStringLiteral("sourceA"), QStringLiteral("SrcA"), 0.0, {0.0, 1.0}, {QStringLiteral("KitA"), QStringLiteral("RecA")}),
            makeModeButton(QStringLiteral("playModeA"), QStringLiteral("PlyA"), 0.0, {0.0, 1.0, 2.0, 3.0},
                           {QStringLiteral("Fwd"), QStringLiteral("Rev"), QStringLiteral("Loop"), QStringLiteral("RLp")}),
            makeModeButton(QStringLiteral("orderA"), QStringLiteral("OrdA"), 0.0, {0.0, 1.0, 2.0, 3.0},
                           {QStringLiteral("Fwd"), QStringLiteral("Bwd"), QStringLiteral("Rnd"), QStringLiteral("Addr")}),
            makeModeButton(QStringLiteral("methodA"), QStringLiteral("CutA"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeModeButton(QStringLiteral("assign1A"), QStringLiteral("A1"), 1.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("assign2A"), QStringLiteral("A2"), 2.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("assign3A"), QStringLiteral("A3"), 0.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("sourceB"), QStringLiteral("SrcB"), 0.0, {0.0, 1.0}, {QStringLiteral("KitB"), QStringLiteral("RecB")}),
            makeModeButton(QStringLiteral("playModeB"), QStringLiteral("PlyB"), 0.0, {0.0, 1.0, 2.0, 3.0},
                           {QStringLiteral("Fwd"), QStringLiteral("Rev"), QStringLiteral("Loop"), QStringLiteral("RLp")}),
            makeModeButton(QStringLiteral("orderB"), QStringLiteral("OrdB"), 0.0, {0.0, 1.0, 2.0, 3.0},
                           {QStringLiteral("Fwd"), QStringLiteral("Bwd"), QStringLiteral("Rnd"), QStringLiteral("Addr")}),
            makeModeButton(QStringLiteral("methodB"), QStringLiteral("CutB"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeModeButton(QStringLiteral("assign1B"), QStringLiteral("B1"), 1.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("assign2B"), QStringLiteral("B2"), 2.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("assign3B"), QStringLiteral("B3"), 0.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeButton(QStringLiteral("auditionA"), QStringLiteral("AudA"), 0.0, true, true),
            makeButton(QStringLiteral("stopA"), QStringLiteral("StpA"), 0.0, true, true),
            makeButton(QStringLiteral("recordA"), QStringLiteral("RecA"), 0.0, true, true),
            makeButton(QStringLiteral("auditionB"), QStringLiteral("AudB"), 0.0, true, true),
            makeButton(QStringLiteral("stopB"), QStringLiteral("StpB"), 0.0, true, true),
            makeButton(QStringLiteral("recordB"), QStringLiteral("RecB"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigA"), QStringLiteral("TrgA"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("cv1A"), QStringLiteral("1A"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cv2A"), QStringLiteral("2A"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cv3A"), QStringLiteral("3A"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("recA"), QStringLiteral("RecA"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("trigB"), QStringLiteral("TrgB"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("cv1B"), QStringLiteral("1B"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cv2B"), QStringLiteral("2B"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cv3B"), QStringLiteral("3B"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("recB"), QStringLiteral("RecB"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outA"), QStringLiteral("OutA"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outB"), QStringLiteral("OutB"), SignalType::Audio, false, -5.0, 5.0),
        };
        ui.state = {
            StateDef{QStringLiteral("markersA"), QJsonArray{}, {}},
            StateDef{QStringLiteral("markersB"), QJsonArray{}, {}},
        };

        ModuleDefinition def;
        def.id = QStringLiteral("slice-sampler");
        def.name = QStringLiteral("SLICE SAMPLER");
        def.hp = 16;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SliceSamplerModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
