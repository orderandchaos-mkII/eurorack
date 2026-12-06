// eurorack_orchestra — first external shared-library plugin for Eurorack.
// Implements 7 acoustic-modeled orchestral modules via eurorack_plugin_manifest_v1:
//   orch-strings (STRINGS), orch-brass (BRASS), orch-winds (WINDS),
//   orch-timpani (TIMPANI), orch-harp (HARP), orch-choir (CHOIR), orch-hall (HALL).
// Every module follows its cited research specification in research/modules/orch-*.md.

#include "module_base.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace eurorack::orchestra {

namespace {

inline double timeConstantCoeff(double tauSeconds, double sampleRate) {
    if (tauSeconds <= 1e-6 || sampleRate <= 0.0)
        return 1.0;
    return 1.0 - std::exp(-1.0 / (tauSeconds * sampleRate));
}

struct FastNoise {
    uint32_t state = 0x12345678u;
    void seed(uint32_t s) { state = s ? s : 0x9E3779B9u; }
    double next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (static_cast<double>(state) / 2147483648.0) - 1.0;
    }
};

struct DcBlocker {
    double x1 = 0.0;
    double y1 = 0.0;
    void reset() { x1 = y1 = 0.0; }
    double process(double x, double r = 0.996) {
        const double y = x - x1 + r * y1;
        x1 = x;
        y1 = std::isfinite(y) ? y : 0.0;
        return y1;
    }
};

// Direct-Form II transposed biquad bandpass/peaking filter for acoustic formants & corpus modes.
struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    void reset() { z1 = z2 = 0.0; }

    void setBandpass(double freqHz, double q, double sr) {
        const double f = clampVal(freqHz, 20.0, sr * 0.42);
        const double w0 = kTwoPi * f / sr;
        const double cw = std::cos(w0);
        const double sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(0.35, q));
        const double a0 = 1.0 + alpha;
        b0 = alpha / a0;
        b1 = 0.0;
        b2 = -alpha / a0;
        a1 = (-2.0 * cw) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setLowpass(double freqHz, double q, double sr) {
        const double f = clampVal(freqHz, 20.0, sr * 0.42);
        const double w0 = kTwoPi * f / sr;
        const double cw = std::cos(w0);
        const double sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(0.35, q));
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 - cw) * 0.5) / a0;
        b1 = (1.0 - cw) / a0;
        b2 = b0;
        a1 = (-2.0 * cw) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    void setPeak(double freqHz, double q, double gainDb, double sr) {
        const double f = clampVal(freqHz, 20.0, sr * 0.42);
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = kTwoPi * f / sr;
        const double cw = std::cos(w0);
        const double sw = std::sin(w0);
        const double alpha = sw / (2.0 * std::max(0.35, q));
        const double a0 = 1.0 + alpha / A;
        b0 = (1.0 + alpha * A) / a0;
        b1 = (-2.0 * cw) / a0;
        b2 = (1.0 - alpha * A) / a0;
        a1 = (-2.0 * cw) / a0;
        a2 = (1.0 - alpha / A) / a0;
    }

    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        if (!std::isfinite(z1)) z1 = 0.0;
        if (!std::isfinite(z2)) z2 = 0.0;
        return std::isfinite(y) ? y : 0.0;
    }
};

// ============================================================================
// 1. STRINGS (orch-strings) — 4-voice stereo bowed string ensemble
//    Research: research/modules/orch-strings.md
// ============================================================================

UiContract stringsUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("active")};
    ui.knobs = {
        makeKnob(QStringLiteral("pitch"), QStringLiteral("PITCH"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("bow"), QStringLiteral("BOW"), 0.0, 1.0, 0.55),
        makeKnob(QStringLiteral("vibrato"), QStringLiteral("VIB"), 0.0, 1.0, 0.35),
        makeKnob(QStringLiteral("ensemble"), QStringLiteral("ENS"), 0.0, 1.0, 0.55),
        makeKnob(QStringLiteral("body"), QStringLiteral("BODY"), 0.0, 1.0, 0.50),
        makeKnob(QStringLiteral("release"), QStringLiteral("REL"), 0.0, 1.0, 0.45),
    };
    ui.switches = {
        makeSwitch(QStringLiteral("section"), QStringLiteral("SECT"), 0.0, {0.0, 1.0, 2.0, 3.0},
                   {QStringLiteral("VN"), QStringLiteral("VA"), QStringLiteral("VC"), QStringLiteral("CB")}),
    };
    ui.inputs = {
        makePort(QStringLiteral("vOct"), QStringLiteral("V/OCT"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("gate"), QStringLiteral("GATE"), SignalType::Gate, true, 0.0, 10.0),
        makePort(QStringLiteral("expr"), QStringLiteral("EXPR"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("vibCV"), QStringLiteral("VIB"), SignalType::Cv, true, -5.0, 5.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchStringsModule : public CoreModuleBase {
public:
    OrchStringsModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-strings"), stringsUi(), false, sr, bs) {
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        m_phases = {0.0, 0.23, 0.51, 0.77};
        m_vibPhases = {0.0, 0.31, 0.62, 0.89};
        m_env = 0.0;
        m_vibEnv = 0.0;
        m_rosinLp = 0.0;
        m_noise.seed(0x57121965u);
        for (int c = 0; c < 2; ++c) {
            m_toneLp[c].reset();
            m_corpusA0[c].reset();
            m_corpusB1[c].reset();
            m_corpusBridge[c].reset();
            m_dc[c].reset();
        }
        m_lastSection = -1;
        m_lastSr = 0;
    }

    void process() override {
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *gateIn = m_inputs[QStringLiteral("gate")].data();
        const float *exprIn = m_inputs[QStringLiteral("expr")].data();
        const float *vibIn = m_inputs[QStringLiteral("vibCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double pitchKnob = param(QStringLiteral("pitch"));
        const double bowKnob = param(QStringLiteral("bow"));
        const double vibKnob = param(QStringLiteral("vibrato"));
        const double ensKnob = param(QStringLiteral("ensemble"));
        const double bodyKnob = param(QStringLiteral("body"));
        const double relKnob = param(QStringLiteral("release"));
        const int section = std::clamp(static_cast<int>(std::llround(param(QStringLiteral("section")))), 0, 3);

        // Section base frequencies (C4 Violin, F3 Viola, C3 Cello, C2 Contrabass) & acoustic A0/B1/Bridge modes.
        static constexpr double kBaseFreq[4] = {130.81, 87.31, 65.41, 32.70};
        static constexpr double kModeA0[4] = {280.0, 225.0, 105.0, 62.0};
        static constexpr double kModeB1[4] = {530.0, 420.0, 185.0, 118.0};
        static constexpr double kModeBridge[4] = {2650.0, 2050.0, 1150.0, 680.0};

        if (section != m_lastSection || m_sampleRate != m_lastSr) {
            m_lastSection = section;
            m_lastSr = m_sampleRate;
            for (int c = 0; c < 2; ++c) {
                m_corpusA0[c].setBandpass(kModeA0[section], 3.2, sr);
                m_corpusB1[c].setBandpass(kModeB1[section], 2.8, sr);
                m_corpusBridge[c].setBandpass(kModeBridge[section], 1.8, sr);
            }
        }

        const double baseHz = kBaseFreq[section] * std::pow(2.0, pitchKnob * 3.0);
        const double relTau = 0.04 * std::pow(80.0, relKnob); // 40 ms .. 3.2 s
        const double relCoeff = timeConstantCoeff(relTau, sr);
        const double vibDelayCoeff = timeConstantCoeff(0.28, sr);
        const double rosinCoeff = timeConstantCoeff(1.0 / (kTwoPi * 1600.0), sr);

        static constexpr double kDetuneCents[4] = {-11.5, -3.7, 4.1, 12.2};
        static constexpr double kVibRates[4] = {5.1, 5.45, 5.7, 5.25};
        static constexpr double kPanL[4] = {0.82, 0.62, 0.38, 0.18};

        double peakEnv = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool gateHigh = gateIn[i] >= 1.0f;
            const double bow = clampVal(bowKnob + exprIn[i] * 0.2, 0.0, 1.0);
            const double vib = clampVal(vibKnob + vibIn[i] * 0.2, 0.0, 1.0);

            const double atkTau = 0.16 - bow * 0.13; // faster bite at higher bow pressure
            const double atkCoeff = timeConstantCoeff(std::max(0.02, atkTau), sr);
            m_env += ((gateHigh ? 1.0 : 0.0) - m_env) * (gateHigh ? atkCoeff : relCoeff);
            m_vibEnv += ((gateHigh ? 1.0 : 0.0) - m_vibEnv) * (gateHigh ? vibDelayCoeff : relCoeff);

            if (m_env < 1e-6 && !gateHigh) {
                outL[i] = 0.0f;
                outR[i] = 0.0f;
                continue;
            }

            // Update bow brightness filter smoothly per block start / every 16 samples.
            if ((i & 15) == 0) {
                const double cutoff = clampVal(baseHz * (2.4 + bow * 11.5) * fastExp2(clampVal(static_cast<double>(vOctIn[i]), -4.0, 4.0) * 0.65),
                                               220.0, sr * 0.40);
                m_toneLp[0].setLowpass(cutoff, 0.72, sr);
                m_toneLp[1].setLowpass(cutoff * 1.03, 0.72, sr);
            }

            const double pitchMult = fastExp2(clampVal(static_cast<double>(vOctIn[i]), -5.0, 5.0));
            const double rosinRaw = m_noise.next();
            m_rosinLp += (rosinRaw - m_rosinLp) * rosinCoeff;
            const double rosin = (rosinRaw - m_rosinLp) * (0.04 + bow * 0.07);

            double sumL = 0.0;
            double sumR = 0.0;
            for (int v = 0; v < 4; ++v) {
                m_vibPhases[v] = wrapPhase(m_vibPhases[v] + kVibRates[v] / sr);
                const double vibSemi = fastSinTurns(m_vibPhases[v]) * vib * m_vibEnv * 0.35;
                const double detuneSemi = (kDetuneCents[v] * ensKnob) / 100.0;
                const double freq = clampVal(baseHz * pitchMult * fastExp2((detuneSemi + vibSemi) / 12.0),
                                             20.0, sr * 0.42);
                const double dt = freq / sr;
                m_phases[v] = wrapPhase(m_phases[v] + dt);

                // Bowed Helmholtz sawtooth + subtle sub-harmonic slip-stick warmth.
                double saw = (2.0 * m_phases[v] - 1.0) - polyBlep(m_phases[v], dt);
                const double drive = 1.0 + bow * 1.35;
                saw = fastTanh(saw * drive + rosin * (v & 1 ? 1.0 : -1.0));

                const double pL = 0.5 + (kPanL[v] - 0.5) * ensKnob;
                const double pR = 1.0 - pL;
                sumL += saw * pL;
                sumR += saw * pR;
            }

            const double norm = 0.55 * (0.45 + 0.55 * bow);
            double sigL = m_toneLp[0].process(sumL * norm);
            double sigR = m_toneLp[1].process(sumR * norm);

            // Acoustic wooden body corpus resonances (A0 air, B1 wood, bridge hill).
            const double corpL = m_corpusA0[0].process(sigL) * 0.75
                                 + m_corpusB1[0].process(sigL) * 0.85
                                 + m_corpusBridge[0].process(sigL) * 0.45;
            const double corpR = m_corpusA0[1].process(sigR) * 0.75
                                 + m_corpusB1[1].process(sigR) * 0.85
                                 + m_corpusBridge[1].process(sigR) * 0.45;

            sigL = m_dc[0].process((sigL * (1.0 - bodyKnob * 0.35) + corpL * bodyKnob * 1.15) * m_env * 3.6);
            sigR = m_dc[1].process((sigR * (1.0 - bodyKnob * 0.35) + corpR * bodyKnob * 1.15) * m_env * 3.6);

            outL[i] = static_cast<float>(softLimitVoltage(sigL, 4.95));
            outR[i] = static_cast<float>(softLimitVoltage(sigR, 4.95));
            peakEnv = std::max(peakEnv, m_env);
        }
        m_leds[QStringLiteral("active")] = clampVal(peakEnv, 0.0, 1.0);
    }

private:
    std::array<double, 4> m_phases{};
    std::array<double, 4> m_vibPhases{};
    double m_env = 0.0;
    double m_vibEnv = 0.0;
    double m_rosinLp = 0.0;
    FastNoise m_noise;
    Biquad m_toneLp[2];
    Biquad m_corpusA0[2];
    Biquad m_corpusB1[2];
    Biquad m_corpusBridge[2];
    DcBlocker m_dc[2];
    int m_lastSection = -1;
    int m_lastSr = 0;
};

// ============================================================================
// 2. BRASS (orch-brass) — 3-voice stereo orchestral brass with lip-reed bloom
//    Research: research/modules/orch-brass.md
// ============================================================================

UiContract brassUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("active")};
    ui.knobs = {
        makeKnob(QStringLiteral("pitch"), QStringLiteral("PITCH"), 0.0, 1.0, 0.40),
        makeKnob(QStringLiteral("breath"), QStringLiteral("BREATH"), 0.0, 1.0, 0.60),
        makeKnob(QStringLiteral("flare"), QStringLiteral("FLARE"), 0.0, 1.0, 0.50),
        makeKnob(QStringLiteral("attack"), QStringLiteral("ATK"), 0.0, 1.0, 0.35),
        makeKnob(QStringLiteral("ensemble"), QStringLiteral("ENS"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("release"), QStringLiteral("REL"), 0.0, 1.0, 0.35),
    };
    ui.switches = {
        makeSwitch(QStringLiteral("inst"), QStringLiteral("INST"), 0.0, {0.0, 1.0, 2.0, 3.0},
                   {QStringLiteral("HN"), QStringLiteral("TP"), QStringLiteral("TB"), QStringLiteral("TU")}),
    };
    ui.inputs = {
        makePort(QStringLiteral("vOct"), QStringLiteral("V/OCT"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("gate"), QStringLiteral("GATE"), SignalType::Gate, true, 0.0, 10.0),
        makePort(QStringLiteral("breathCV"), QStringLiteral("BRTH"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("flareCV"), QStringLiteral("FLAR"), SignalType::Cv, true, -5.0, 5.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchBrassModule : public CoreModuleBase {
public:
    OrchBrassModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-brass"), brassUi(), false, sr, bs) {
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        m_phases = {0.0, 0.33, 0.67};
        m_ampEnv = 0.0;
        m_bloomEnv = 0.0;
        m_scoopEnv = 0.0;
        m_lastGate = false;
        for (int c = 0; c < 2; ++c) {
            m_bellLp[c].reset();
            m_bellPeak[c].reset();
            m_dc[c].reset();
        }
        m_lastInst = -1;
        m_lastSr = 0;
    }

    void process() override {
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *gateIn = m_inputs[QStringLiteral("gate")].data();
        const float *breathIn = m_inputs[QStringLiteral("breathCV")].data();
        const float *flareIn = m_inputs[QStringLiteral("flareCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double pitchKnob = param(QStringLiteral("pitch"));
        const double breathKnob = param(QStringLiteral("breath"));
        const double flareKnob = param(QStringLiteral("flare"));
        const double atkKnob = param(QStringLiteral("attack"));
        const double ensKnob = param(QStringLiteral("ensemble"));
        const double relKnob = param(QStringLiteral("release"));
        const int inst = std::clamp(static_cast<int>(std::llround(param(QStringLiteral("inst")))), 0, 3);

        // Horn (F2), Trumpet (C4), Trombone (F2), Tuba (C1)
        static constexpr double kBaseFreq[4] = {87.31, 174.61, 73.42, 36.71};
        static constexpr double kBellPeakHz[4] = {780.0, 1450.0, 620.0, 320.0};
        static constexpr double kBellBrightScale[4] = {5.5, 9.5, 6.2, 3.8};

        if (inst != m_lastInst || m_sampleRate != m_lastSr) {
            m_lastInst = inst;
            m_lastSr = m_sampleRate;
            for (int c = 0; c < 2; ++c)
                m_bellPeak[c].setPeak(kBellPeakHz[inst], 2.2, 5.5, sr);
        }

        const double baseHz = kBaseFreq[inst] * std::pow(2.0, pitchKnob * 2.5);
        const double atkTau = 0.015 * std::pow(60.0, atkKnob);
        const double bloomTau = atkTau * 1.55; // Chowning brass brightness blooms slower than amplitude
        const double relTau = 0.04 * std::pow(55.0, relKnob);
        const double atkCoeff = timeConstantCoeff(atkTau, sr);
        const double bloomCoeff = timeConstantCoeff(bloomTau, sr);
        const double relCoeff = timeConstantCoeff(relTau, sr);
        const double scoopCoeff = timeConstantCoeff(0.035, sr);

        static constexpr double kDetuneCents[3] = {-7.5, 0.0, 7.8};
        static constexpr double kPanL[3] = {0.78, 0.50, 0.22};
        const double detuneRatio[3] = {
            fastExp2((kDetuneCents[0] * ensKnob) / 1200.0),
            fastExp2((kDetuneCents[1] * ensKnob) / 1200.0),
            fastExp2((kDetuneCents[2] * ensKnob) / 1200.0),
        };

        double peakEnv = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool gateHigh = gateIn[i] >= 1.0f;
            if (gateHigh && !m_lastGate)
                m_scoopEnv = 1.0;
            m_lastGate = gateHigh;

            const double breath = clampVal(breathKnob + breathIn[i] * 0.2, 0.0, 1.0);
            const double flare = clampVal(flareKnob + flareIn[i] * 0.2, 0.0, 1.0);

            m_ampEnv += ((gateHigh ? 1.0 : 0.0) - m_ampEnv) * (gateHigh ? atkCoeff : relCoeff);
            m_bloomEnv += ((gateHigh ? breath : 0.0) - m_bloomEnv) * (gateHigh ? bloomCoeff : relCoeff);
            m_scoopEnv += (0.0 - m_scoopEnv) * scoopCoeff;

            if (m_ampEnv < 1e-6 && !gateHigh) {
                outL[i] = 0.0f;
                outR[i] = 0.0f;
                continue;
            }

            const double pitchMult = fastExp2(clampVal(static_cast<double>(vOctIn[i]), -5.0, 5.0));
            const double scoopRatio = fastExp2((-0.18 * m_scoopEnv) / 12.0);

            if ((i & 15) == 0) {
                const double tracked = baseHz * pitchMult;
                const double cutoff = clampVal(tracked * (1.2 + (0.25 + flare * 0.75) * m_bloomEnv * kBellBrightScale[inst]),
                                               140.0, sr * 0.40);
                const double q = 0.85 + flare * 1.1;
                m_bellLp[0].setLowpass(cutoff, q, sr);
                m_bellLp[1].setLowpass(cutoff * 1.02, q, sr);
            }

            double sumL = 0.0;
            double sumR = 0.0;
            const double lipDrive = 1.15 + m_bloomEnv * 2.4;
            const double trackedScooped = baseHz * pitchMult * scoopRatio;
            for (int v = 0; v < 3; ++v) {
                const double freq = clampVal(trackedScooped * detuneRatio[v], 20.0, sr * 0.42);
                const double dt = freq / sr;
                m_phases[v] = wrapPhase(m_phases[v] + dt);

                // Asymmetric lip-reed pulse + sawtooth hybrid driven into brassy wave steepening.
                const double saw = (2.0 * m_phases[v] - 1.0) - polyBlep(m_phases[v], dt);
                const double pulse = (m_phases[v] < 0.38 ? 1.0 : -1.0) + polyBlep(m_phases[v], dt)
                                     - polyBlep(wrapPhase(m_phases[v] + 0.62), dt);
                const double exc = fastTanh((saw * 0.68 + pulse * 0.32 + 0.12 * m_bloomEnv) * lipDrive);

                const double pL = 0.5 + (kPanL[v] - 0.5) * ensKnob;
                sumL += exc * pL;
                sumR += exc * (1.0 - pL);
            }

            double sigL = m_bellPeak[0].process(m_bellLp[0].process(sumL * 0.62));
            double sigR = m_bellPeak[1].process(m_bellLp[1].process(sumR * 0.62));
            sigL = m_dc[0].process(sigL * m_ampEnv * 3.8);
            sigR = m_dc[1].process(sigR * m_ampEnv * 3.8);

            outL[i] = static_cast<float>(softLimitVoltage(sigL, 4.95));
            outR[i] = static_cast<float>(softLimitVoltage(sigR, 4.95));
            peakEnv = std::max(peakEnv, m_ampEnv);
        }
        m_leds[QStringLiteral("active")] = clampVal(peakEnv, 0.0, 1.0);
    }

private:
    std::array<double, 3> m_phases{};
    double m_ampEnv = 0.0;
    double m_bloomEnv = 0.0;
    double m_scoopEnv = 0.0;
    bool m_lastGate = false;
    Biquad m_bellLp[2];
    Biquad m_bellPeak[2];
    DcBlocker m_dc[2];
    int m_lastInst = -1;
    int m_lastSr = 0;
};

// ============================================================================
// 3. WINDS (orch-winds) — Flute / Clarinet / Oboe bore synthesizer
//    Research: research/modules/orch-winds.md
// ============================================================================

UiContract windsUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("active")};
    ui.knobs = {
        makeKnob(QStringLiteral("pitch"), QStringLiteral("PITCH"), 0.0, 1.0, 0.50),
        makeKnob(QStringLiteral("breath"), QStringLiteral("BREATH"), 0.0, 1.0, 0.55),
        makeKnob(QStringLiteral("air"), QStringLiteral("AIR"), 0.0, 1.0, 0.30),
        makeKnob(QStringLiteral("vibrato"), QStringLiteral("VIB"), 0.0, 1.0, 0.30),
        makeKnob(QStringLiteral("release"), QStringLiteral("REL"), 0.0, 1.0, 0.25),
    };
    ui.switches = {
        makeSwitch(QStringLiteral("bore"), QStringLiteral("BORE"), 0.0, {0.0, 1.0, 2.0},
                   {QStringLiteral("FLT"), QStringLiteral("CLR"), QStringLiteral("OBO")}),
    };
    ui.inputs = {
        makePort(QStringLiteral("vOct"), QStringLiteral("V/OCT"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("gate"), QStringLiteral("GATE"), SignalType::Gate, true, 0.0, 10.0),
        makePort(QStringLiteral("breathCV"), QStringLiteral("BRTH"), SignalType::Cv, true, -5.0, 5.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("out"), QStringLiteral("OUT"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchWindsModule : public CoreModuleBase {
public:
    OrchWindsModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-winds"), windsUi(), false, sr, bs) {
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_vibPhase = 0.0;
        m_env = 0.0;
        m_chiffEnv = 0.0;
        m_lastGate = false;
        m_noise.seed(0x91827364u);
        m_airBp.reset();
        m_reedLp.reset();
        m_oboeF1.reset();
        m_oboeF2.reset();
        m_dc.reset();
        m_lastSr = 0;
    }

    void process() override {
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *gateIn = m_inputs[QStringLiteral("gate")].data();
        const float *breathIn = m_inputs[QStringLiteral("breathCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double pitchKnob = param(QStringLiteral("pitch"));
        const double breathKnob = param(QStringLiteral("breath"));
        const double airKnob = param(QStringLiteral("air"));
        const double vibKnob = param(QStringLiteral("vibrato"));
        const double relKnob = param(QStringLiteral("release"));
        const int bore = std::clamp(static_cast<int>(std::llround(param(QStringLiteral("bore")))), 0, 2);

        if (m_sampleRate != m_lastSr) {
            m_lastSr = m_sampleRate;
            m_oboeF1.setBandpass(1250.0, 4.2, sr);
            m_oboeF2.setBandpass(2900.0, 4.8, sr);
        }

        // Flute (C4), Clarinet (D3), Oboe (C4)
        static constexpr double kBaseFreq[3] = {261.63, 146.83, 220.0};
        const double baseHz = kBaseFreq[bore] * std::pow(2.0, (pitchKnob - 0.5) * 3.0);
        const double atkCoeff = timeConstantCoeff(bore == 0 ? 0.055 : 0.025, sr);
        const double relCoeff = timeConstantCoeff(0.025 * std::pow(48.0, relKnob), sr);
        const double chiffCoeff = timeConstantCoeff(0.028, sr);

        double peakEnv = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool gateHigh = gateIn[i] >= 1.0f;
            if (gateHigh && !m_lastGate)
                m_chiffEnv = 1.0;
            m_lastGate = gateHigh;

            const double breath = clampVal(breathKnob + breathIn[i] * 0.2, 0.0, 1.0);
            m_env += ((gateHigh ? 1.0 : 0.0) - m_env) * (gateHigh ? atkCoeff : relCoeff);
            m_chiffEnv += (0.0 - m_chiffEnv) * chiffCoeff;

            if (m_env < 1e-6 && !gateHigh) {
                out[i] = 0.0f;
                continue;
            }

            m_vibPhase = wrapPhase(m_vibPhase + 5.2 / sr);
            const double vibSin = fastSinTurns(m_vibPhase);
            const double freq = clampVal(
                baseHz * fastExp2(clampVal(static_cast<double>(vOctIn[i]), -5.0, 5.0)
                                  + (vibSin * vibKnob * 0.28) / 12.0),
                40.0, sr * 0.42);
            const double dt = freq / sr;
            m_phase = wrapPhase(m_phase + dt);

            if ((i & 15) == 0) {
                m_airBp.setBandpass(clampVal(freq * (bore == 0 ? 2.2 : 3.0), 400.0, sr * 0.40), 1.8, sr);
                m_reedLp.setLowpass(clampVal(freq * (2.2 + breath * 6.0), 320.0, sr * 0.40), 0.78, sr);
            }

            const double jetNoise = m_airBp.process(m_noise.next()) * (airKnob * 0.45 + m_chiffEnv * (0.35 + airKnob * 0.55));
            double voice = 0.0;
            if (bore == 0) {
                // Concert Flute: pure fundamental + soft jet-driven 2nd & 3rd harmonics + airy chiff.
                const double s1 = fastSinTurns(m_phase);
                const double s2 = fastSinTurns(2.0 * m_phase);
                const double s3 = fastSinTurns(3.0 * m_phase);
                voice = s1 * 0.78 + s2 * (0.12 + breath * 0.22) + s3 * (0.04 + breath * 0.10) + jetNoise * 1.1;
            } else if (bore == 1) {
                // Clarinet: odd-harmonic cylindrical bore (50% PolyBLEP square) + warm reed filter.
                const double sq = (m_phase < 0.5 ? 1.0 : -1.0) + polyBlep(m_phase, dt)
                                  - polyBlep(wrapPhase(m_phase + 0.5), dt);
                voice = m_reedLp.process(fastTanh(sq * (0.8 + breath * 0.9))) + jetNoise * 0.45;
            } else {
                // Oboe: conical double-reed sawtooth sculpted by dual nasal vocal/bore formants.
                const double saw = (2.0 * m_phase - 1.0) - polyBlep(m_phase, dt);
                const double body = m_reedLp.process(saw) * 0.45
                                    + m_oboeF1.process(saw) * 1.15
                                    + m_oboeF2.process(saw) * 0.85;
                voice = body + jetNoise * 0.35;
            }

            const double vibAmp = 1.0 + vibSin * vibKnob * 0.08;
            const double sig = m_dc.process(voice * m_env * vibAmp * (0.5 + 0.5 * breath) * 3.8);
            out[i] = static_cast<float>(softLimitVoltage(sig, 4.95));
            peakEnv = std::max(peakEnv, m_env);
        }
        m_leds[QStringLiteral("active")] = clampVal(peakEnv, 0.0, 1.0);
    }

private:
    double m_phase = 0.0;
    double m_vibPhase = 0.0;
    double m_env = 0.0;
    double m_chiffEnv = 0.0;
    bool m_lastGate = false;
    FastNoise m_noise;
    Biquad m_airBp;
    Biquad m_reedLp;
    Biquad m_oboeF1;
    Biquad m_oboeF2;
    DcBlocker m_dc;
    int m_lastSr = 0;
};

// ============================================================================
// 4. TIMPANI (orch-timpani) — 6-mode pitched kettledrum with pedal glissando
//    Research: research/modules/orch-timpani.md
// ============================================================================

UiContract timpaniUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("hit")};
    ui.knobs = {
        makeKnob(QStringLiteral("pitch"), QStringLiteral("PITCH"), 0.0, 1.0, 0.35),
        makeKnob(QStringLiteral("decay"), QStringLiteral("DECAY"), 0.0, 1.0, 0.60),
        makeKnob(QStringLiteral("mallet"), QStringLiteral("MALLET"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("tension"), QStringLiteral("TENS"), 0.0, 1.0, 0.40),
        makeKnob(QStringLiteral("kettle"), QStringLiteral("KETTLE"), 0.0, 1.0, 0.50),
    };
    ui.buttons = {
        makeButton(QStringLiteral("strike"), QStringLiteral("STRIKE"), 0.0, false, true),
    };
    ui.inputs = {
        makePort(QStringLiteral("trig"), QStringLiteral("TRIG"), SignalType::Trigger, true, 0.0, 10.0),
        makePort(QStringLiteral("vOct"), QStringLiteral("V/OCT"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("accent"), QStringLiteral("ACC"), SignalType::Cv, true, 0.0, 10.0, 5.0),
        makePort(QStringLiteral("damp"), QStringLiteral("DAMP"), SignalType::Gate, true, 0.0, 10.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("out"), QStringLiteral("OUT"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchTimpaniModule : public CoreModuleBase {
public:
    OrchTimpaniModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-timpani"), timpaniUi(), false, sr, bs) {
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        m_modePhases.fill(0.0);
        m_modeAmps.fill(0.0);
        m_pitchDrop = 0.0;
        m_malletEnv = 0.0;
        m_lastTrig = false;
        m_lastButton = false;
        m_noise.seed(0x7149A123u);
        m_malletLp.reset();
        m_dc.reset();
    }

    void process() override {
        const float *trigIn = m_inputs[QStringLiteral("trig")].data();
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *accIn = m_inputs[QStringLiteral("accent")].data();
        const float *dampIn = m_inputs[QStringLiteral("damp")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double pitchKnob = param(QStringLiteral("pitch"));
        const double decayKnob = param(QStringLiteral("decay"));
        const double malletKnob = param(QStringLiteral("mallet"));
        const double tensionKnob = param(QStringLiteral("tension"));
        const double kettleKnob = param(QStringLiteral("kettle"));
        const bool btnNow = param(QStringLiteral("strike")) >= 0.5;

        // Rossing air-loaded kettledrum ratios:
        // Mode 0 = (0,1) copper kettle thump; Modes 1..5 = (1,1)..(5,1) pitched membrane modes.
        static constexpr double kRatios[6] = {0.84, 1.00, 1.50, 1.98, 2.44, 2.91};
        static constexpr double kDecayScale[6] = {0.22, 1.00, 0.72, 0.48, 0.30, 0.18};

        const double baseHz = 55.0 * std::pow(2.0, pitchKnob * 2.0); // A1 (55 Hz) .. A3 (220 Hz)
        const double mainDecay = 0.18 * std::pow(25.0, decayKnob);   // 0.18 s .. 4.5 s
        const double dropDecay = std::exp(-1.0 / (0.055 * sr));
        const double malletTau = 0.009 - malletKnob * 0.007;         // 9 ms felt -> 2 ms wood
        const double malletDecay = std::exp(-1.0 / (std::max(0.0015, malletTau) * sr));
        const double modeDecayDamped = std::exp(-1.0 / (0.032 * sr));
        double modeDecayOpen[6];
        for (int m = 0; m < 6; ++m)
            modeDecayOpen[m] = std::exp(-1.0 / (std::max(0.015, mainDecay * kDecayScale[m]) * sr));
        m_malletLp.setLowpass(240.0 + malletKnob * 2400.0, 0.85, sr);

        double peakLed = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool trigHigh = trigIn[i] >= 1.0f;
            const bool rising = (trigHigh && !m_lastTrig) || (btnNow && !m_lastButton);
            m_lastTrig = trigHigh;
            m_lastButton = btnNow;

            if (rising) {
                const double vel = clampVal(static_cast<double>(accIn[i]) / 8.0, 0.15, 1.25);
                // Soft felt excites fundamental & kettle; hard wood excites upper 1.50/1.98/2.44/2.91 modes.
                m_modeAmps[0] = std::min(1.5, m_modeAmps[0] * 0.35 + vel * (0.45 + kettleKnob * 0.65));
                m_modeAmps[1] = std::min(1.5, m_modeAmps[1] * 0.35 + vel * 1.05);
                m_modeAmps[2] = std::min(1.5, m_modeAmps[2] * 0.35 + vel * (0.38 + malletKnob * 0.36));
                m_modeAmps[3] = std::min(1.5, m_modeAmps[3] * 0.35 + vel * (0.16 + malletKnob * 0.34));
                m_modeAmps[4] = std::min(1.5, m_modeAmps[4] * 0.35 + vel * (0.06 + malletKnob * 0.24));
                m_modeAmps[5] = std::min(1.5, m_modeAmps[5] * 0.35 + vel * (0.02 + malletKnob * 0.18));
                m_pitchDrop = vel * tensionKnob;
                m_malletEnv = vel;
            }

            const bool damped = dampIn[i] >= 1.0f;
            const double pedalHz = clampVal(baseHz * fastExp2(clampVal(static_cast<double>(vOctIn[i]), -3.0, 4.0)),
                                            30.0, 880.0);
            const double bend = 1.0 + 0.085 * m_pitchDrop;
            m_pitchDrop *= dropDecay;

            double sum = 0.0;
            double energy = 0.0;
            for (int m = 0; m < 6; ++m) {
                if (m_modeAmps[m] < 1e-6)
                    continue;
                const double freq = clampVal(pedalHz * kRatios[m] * bend, 24.0, sr * 0.42);
                m_modePhases[m] = wrapPhase(m_modePhases[m] + freq / sr);
                m_modeAmps[m] *= damped ? modeDecayDamped : modeDecayOpen[m];
                sum += fastSinTurns(m_modePhases[m]) * m_modeAmps[m];
                energy = std::max(energy, m_modeAmps[m]);
            }

            // Mallet impact burst
            const double hitNoise = m_malletLp.process(m_noise.next()) * m_malletEnv * (0.28 + malletKnob * 0.45);
            m_malletEnv *= malletDecay;

            const double sig = m_dc.process((sum * 2.55 + hitNoise * 1.8));
            out[i] = static_cast<float>(softLimitVoltage(sig, 4.95));
            peakLed = std::max(peakLed, energy);
        }
        m_leds[QStringLiteral("hit")] = clampVal(peakLed, 0.0, 1.0);
    }

private:
    std::array<double, 6> m_modePhases{};
    std::array<double, 6> m_modeAmps{};
    double m_pitchDrop = 0.0;
    double m_malletEnv = 0.0;
    bool m_lastTrig = false;
    bool m_lastButton = false;
    FastNoise m_noise;
    Biquad m_malletLp;
    DcBlocker m_dc;
};

// ============================================================================
// 5. HARP (orch-harp) — 4-voice polyphonic Extended Karplus-Strong concert harp
//    Research: research/modules/orch-harp.md
// ============================================================================

UiContract harpUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("active")};
    ui.knobs = {
        makeKnob(QStringLiteral("pitch"), QStringLiteral("PITCH"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("decay"), QStringLiteral("DECAY"), 0.0, 1.0, 0.65),
        makeKnob(QStringLiteral("damp"), QStringLiteral("DAMP"), 0.0, 1.0, 0.55),
        makeKnob(QStringLiteral("body"), QStringLiteral("BODY"), 0.0, 1.0, 0.50),
    };
    ui.buttons = {
        makeButton(QStringLiteral("pluck"), QStringLiteral("PLUCK"), 0.0, false, true),
    };
    ui.inputs = {
        makePort(QStringLiteral("trig"), QStringLiteral("TRIG"), SignalType::Trigger, true, 0.0, 10.0),
        makePort(QStringLiteral("vOct"), QStringLiteral("V/OCT"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("dampCV"), QStringLiteral("DAMP"), SignalType::Cv, true, -5.0, 5.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchHarpModule : public CoreModuleBase {
public:
    OrchHarpModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-harp"), harpUi(), false, sr, bs) {
        for (auto &v : m_voices)
            v.delay.assign(kMaxDelay, 0.0f);
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        for (auto &v : m_voices) {
            std::fill(v.delay.begin(), v.delay.end(), 0.0f);
            v.writePos = 0;
            v.delayLen = 100.0;
            v.lpState = 0.0;
            v.dampCoeff = 0.5;
            v.loopGain = 0.99;
            v.panL = 0.5;
            v.active = false;
            v.quietSamples = 0;
        }
        m_nextVoice = 0;
        m_lastTrig = false;
        m_lastButton = false;
        m_noise.seed(0x4A991234u);
        for (int c = 0; c < 2; ++c) {
            m_bodyWarm[c].reset();
            m_bodyAir[c].reset();
            m_dc[c].reset();
        }
        m_lastSr = 0;
    }

    void process() override {
        const float *trigIn = m_inputs[QStringLiteral("trig")].data();
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *dampIn = m_inputs[QStringLiteral("dampCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double pitchKnob = param(QStringLiteral("pitch"));
        const double decayKnob = param(QStringLiteral("decay"));
        const double dampKnob = param(QStringLiteral("damp"));
        const double bodyKnob = param(QStringLiteral("body"));
        const bool btnNow = param(QStringLiteral("pluck")) >= 0.5;

        if (m_sampleRate != m_lastSr) {
            m_lastSr = m_sampleRate;
            for (int c = 0; c < 2; ++c) {
                m_bodyWarm[c].setPeak(260.0, 1.5, 4.5, sr);
                m_bodyAir[c].setPeak(1850.0, 2.0, 2.8, sr);
            }
        }

        const double baseHz = 65.41 * std::pow(2.0, pitchKnob * 4.0); // C2 .. C6
        const double rt60 = 0.25 * std::pow(32.0, decayKnob);          // 0.25 s .. 8.0 s

        double peak = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool trigHigh = trigIn[i] >= 1.0f;
            const bool rising = (trigHigh && !m_lastTrig) || (btnNow && !m_lastButton);
            m_lastTrig = trigHigh;
            m_lastButton = btnNow;

            if (rising) {
                const double damp = clampVal(dampKnob + dampIn[i] * 0.2, 0.0, 1.0);
                const double freq = clampVal(baseHz * std::pow(2.0, clampVal(static_cast<double>(vOctIn[i]), -4.0, 4.0)),
                                             32.0, sr * 0.35);
                triggerVoice(freq, rt60, damp, bodyKnob, sr);
            }

            double sumL = 0.0;
            double sumR = 0.0;
            for (auto &v : m_voices) {
                if (!v.active)
                    continue;
                double readIdx = static_cast<double>(v.writePos) - v.delayLen;
                while (readIdx < 0.0)
                    readIdx += static_cast<double>(kMaxDelay);
                const int i0 = static_cast<int>(readIdx) % kMaxDelay;
                const int i1 = (i0 + 1) % kMaxDelay;
                const double frac = readIdx - std::floor(readIdx);
                const double delayed = static_cast<double>(v.delay[static_cast<size_t>(i0)]) * (1.0 - frac)
                                       + static_cast<double>(v.delay[static_cast<size_t>(i1)]) * frac;

                // One-pole string damping filter + strictly bounded RT60 loop gain.
                v.lpState += (delayed - v.lpState) * v.dampCoeff;
                const double nextVal = v.lpState * v.loopGain;
                v.delay[static_cast<size_t>(v.writePos)] = static_cast<float>(nextVal);
                v.writePos = (v.writePos + 1) % kMaxDelay;

                sumL += delayed * v.panL;
                sumR += delayed * (1.0 - v.panL);

                if (std::abs(delayed) < 1e-5) {
                    if (++v.quietSamples > static_cast<int>(sr * 0.15))
                        v.active = false;
                } else {
                    v.quietSamples = 0;
                }
            }

            const double shapedL = sumL * (1.0 - bodyKnob * 0.25)
                                   + m_bodyAir[0].process(m_bodyWarm[0].process(sumL)) * (0.25 + bodyKnob * 0.75);
            const double shapedR = sumR * (1.0 - bodyKnob * 0.25)
                                   + m_bodyAir[1].process(m_bodyWarm[1].process(sumR)) * (0.25 + bodyKnob * 0.75);

            const double oL = softLimitVoltage(m_dc[0].process(shapedL * 3.8), 4.95);
            const double oR = softLimitVoltage(m_dc[1].process(shapedR * 3.8), 4.95);
            outL[i] = static_cast<float>(oL);
            outR[i] = static_cast<float>(oR);
            peak = std::max(peak, std::max(std::abs(oL), std::abs(oR)) / 5.0);
        }
        m_leds[QStringLiteral("active")] = clampVal(peak, 0.0, 1.0);
    }

private:
    static constexpr int kMaxDelay = 4096;

    struct Voice {
        std::vector<float> delay;
        int writePos = 0;
        double delayLen = 100.0;
        double lpState = 0.0;
        double dampCoeff = 0.5;
        double loopGain = 0.99;
        double panL = 0.5;
        bool active = false;
        int quietSamples = 0;
    };

    void triggerVoice(double freq, double rt60, double damp, double body, double sr) {
        Voice &v = m_voices[static_cast<size_t>(m_nextVoice)];
        m_nextVoice = (m_nextVoice + 1) % 4;

        std::fill(v.delay.begin(), v.delay.end(), 0.0f);
        v.delayLen = clampVal(sr / freq - 0.5, 4.0, static_cast<double>(kMaxDelay - 4));
        const int period = std::clamp(static_cast<int>(std::ceil(v.delayLen)), 4, kMaxDelay - 2);

        // Warm finger-plucked noise burst with gentle pick-position comb filtering.
        const double excCut = 600.0 + damp * 7500.0;
        const double excAlpha = timeConstantCoeff(1.0 / (kTwoPi * excCut), sr);
        double lp = 0.0;
        double mean = 0.0;
        std::array<double, 4096> burst{};
        const int pickDelay = std::max(1, static_cast<int>(period * 0.24));
        for (int n = 0; n < period; ++n) {
            lp += (m_noise.next() - lp) * excAlpha;
            const double env = std::sin(kPi * static_cast<double>(n) / static_cast<double>(period));
            burst[static_cast<size_t>(n)] = lp * (0.4 + 0.6 * env);
            mean += burst[static_cast<size_t>(n)];
        }
        mean /= static_cast<double>(period);
        for (int n = 0; n < period; ++n) {
            const double a = burst[static_cast<size_t>(n)] - mean;
            const double b = (n >= pickDelay) ? (burst[static_cast<size_t>(n - pickDelay)] - mean) : 0.0;
            v.delay[static_cast<size_t>(n)] = static_cast<float>((a - 0.45 * b) * 1.15);
        }

        v.writePos = period % kMaxDelay;
        v.lpState = 0.0;
        // Sample-rate-invariant loop brightness & RT60 gain.
        const double loopCut = 1400.0 + damp * 11000.0;
        v.dampCoeff = clampVal(timeConstantCoeff(1.0 / (kTwoPi * loopCut), sr), 0.12, 0.96);
        v.loopGain = clampVal(std::pow(10.0, -3.0 / std::max(0.5, rt60 * freq)), 0.90, 0.9994);
        // Pitch-correlated stereo harp staging (low strings left, high strings right).
        const double normPitch = clampVal((std::log2(freq / 65.41)) / 4.0, 0.0, 1.0);
        v.panL = clampVal(0.5 + (0.35 - 0.70 * normPitch) * (0.35 + 0.65 * body), 0.15, 0.85);
        v.active = true;
        v.quietSamples = 0;
    }

    std::array<Voice, 4> m_voices;
    int m_nextVoice = 0;
    bool m_lastTrig = false;
    bool m_lastButton = false;
    FastNoise m_noise;
    Biquad m_bodyWarm[2];
    Biquad m_bodyAir[2];
    DcBlocker m_dc[2];
    int m_lastSr = 0;
};

// ============================================================================
// 6. CHOIR (orch-choir) — 4-singer stereo formant choir (A-E-I-O-U)
//    Research: research/modules/orch-choir.md
// ============================================================================

UiContract choirUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("active")};
    ui.knobs = {
        makeKnob(QStringLiteral("pitch"), QStringLiteral("PITCH"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("vowel"), QStringLiteral("VOWEL"), 0.0, 1.0, 0.25),
        makeKnob(QStringLiteral("breath"), QStringLiteral("BREATH"), 0.0, 1.0, 0.30),
        makeKnob(QStringLiteral("ensemble"), QStringLiteral("ENS"), 0.0, 1.0, 0.60),
        makeKnob(QStringLiteral("attack"), QStringLiteral("ATK"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("release"), QStringLiteral("REL"), 0.0, 1.0, 0.50),
    };
    ui.switches = {
        makeSwitch(QStringLiteral("voice"), QStringLiteral("VOICE"), 0.0, {0.0, 1.0, 2.0, 3.0},
                   {QStringLiteral("SOP"), QStringLiteral("ALT"), QStringLiteral("TEN"), QStringLiteral("BAS")}),
    };
    ui.inputs = {
        makePort(QStringLiteral("vOct"), QStringLiteral("V/OCT"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("gate"), QStringLiteral("GATE"), SignalType::Gate, true, 0.0, 10.0),
        makePort(QStringLiteral("vowelCV"), QStringLiteral("VOWL"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("expr"), QStringLiteral("EXPR"), SignalType::Cv, true, -5.0, 5.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchChoirModule : public CoreModuleBase {
public:
    OrchChoirModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-choir"), choirUi(), false, sr, bs) {
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        m_phases = {0.0, 0.27, 0.53, 0.79};
        m_vibPhases = {0.0, 0.25, 0.55, 0.81};
        m_env = 0.0;
        m_noise.seed(0xC0123456u);
        for (int c = 0; c < 2; ++c) {
            for (int f = 0; f < 3; ++f)
                m_formant[c][f].reset();
            m_dc[c].reset();
        }
    }

    void process() override {
        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *gateIn = m_inputs[QStringLiteral("gate")].data();
        const float *vowelIn = m_inputs[QStringLiteral("vowelCV")].data();
        const float *exprIn = m_inputs[QStringLiteral("expr")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double pitchKnob = param(QStringLiteral("pitch"));
        const double vowelKnob = param(QStringLiteral("vowel"));
        const double breathKnob = param(QStringLiteral("breath"));
        const double ensKnob = param(QStringLiteral("ensemble"));
        const double atkKnob = param(QStringLiteral("attack"));
        const double relKnob = param(QStringLiteral("release"));
        const int voiceType = std::clamp(static_cast<int>(std::llround(param(QStringLiteral("voice")))), 0, 3);

        // Peterson-Barney / Sundberg vowel formant center frequencies (Hz) for A, E, I, O, U (alto/tenor reference).
        static constexpr double kF1[5] = {730.0, 530.0, 290.0, 520.0, 330.0};
        static constexpr double kF2[5] = {1090.0, 1840.0, 2290.0, 880.0, 720.0};
        static constexpr double kF3[5] = {2440.0, 2480.0, 3010.0, 2410.0, 2240.0};
        // Voice register base pitches (SOP C4, ALT G3, TEN C3, BAS G2) & vocal-tract length scaling.
        static constexpr double kBaseFreq[4] = {196.0, 146.83, 110.0, 73.42};
        static constexpr double kTractScale[4] = {1.16, 1.05, 0.95, 0.85};

        const double baseHz = kBaseFreq[voiceType] * std::pow(2.0, pitchKnob * 2.5);
        const double atkCoeff = timeConstantCoeff(0.04 * std::pow(45.0, atkKnob), sr);
        const double relCoeff = timeConstantCoeff(0.06 * std::pow(50.0, relKnob), sr);

        static constexpr double kDetuneCents[4] = {-13.0, -4.5, 4.8, 13.5};
        static constexpr double kVibRates[4] = {4.7, 5.15, 5.55, 4.95};
        static constexpr double kPanL[4] = {0.84, 0.62, 0.38, 0.16};

        double peakEnv = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool gateHigh = gateIn[i] >= 1.0f;
            const double expr = clampVal(0.75 + exprIn[i] * 0.15, 0.1, 1.3);
            m_env += ((gateHigh ? expr : 0.0) - m_env) * (gateHigh ? atkCoeff : relCoeff);

            if (m_env < 1e-6 && !gateHigh) {
                outL[i] = 0.0f;
                outR[i] = 0.0f;
                continue;
            }

            if ((i & 15) == 0) {
                const double v = clampVal(vowelKnob + vowelIn[i] * 0.2, 0.0, 1.0) * 4.0;
                const int idx0 = std::clamp(static_cast<int>(std::floor(v)), 0, 3);
                const int idx1 = idx0 + 1;
                const double frac = v - static_cast<double>(idx0);
                const double scale = kTractScale[voiceType];
                const double f1 = (kF1[idx0] + (kF1[idx1] - kF1[idx0]) * frac) * scale;
                const double f2 = (kF2[idx0] + (kF2[idx1] - kF2[idx0]) * frac) * scale;
                const double f3 = (kF3[idx0] + (kF3[idx1] - kF3[idx0]) * frac) * scale;

                for (int c = 0; c < 2; ++c) {
                    const double spread = c == 0 ? 0.985 : 1.015;
                    m_formant[c][0].setBandpass(f1 * spread, 4.5, sr);
                    m_formant[c][1].setBandpass(f2 * spread, 6.0, sr);
                    m_formant[c][2].setBandpass(f3 * spread, 7.5, sr);
                }
            }

            const double pitchMult = fastExp2(clampVal(static_cast<double>(vOctIn[i]), -5.0, 5.0));
            const double asp = m_noise.next() * breathKnob * 0.22;

            double glotL = 0.0;
            double glotR = 0.0;
            for (int s = 0; s < 4; ++s) {
                m_vibPhases[s] = wrapPhase(m_vibPhases[s] + kVibRates[s] / sr);
                const double vibSemi = fastSinTurns(m_vibPhases[s]) * (0.14 + ensKnob * 0.16);
                const double detuneSemi = (kDetuneCents[s] * ensKnob) / 100.0;
                const double freq = clampVal(baseHz * pitchMult * fastExp2((detuneSemi + vibSemi) / 12.0),
                                             35.0, sr * 0.40);
                const double dt = freq / sr;
                m_phases[s] = wrapPhase(m_phases[s] + dt);

                // Soft glottal pulse source (sawtooth + gentle fundamental reinforcement).
                const double saw = (2.0 * m_phases[s] - 1.0) - polyBlep(m_phases[s], dt);
                const double glot = saw * 0.72 + fastSinTurns(m_phases[s]) * 0.28;
                const double pL = 0.5 + (kPanL[s] - 0.5) * ensKnob;
                glotL += glot * pL;
                glotR += glot * (1.0 - pL);
            }

            const double srcL = glotL * 0.55 + asp;
            const double srcR = glotR * 0.55 - asp;
            const double formL = m_formant[0][0].process(srcL) * 1.45
                                 + m_formant[0][1].process(srcL) * 1.15
                                 + m_formant[0][2].process(srcL) * 0.65;
            const double formR = m_formant[1][0].process(srcR) * 1.45
                                 + m_formant[1][1].process(srcR) * 1.15
                                 + m_formant[1][2].process(srcR) * 0.65;

            outL[i] = static_cast<float>(softLimitVoltage(m_dc[0].process(formL * m_env * 8.5), 4.95));
            outR[i] = static_cast<float>(softLimitVoltage(m_dc[1].process(formR * m_env * 8.5), 4.95));
            peakEnv = std::max(peakEnv, m_env);
        }
        m_leds[QStringLiteral("active")] = clampVal(peakEnv, 0.0, 1.0);
    }

private:
    std::array<double, 4> m_phases{};
    std::array<double, 4> m_vibPhases{};
    double m_env = 0.0;
    FastNoise m_noise;
    Biquad m_formant[2][3];
    DcBlocker m_dc[2];
};

// ============================================================================
// 7. HALL (orch-hall) — Concert Hall Early Reflections + Hadamard 4-FDN Reverb
//    Research: research/modules/orch-hall.md
// ============================================================================

UiContract hallUi() {
    UiContract ui;
    ui.leds = {QStringLiteral("active")};
    ui.knobs = {
        makeKnob(QStringLiteral("size"), QStringLiteral("SIZE"), 0.0, 1.0, 0.65),
        makeKnob(QStringLiteral("decay"), QStringLiteral("DECAY"), 0.0, 1.0, 0.60),
        makeKnob(QStringLiteral("damp"), QStringLiteral("DAMP"), 0.0, 1.0, 0.45),
        makeKnob(QStringLiteral("stage"), QStringLiteral("STAGE"), 0.0, 1.0, 0.40),
        makeKnob(QStringLiteral("mix"), QStringLiteral("MIX"), 0.0, 1.0, 0.40),
    };
    ui.inputs = {
        makePort(QStringLiteral("inL"), QStringLiteral("IN L"), SignalType::Audio, true, -5.0, 5.0),
        makePort(QStringLiteral("inR"), QStringLiteral("IN R"), SignalType::Audio, true, -5.0, 5.0),
        makePort(QStringLiteral("decayCV"), QStringLiteral("DEC"), SignalType::Cv, true, -5.0, 5.0),
        makePort(QStringLiteral("mixCV"), QStringLiteral("MIX"), SignalType::Cv, true, -5.0, 5.0),
    };
    ui.outputs = {
        makePort(QStringLiteral("outL"), QStringLiteral("OUT L"), SignalType::Audio, false, -5.0, 5.0),
        makePort(QStringLiteral("outR"), QStringLiteral("OUT R"), SignalType::Audio, false, -5.0, 5.0),
    };
    return ui;
}

class OrchHallModule : public CoreModuleBase {
public:
    OrchHallModule(int sr, int bs)
        : CoreModuleBase(QStringLiteral("orch-hall"), hallUi(), false, sr, bs) {
        m_preBufL.assign(kPreBufSize, 0.0f);
        m_preBufR.assign(kPreBufSize, 0.0f);
        for (auto &buf : m_fdn)
            buf.assign(kFdnBufSize, 0.0f);
        reset();
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_preBufL.begin(), m_preBufL.end(), 0.0f);
        std::fill(m_preBufR.begin(), m_preBufR.end(), 0.0f);
        m_prePos = 0;
        for (int k = 0; k < 4; ++k) {
            std::fill(m_fdn[k].begin(), m_fdn[k].end(), 0.0f);
            m_fdnPos[k] = 0;
            m_dampState[k] = 0.0;
            m_modPhase[k] = k * 0.25;
        }
        m_dc[0].reset();
        m_dc[1].reset();
        m_wetEnergy = 0.0;
    }

    void process() override {
        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inputs[QStringLiteral("inR")].data();
        const float *decCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double sizeKnob = param(QStringLiteral("size"));
        const double decayKnob = param(QStringLiteral("decay"));
        const double dampKnob = param(QStringLiteral("damp"));
        const double stageKnob = param(QStringLiteral("stage"));
        const double mixKnob = param(QStringLiteral("mix"));

        // Check if right channel carries signal; if silent, normal mono inL into stereo hall.
        bool rightHasSignal = false;
        for (int i = 0; i < m_blockSize; ++i) {
            if (std::abs(inR[i]) > 1e-7f) {
                rightHasSignal = true;
                break;
            }
        }

        // Mutually prime base FDN delay times (ms) scaled by hall size (0.55x .. 1.45x).
        static constexpr double kBaseMs[4] = {29.7, 37.1, 43.9, 53.3};
        static constexpr double kModRates[4] = {0.31, 0.37, 0.43, 0.51};
        static constexpr double kErMs[6] = {11.3, 18.7, 26.9, 36.1, 48.3, 60.7};

        const double sizeScale = 0.55 + sizeKnob * 0.90;
        const double dampCut = 12000.0 * std::pow(1200.0 / 12000.0, dampKnob); // 12 kHz -> 1.2 kHz
        const double dampAlpha = clampVal(timeConstantCoeff(1.0 / (kTwoPi * dampCut), sr), 0.04, 0.98);
        const double preDelaySamps = clampVal((0.005 + stageKnob * 0.040) * sr, 1.0, static_cast<double>(kPreBufSize - 64));

        for (int i = 0; i < m_blockSize; ++i) {
            const double dryL = static_cast<double>(inL[i]);
            const double dryR = rightHasSignal ? static_cast<double>(inR[i]) : dryL;

            const double decay = clampVal(decayKnob + decCv[i] * 0.2, 0.0, 1.0);
            const double mix = clampVal(mixKnob + mixCv[i] * 0.2, 0.0, 1.0);
            const double rt60 = 0.55 * std::pow(14.5, decay); // 0.55 s .. 8.0 s

            // Write pre-delay / early reflection buffer.
            m_preBufL[static_cast<size_t>(m_prePos)] = static_cast<float>(dryL);
            m_preBufR[static_cast<size_t>(m_prePos)] = static_cast<float>(dryR);

            // Stage early lateral reflections (Beranek Musikverein timing).
            double erL = 0.0;
            double erR = 0.0;
            for (int t = 0; t < 6; ++t) {
                const int d = std::clamp(static_cast<int>((kErMs[t] * 0.001 * sizeScale) * sr), 1, kPreBufSize - 2);
                const int idx = (m_prePos - d + kPreBufSize) % kPreBufSize;
                const double g = 0.26 * std::pow(0.82, t);
                if (t & 1) {
                    erL += static_cast<double>(m_preBufR[static_cast<size_t>(idx)]) * g;
                    erR += static_cast<double>(m_preBufL[static_cast<size_t>(idx)]) * g;
                } else {
                    erL += static_cast<double>(m_preBufL[static_cast<size_t>(idx)]) * g;
                    erR += static_cast<double>(m_preBufR[static_cast<size_t>(idx)]) * g;
                }
            }

            const int preIdx = (m_prePos - static_cast<int>(preDelaySamps) + kPreBufSize) % kPreBufSize;
            const double feedL = static_cast<double>(m_preBufL[static_cast<size_t>(preIdx)]) + erL * 0.35;
            const double feedR = static_cast<double>(m_preBufR[static_cast<size_t>(preIdx)]) + erR * 0.35;
            m_prePos = (m_prePos + 1) % kPreBufSize;

            // Read 4 modulated FDN delay lines with linear interpolation.
            std::array<double, 4> tap{};
            for (int k = 0; k < 4; ++k) {
                m_modPhase[k] = wrapPhase(m_modPhase[k] + kModRates[k] / sr);
                const double modSamps = std::sin(kTwoPi * m_modPhase[k]) * 0.00038 * sr;
                const double dSamps = clampVal(kBaseMs[k] * 0.001 * sizeScale * sr + modSamps,
                                               8.0, static_cast<double>(kFdnBufSize - 8));
                double rIdx = static_cast<double>(m_fdnPos[k]) - dSamps;
                while (rIdx < 0.0)
                    rIdx += static_cast<double>(kFdnBufSize);
                const int i0 = static_cast<int>(rIdx) % kFdnBufSize;
                const int i1 = (i0 + 1) % kFdnBufSize;
                const double frac = rIdx - std::floor(rIdx);
                const double raw = static_cast<double>(m_fdn[k][static_cast<size_t>(i0)]) * (1.0 - frac)
                                   + static_cast<double>(m_fdn[k][static_cast<size_t>(i1)]) * frac;
                m_dampState[k] += (raw - m_dampState[k]) * dampAlpha;
                const double lineSec = (kBaseMs[k] * 0.001 * sizeScale);
                const double g = clampVal(std::pow(10.0, -3.0 * lineSec / std::max(0.2, rt60)), 0.10, 0.985);
                tap[k] = m_dampState[k] * g;
            }

            // Unitary 4x4 Hadamard feedback mixing matrix (0.5 * H4).
            const double a = tap[0] + tap[1];
            const double b = tap[0] - tap[1];
            const double c = tap[2] + tap[3];
            const double d = tap[2] - tap[3];
            const std::array<double, 4> mixed = {
                0.5 * (a + c),
                0.5 * (b + d),
                0.5 * (a - c),
                0.5 * (b - d),
            };

            const std::array<double, 4> inject = {
                feedL * 0.45,
                feedR * 0.45,
                (feedL - feedR) * 0.32,
                (feedL + feedR) * 0.32,
            };
            for (int k = 0; k < 4; ++k) {
                m_fdn[k][static_cast<size_t>(m_fdnPos[k])] = static_cast<float>(softLimitVoltage(mixed[k] + inject[k], 5.5));
                m_fdnPos[k] = (m_fdnPos[k] + 1) % kFdnBufSize;
            }

            const double tailL = (tap[0] + tap[2] - tap[1] * 0.35 + tap[3] * 0.35) * 0.72;
            const double tailR = (tap[1] + tap[3] + tap[0] * 0.35 - tap[2] * 0.35) * 0.72;
            const double erWeight = 0.25 + stageKnob * 0.65;
            const double wetL = m_dc[0].process(erL * erWeight + tailL);
            const double wetR = m_dc[1].process(erR * erWeight + tailR);

            // Equal-power dry/wet mix.
            const double dryGain = std::cos(mix * kPi * 0.5);
            const double wetGain = std::sin(mix * kPi * 0.5);
            outL[i] = static_cast<float>(softLimitVoltage(dryL * dryGain + wetL * wetGain, 4.95));
            outR[i] = static_cast<float>(softLimitVoltage(dryR * dryGain + wetR * wetGain, 4.95));
            m_wetEnergy = m_wetEnergy * 0.999 + std::max(std::abs(wetL), std::abs(wetR)) * 0.001;
        }
        m_leds[QStringLiteral("active")] = clampVal(m_wetEnergy * 0.65, 0.0, 1.0);
    }

private:
    static constexpr int kPreBufSize = 16384; // up to ~170 ms at 96 kHz
    static constexpr int kFdnBufSize = 16384;

    std::vector<float> m_preBufL;
    std::vector<float> m_preBufR;
    int m_prePos = 0;

    std::array<std::vector<float>, 4> m_fdn;
    std::array<int, 4> m_fdnPos{};
    std::array<double, 4> m_dampState{};
    std::array<double, 4> m_modPhase{};
    DcBlocker m_dc[2];
    double m_wetEnergy = 0.0;
};

} // namespace

} // namespace eurorack::orchestra

extern "C" const eurorack::PluginManifest *eurorack_plugin_manifest_v1() {
    using namespace eurorack;
    using namespace eurorack::orchestra;

    static const PluginManifest manifest = [] {
        PluginManifest m;
        m.id = QStringLiteral("orchestra");
        m.name = QStringLiteral("Orchestra");
        m.version = QStringLiteral("1.0.0");
        m.apiVersion = kPluginApiVersion;
        m.patchVersion = 1;
        m.translations.insert(QStringLiteral("da"), {
            {QStringLiteral("Orchestra"), QStringLiteral("Orkester")},
            {QStringLiteral("STRINGS"), QStringLiteral("STRYGERE")},
            {QStringLiteral("BRASS"), QStringLiteral("MESSING")},
            {QStringLiteral("WINDS"), QStringLiteral("TRÆBLÆSERE")},
            {QStringLiteral("TIMPANI"), QStringLiteral("PAUKER")},
            {QStringLiteral("HARP"), QStringLiteral("HARPE")},
            {QStringLiteral("CHOIR"), QStringLiteral("KOR")},
            {QStringLiteral("HALL"), QStringLiteral("KONCERTSAL")},
        });
        m.modules = {
            ModuleDefinition{
                QStringLiteral("orch-strings"), QStringLiteral("STRINGS"), 8,
                QStringLiteral("module-color-eight"), QStringLiteral("voice"), ModuleRole::Normal,
                stringsUi(),
                [](int sr, int bs) { return std::make_unique<OrchStringsModule>(sr, bs); }
            },
            ModuleDefinition{
                QStringLiteral("orch-brass"), QStringLiteral("BRASS"), 8,
                QStringLiteral("module-color-five"), QStringLiteral("voice"), ModuleRole::Normal,
                brassUi(),
                [](int sr, int bs) { return std::make_unique<OrchBrassModule>(sr, bs); }
            },
            ModuleDefinition{
                QStringLiteral("orch-winds"), QStringLiteral("WINDS"), 6,
                QStringLiteral("module-color-three"), QStringLiteral("voice"), ModuleRole::Normal,
                windsUi(),
                [](int sr, int bs) { return std::make_unique<OrchWindsModule>(sr, bs); }
            },
            ModuleDefinition{
                QStringLiteral("orch-timpani"), QStringLiteral("TIMPANI"), 6,
                QStringLiteral("module-color-seven"), QStringLiteral("voice"), ModuleRole::Normal,
                timpaniUi(),
                [](int sr, int bs) { return std::make_unique<OrchTimpaniModule>(sr, bs); }
            },
            ModuleDefinition{
                QStringLiteral("orch-harp"), QStringLiteral("HARP"), 6,
                QStringLiteral("module-color-four"), QStringLiteral("voice"), ModuleRole::Normal,
                harpUi(),
                [](int sr, int bs) { return std::make_unique<OrchHarpModule>(sr, bs); }
            },
            ModuleDefinition{
                QStringLiteral("orch-choir"), QStringLiteral("CHOIR"), 8,
                QStringLiteral("module-color-eleven"), QStringLiteral("voice"), ModuleRole::Normal,
                choirUi(),
                [](int sr, int bs) { return std::make_unique<OrchChoirModule>(sr, bs); }
            },
            ModuleDefinition{
                QStringLiteral("orch-hall"), QStringLiteral("HALL"), 6,
                QStringLiteral("module-color-nine"), QStringLiteral("effect"), ModuleRole::Normal,
                hallUi(),
                [](int sr, int bs) { return std::make_unique<OrchHallModule>(sr, bs); }
            },
        };
        return m;
    }();
    return &manifest;
}
