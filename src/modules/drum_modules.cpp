#include "core_modules.h"
#include "drum_synthesis.h"
#include "module_base.h"

#include <QJsonArray>

#include <array>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// KICK - Classic 808 / Beater Analog Bass Drum
// ---------------------------------------------------------------------------
class KickModule : public CoreModuleBase {
public:
    KickModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("kick"), ui, false, sr, bs),
          m_rng(101),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double toneKnob = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double clickKnob = clampVal(param(QStringLiteral("click")), 0.0, 1.0);
        const bool beater = param(QStringLiteral("model")) >= 0.5;

        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        const float *pitchCv = m_inputs[QStringLiteral("pitchCV")].data();
        const float *decayCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *toneCv = m_inputs[QStringLiteral("toneCV")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_ampEnv = 1.0;
                m_pitchEnv = 1.0;
                m_clickEnv = 1.0;
                m_phase = 0.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastTrig = tHigh;

            const double baseHz = expMap(pitchKnob, 32.0, 110.0)
                                  * std::pow(2.0, clampVal(finiteOr(pitchCv[i]), -4.0, 4.0));
            const double decaySec = expMap(clampVal(decayKnob + finiteOr(decayCv[i]) * 0.1, 0.0, 1.0), 0.06, 1.4);
            const double toneNorm = clampVal(toneKnob + finiteOr(toneCv[i]) * 0.1, 0.0, 1.0);

            const double pitchSweep = beater ? (baseHz * 5.2) : (baseHz * 3.6);
            const double freq = clampVal(baseHz + pitchSweep * m_pitchEnv, 20.0, sr * 0.4);
            m_phase = wrapPhase(m_phase + freq / sr);

            double body = std::sin(kTwoPi * m_phase);
            if (beater)
                body = std::tanh(body * (1.2 + toneNorm * 2.5));

            const double clickNoise = (m_rng.nextBipolar() * 0.6 + std::sin(kTwoPi * m_phase * 5.0) * 0.4)
                                      * m_clickEnv * clickKnob * (beater ? 1.1 : 0.65);
            const double raw = (body * m_ampEnv + clickNoise) * m_vel;
            const double cutHz = expMap(toneNorm, 160.0, 9000.0);
            const double filtered = m_svf.process(raw, cutHz, 0.75, sr).lp;

            m_ampEnv *= std::exp(-1.0 / (decaySec * sr));
            m_pitchEnv *= std::exp(-1.0 / ((beater ? 0.022 : 0.032) * sr));
            m_clickEnv *= std::exp(-1.0 / (0.0035 * sr));
            if (m_ampEnv < 1e-6)
                m_ampEnv = 0.0;

            const double y = softLimitVoltage(filtered * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_ampEnv = 0.0;
        m_pitchEnv = 0.0;
        m_clickEnv = 0.0;
        m_lastTrig = false;
        m_svf.reset();
    }

private:
    Pcg32 m_rng;
    DrumSvf m_svf;
    double m_ledDecay;
    double m_phase = 0.0;
    double m_ampEnv = 0.0;
    double m_pitchEnv = 0.0;
    double m_clickEnv = 0.0;
    double m_vel = 1.0;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// BD9 - 909 Club Bass Drum with Scoop EQ & Saturation Drive
// ---------------------------------------------------------------------------
class Bd9Module : public CoreModuleBase {
public:
    Bd9Module(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("bd9"), ui, false, sr, bs),
          m_rng(909),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double sweepAmt = clampVal(param(QStringLiteral("sweepAmt")), 0.0, 1.0);
        const double sweepDcy = clampVal(param(QStringLiteral("sweepDecay")), 0.0, 1.0);
        const double click = clampVal(param(QStringLiteral("click")), 0.0, 1.0);
        const double scoop = clampVal(param(QStringLiteral("scoop")), 0.0, 1.0);
        const double driveKnob = clampVal(param(QStringLiteral("drive")), 0.0, 1.0);

        const float *trig = m_inputs[QStringLiteral("trig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *drvCv = m_inputs[QStringLiteral("driveCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_ampEnv = 1.0;
                m_sweepEnv = 1.0;
                m_clickEnv = 1.0;
                m_phase = 0.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastTrig = tHigh;

            const double baseHz = expMap(pitchKnob, 35.0, 95.0)
                                  * std::pow(2.0, clampVal(finiteOr(vOct[i]), -4.0, 4.0));
            const double dcySec = expMap(clampVal(decayKnob + finiteOr(dcyCv[i]) * 0.1, 0.0, 1.0), 0.07, 1.2);
            const double swSec = expMap(sweepDcy, 0.008, 0.085);
            const double drv = 1.0 + clampVal(driveKnob + finiteOr(drvCv[i]) * 0.1, 0.0, 1.0) * 5.0;

            const double freq = clampVal(baseHz * (1.0 + sweepAmt * 6.5 * m_sweepEnv), 20.0, sr * 0.4);
            m_phase = wrapPhase(m_phase + freq / sr);

            const double core = std::sin(kTwoPi * m_phase) * m_ampEnv;
            const double clickSig = m_clickSvf.process(m_rng.nextBipolar(), 2200.0, 1.2, sr).bp * m_clickEnv * click * 1.3;
            double raw = core + clickSig;
            // Subtle mid-scoop notch around 280 Hz for club clarity
            const double mid = m_scoopSvf.process(raw, 280.0, 1.4, sr).bp;
            raw -= mid * scoop * 0.55;
            const double shaped = std::tanh(raw * drv) * m_vel;

            m_ampEnv *= std::exp(-1.0 / (dcySec * sr));
            m_sweepEnv *= std::exp(-1.0 / (swSec * sr));
            m_clickEnv *= std::exp(-1.0 / (0.0028 * sr));
            if (m_ampEnv < 1e-6)
                m_ampEnv = 0.0;

            const double y = softLimitVoltage(shaped * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_ampEnv = 0.0;
        m_sweepEnv = 0.0;
        m_clickEnv = 0.0;
        m_lastTrig = false;
        m_clickSvf.reset();
        m_scoopSvf.reset();
    }

private:
    Pcg32 m_rng;
    DrumSvf m_clickSvf;
    DrumSvf m_scoopSvf;
    double m_ledDecay;
    double m_phase = 0.0;
    double m_ampEnv = 0.0;
    double m_sweepEnv = 0.0;
    double m_clickEnv = 0.0;
    double m_vel = 1.0;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// SNARE - Analog Dual-Body + Snappy Wire Snare Drum
// ---------------------------------------------------------------------------
class SnareModule : public CoreModuleBase {
public:
    SnareModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("snare"), ui, false, sr, bs),
          m_rng(808),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double snapKnob = clampVal(param(QStringLiteral("snap")), 0.0, 1.0);
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const bool shellMode = param(QStringLiteral("model")) >= 0.5;

        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        const float *pitchCv = m_inputs[QStringLiteral("pitchCV")].data();
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *snapCv = m_inputs[QStringLiteral("snapCV")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_bodyEnv = 1.0;
                m_noiseEnv = 1.0;
                m_phase1 = 0.0;
                m_phase2 = 0.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastTrig = tHigh;

            const double baseHz = expMap(pitchKnob, 110.0, 320.0)
                                  * std::pow(2.0, clampVal(finiteOr(pitchCv[i]), -3.0, 3.0));
            const double dcySec = expMap(clampVal(decayKnob + finiteOr(dcyCv[i]) * 0.1, 0.0, 1.0), 0.04, 0.55);
            const double snap = clampVal(snapKnob + finiteOr(snapCv[i]) * 0.1, 0.0, 1.0);

            const double f1 = baseHz * (1.0 + 0.35 * m_bodyEnv * m_bodyEnv);
            const double f2 = f1 * (shellMode ? 1.59 : 1.85);
            m_phase1 = wrapPhase(m_phase1 + f1 / sr);
            m_phase2 = wrapPhase(m_phase2 + f2 / sr);

            const double body = (std::sin(kTwoPi * m_phase1) * 0.7 + std::sin(kTwoPi * m_phase2) * 0.35) * m_bodyEnv;
            const double wire = m_wireSvf.process(m_rng.nextBipolar(), shellMode ? 3200.0 : 2100.0, 0.9, sr).hp
                                * m_noiseEnv * (0.2 + snap * 1.1);
            const double sig = (body * 0.75 + wire * 0.65) * m_vel;

            m_bodyEnv *= std::exp(-1.0 / (std::max(0.025, dcySec * 0.45) * sr));
            m_noiseEnv *= std::exp(-1.0 / (dcySec * sr));
            if (m_noiseEnv < 1e-6)
                m_noiseEnv = 0.0;

            const double y = softLimitVoltage(sig * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phase1 = 0.0;
        m_phase2 = 0.0;
        m_bodyEnv = 0.0;
        m_noiseEnv = 0.0;
        m_lastTrig = false;
        m_wireSvf.reset();
    }

private:
    Pcg32 m_rng;
    DrumSvf m_wireSvf;
    double m_ledDecay;
    double m_phase1 = 0.0;
    double m_phase2 = 0.0;
    double m_bodyEnv = 0.0;
    double m_noiseEnv = 0.0;
    double m_vel = 1.0;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// SNARE PRO - Head + Rimshot Studio Snare Synthesizer
// ---------------------------------------------------------------------------
class SnareProModule : public CoreModuleBase {
public:
    SnareProModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("snare-pro"), ui, false, sr, bs),
          m_rng(9091),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double tuneKnob = clampVal(param(QStringLiteral("tune")), 0.0, 1.0);
        const double bodyKnob = clampVal(param(QStringLiteral("body")), 0.0, 1.0);
        const double snappyKnob = clampVal(param(QStringLiteral("snappy")), 0.0, 1.0);
        const double wireDcyKnob = clampVal(param(QStringLiteral("wireDecay")), 0.0, 1.0);
        const double toneKnob = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double drive = 1.0 + clampVal(param(QStringLiteral("drive")), 0.0, 1.0) * 3.5;

        const float *trig = m_inputs[QStringLiteral("trig")].data();
        const float *rimTrig = m_inputs[QStringLiteral("rimTrig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *tuneCv = m_inputs[QStringLiteral("tuneCV")].data();
        const float *snapCv = m_inputs[QStringLiteral("snappyCV")].data();
        const float *wireCv = m_inputs[QStringLiteral("wireDecayCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool hHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (hHigh && !m_lastHead) {
                m_headEnv = 1.0;
                m_wireEnv = 1.0;
                m_p1 = 0.0;
                m_p2 = 0.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastHead = hHigh;

            const bool rHigh = std::isfinite(rimTrig[i]) && rimTrig[i] >= 1.0f;
            if (rHigh && !m_lastRim) {
                m_rimEnv = 1.0;
                m_rimP = 0.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastRim = rHigh;

            const double f0 = expMap(tuneKnob, 120.0, 340.0)
                              * std::pow(2.0, clampVal(finiteOr(tuneCv[i]), -3.0, 3.0));
            const double snap = clampVal(snappyKnob + finiteOr(snapCv[i]) * 0.1, 0.0, 1.0);
            const double wireSec = expMap(clampVal(wireDcyKnob + finiteOr(wireCv[i]) * 0.1, 0.0, 1.0), 0.03, 0.65);

            m_p1 = wrapPhase(m_p1 + (f0 * (1.0 + 0.4 * m_headEnv)) / sr);
            m_p2 = wrapPhase(m_p2 + (f0 * 1.72) / sr);
            m_rimP = wrapPhase(m_rimP + (f0 * 4.4) / sr);

            const double head = (std::sin(kTwoPi * m_p1) * 0.65 + std::sin(kTwoPi * m_p2) * 0.35) * m_headEnv * bodyKnob;
            const double rim = (std::sin(kTwoPi * m_rimP) + std::sin(kTwoPi * m_rimP * 2.3) * 0.5) * m_rimEnv * 0.85;
            const double wireCut = expMap(toneKnob, 1100.0, 7500.0);
            const double wire = m_wireSvf.process(m_rng.nextBipolar(), wireCut, 1.1, sr).bp * m_wireEnv * snap * 1.4;

            const double mixed = std::tanh((head + rim + wire) * drive) * m_vel;
            m_headEnv *= std::exp(-1.0 / (0.095 * sr));
            m_wireEnv *= std::exp(-1.0 / (wireSec * sr));
            m_rimEnv *= std::exp(-1.0 / (0.022 * sr));

            const double y = softLimitVoltage(mixed * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_headEnv = 0.0;
        m_wireEnv = 0.0;
        m_rimEnv = 0.0;
        m_p1 = 0.0;
        m_p2 = 0.0;
        m_rimP = 0.0;
        m_lastHead = false;
        m_lastRim = false;
        m_wireSvf.reset();
    }

private:
    Pcg32 m_rng;
    DrumSvf m_wireSvf;
    double m_ledDecay;
    double m_headEnv = 0.0;
    double m_wireEnv = 0.0;
    double m_rimEnv = 0.0;
    double m_p1 = 0.0;
    double m_p2 = 0.0;
    double m_rimP = 0.0;
    double m_vel = 1.0;
    bool m_lastHead = false;
    bool m_lastRim = false;
};

// ---------------------------------------------------------------------------
// HAT - Open / Closed Choked Metallic Hi-Hat
// ---------------------------------------------------------------------------
class HatModule : public CoreModuleBase {
public:
    HatModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("hat"), ui, false, sr, bs),
          m_rng(303),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double sizzle = clampVal(param(QStringLiteral("sizzle")), 0.0, 1.0);
        const double blend = clampVal(param(QStringLiteral("blend")), 0.0, 1.0);
        const bool metalMode = param(QStringLiteral("model")) >= 0.5;

        const float *trigOpen = m_inputs[QStringLiteral("trigOpen")].data();
        const float *trigClosed = m_inputs[QStringLiteral("trigClosed")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double openSec = expMap(decayKnob, 0.08, 1.1);
        const double closedSec = expMap(decayKnob, 0.015, 0.095);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool oHigh = std::isfinite(trigOpen[i]) && trigOpen[i] >= 1.0f;
            if (oHigh && !m_lastOpen) {
                m_env = 1.0;
                m_isOpen = true;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastOpen = oHigh;

            const bool cHigh = std::isfinite(trigClosed[i]) && trigClosed[i] >= 1.0f;
            if (cHigh && !m_lastClosed) {
                // Closed trigger chokes open hat immediately
                m_env = 1.0;
                m_isOpen = false;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastClosed = cHigh;

            const double metal = m_metal.process(metalMode ? 1.35 : 1.0, sr);
            const double noise = m_rng.nextBipolar();
            const double raw = linearInterpolate(metal, noise, blend);
            const double cutHz = expMap(sizzle, 4500.0, 12500.0);
            const double shaped = m_hpSvf.process(raw, cutHz, 1.1, sr).hp * m_env * m_vel;

            const double sec = m_isOpen ? openSec : closedSec;
            m_env *= std::exp(-1.0 / (sec * sr));
            if (m_env < 1e-6)
                m_env = 0.0;

            const double y = softLimitVoltage(shaped * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_metal.reset();
        m_hpSvf.reset();
        m_env = 0.0;
        m_isOpen = false;
        m_lastOpen = false;
        m_lastClosed = false;
    }

private:
    Pcg32 m_rng;
    MetallicBank m_metal;
    DrumSvf m_hpSvf;
    double m_ledDecay;
    double m_env = 0.0;
    double m_vel = 1.0;
    bool m_isOpen = false;
    bool m_lastOpen = false;
    bool m_lastClosed = false;
};

// ---------------------------------------------------------------------------
// CLAP - Stereo Multi-Tap Analog Handclap (909 / 808 / Slap)
// ---------------------------------------------------------------------------
class ClapModule : public CoreModuleBase {
public:
    ClapModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("clap"), ui, false, sr, bs),
          m_rngL(444),
          m_rngR(555),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double toneKnob = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("res")), 0.0, 1.0);
        const double drive = 1.0 + clampVal(param(QStringLiteral("drive")), 0.0, 1.0) * 3.5;
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *trig = m_inputs[QStringLiteral("trig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *toneCv = m_inputs[QStringLiteral("toneCV")].data();
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double gapSec = (mode == 2 ? 0.004 : 0.008) + spreadKnob * 0.016;
        const int burstCount = (mode == 2) ? 2 : 4;
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_burstIdx = 0;
                m_burstTimer = 0;
                m_burstEnv = 1.0;
                m_tailEnv = 0.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastTrig = tHigh;

            if (m_burstIdx < burstCount) {
                if (m_burstTimer <= 0) {
                    m_burstEnv = 1.0;
                    ++m_burstIdx;
                    if (m_burstIdx == burstCount)
                        m_tailEnv = 1.0;
                    else
                        m_burstTimer = std::max(8, static_cast<int>(gapSec * sr));
                } else {
                    --m_burstTimer;
                }
            }

            const double cutHz = expMap(clampVal(toneKnob + finiteOr(toneCv[i]) * 0.1, 0.0, 1.0), 650.0, 3200.0);
            const double dcySec = expMap(clampVal(decayKnob + finiteOr(dcyCv[i]) * 0.1, 0.0, 1.0), 0.04, 0.55);
            const double q = 0.9 + resKnob * 4.5;

            const double env = std::max(m_burstEnv * 0.9, m_tailEnv * 0.85);
            const double nL = m_rngL.nextBipolar();
            const double nR = linearInterpolate(nL, m_rngR.nextBipolar(), 0.25 + spreadKnob * 0.75);

            const double yL = softLimitVoltage(std::tanh(m_svfL.process(nL, cutHz, q, sr).bp * env * drive) * m_vel * 5.0, 5.0);
            const double yR = softLimitVoltage(std::tanh(m_svfR.process(nR, cutHz * 1.04, q, sr).bp * env * drive) * m_vel * 5.0, 5.0);

            m_burstEnv *= std::exp(-1.0 / (0.008 * sr));
            m_tailEnv *= std::exp(-1.0 / (dcySec * sr));

            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peak = std::max(peak, std::max(std::abs(yL), std::abs(yR)));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_burstIdx = 10;
        m_burstTimer = 0;
        m_burstEnv = 0.0;
        m_tailEnv = 0.0;
        m_lastTrig = false;
        m_svfL.reset();
        m_svfR.reset();
    }

private:
    Pcg32 m_rngL;
    Pcg32 m_rngR;
    DrumSvf m_svfL;
    DrumSvf m_svfR;
    double m_ledDecay;
    int m_burstIdx = 10;
    int m_burstTimer = 0;
    double m_burstEnv = 0.0;
    double m_tailEnv = 0.0;
    double m_vel = 1.0;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// ANVIL - Industrial FM / Wavefold Percussion Voice (Skin / Liquid / Metal)
// ---------------------------------------------------------------------------
class AnvilModule : public CoreModuleBase {
public:
    AnvilModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("anvil"), ui, false, sr, bs),
          m_rng(6661),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double morphKnob = clampVal(param(QStringLiteral("morph")), 0.0, 1.0);
        const double harmKnob = clampVal(param(QStringLiteral("harm")), 0.0, 1.0);
        const double foldKnob = clampVal(param(QStringLiteral("fold")), 0.0, 1.0);
        const double atkKnob = clampVal(param(QStringLiteral("attack")), 0.0, 1.0);
        const double dcyKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double noiseAmt = clampVal(param(QStringLiteral("noise")), 0.0, 1.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *trig = m_inputs[QStringLiteral("trig")].data();
        const float *velIn = m_inputs[QStringLiteral("vel")].data();
        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *morphCv = m_inputs[QStringLiteral("morphCV")].data();
        const float *harmCv = m_inputs[QStringLiteral("harmCV")].data();
        const float *foldCv = m_inputs[QStringLiteral("foldCV")].data();
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double atkSec = expMap(atkKnob, 0.0005, 0.08);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_stage = 1; // attack
                m_env = 0.0;
                m_pEnv = 1.0;
                m_vel = clampVal(finiteOr(velIn[i], 10.0) / 10.0, 0.05, 1.0);
            }
            m_lastTrig = tHigh;

            const double dcySec = expMap(clampVal(dcyKnob + finiteOr(dcyCv[i]) * 0.1, 0.0, 1.0), 0.03, 1.5);
            if (m_stage == 1) {
                m_env += 1.0 / std::max(1.0, atkSec * sr);
                if (m_env >= 1.0) {
                    m_env = 1.0;
                    m_stage = 2;
                }
            } else if (m_stage == 2) {
                m_env *= std::exp(-1.0 / (dcySec * sr));
                if (m_env < 1e-6) {
                    m_env = 0.0;
                    m_stage = 0;
                }
            }

            const double baseHz = expMap(pitchKnob, 35.0, 620.0)
                                  * std::pow(2.0, clampVal(finiteOr(vOct[i]), -4.0, 4.0));
            const double morph = clampVal(morphKnob + finiteOr(morphCv[i]) * 0.1, 0.0, 1.0);
            const double harm = clampVal(harmKnob + finiteOr(harmCv[i]) * 0.1, 0.0, 1.0);
            const double fold = clampVal(foldKnob + finiteOr(foldCv[i]) * 0.1, 0.0, 1.0);

            const double pitchMul = (mode == 1) ? (1.0 + 3.2 * m_pEnv) : (mode == 0 ? (1.0 + 1.4 * m_pEnv) : 1.0);
            const double f0 = clampVal(baseHz * pitchMul, 20.0, sr * 0.42);
            const double ratio = (mode == 2) ? (1.414 + harm * 3.1) : (1.0 + std::round(harm * 4.0) * 0.5);

            m_pCar = wrapPhase(m_pCar + f0 / sr);
            m_pMod = wrapPhase(m_pMod + clampVal(f0 * ratio, 20.0, sr * 0.44) / sr);

            const double mod = std::sin(kTwoPi * m_pMod) * (0.2 + morph * 3.8) * m_env;
            double sig = std::sin(kTwoPi * m_pCar + mod);
            if (mode == 2)
                sig = (sig + std::sin(kTwoPi * wrapPhase(m_pCar * 2.76 + mod * 0.7)) * 0.6) * 0.7;
            sig = smoothWavefold(sig, fold);
            sig += m_rng.nextBipolar() * noiseAmt * m_pEnv;

            m_pEnv *= std::exp(-1.0 / (0.025 * sr));
            const double y = softLimitVoltage(sig * m_env * m_vel * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_stage = 0;
        m_env = 0.0;
        m_pEnv = 0.0;
        m_pCar = 0.0;
        m_pMod = 0.0;
        m_lastTrig = false;
    }

private:
    Pcg32 m_rng;
    double m_ledDecay;
    int m_stage = 0;
    double m_env = 0.0;
    double m_pEnv = 0.0;
    double m_pCar = 0.0;
    double m_pMod = 0.0;
    double m_vel = 1.0;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// FOLD PERC - 6-Oscillator Additive Wavefolding Percussion Synthesizer (BIA)
// ---------------------------------------------------------------------------
class FoldPercModule : public CoreModuleBase {
public:
    FoldPercModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("fold-perc"), ui, false, sr, bs),
          m_rng(1010),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void process() override {
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double atkKnob = clampVal(param(QStringLiteral("attack")), 0.0, 1.0);
        const double dcyKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double morphKnob = clampVal(param(QStringLiteral("morph")), 0.0, 1.0);
        const double harmKnob = clampVal(param(QStringLiteral("harmonic")), 0.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double foldKnob = clampVal(param(QStringLiteral("fold")), 0.0, 1.0);
        const int modeKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));
        const int rangeKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("range"))), 0.0, 2.0));
        const bool studioOs = param(QStringLiteral("studio")) >= 0.5;
        const bool hitBtn = param(QStringLiteral("hit")) >= 0.5;

        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        const float *pitchCv = m_inputs[QStringLiteral("pitchCV")].data();
        const float *atkCv = m_inputs[QStringLiteral("attackCV")].data();
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *morphCv = m_inputs[QStringLiteral("morphCV")].data();
        const float *harmCv = m_inputs[QStringLiteral("harmonicCV")].data();
        const float *spreadCv = m_inputs[QStringLiteral("spreadCV")].data();
        const float *foldCv = m_inputs[QStringLiteral("foldCV")].data();
        const float *modeCv = m_inputs[QStringLiteral("modeCV")].data();
        const float *rangeCv = m_inputs[QStringLiteral("rangeCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        if (hitBtn && !m_lastHitBtn) {
            m_env = 1.0;
            m_pEnv = 1.0;
            m_phases.fill(0.0);
        }
        m_lastHitBtn = hitBtn;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_env = 1.0;
                m_pEnv = 1.0;
                m_phases.fill(0.0);
            }
            m_lastTrig = tHigh;

            const int mode = static_cast<int>(clampVal(std::round(modeKnob + finiteOr(modeCv[i]) * 0.4), 0.0, 2.0));
            const int range = static_cast<int>(clampVal(std::round(rangeKnob + finiteOr(rangeCv[i]) * 0.4), 0.0, 2.0));
            const double rangeMult = (range == 0) ? 0.5 : (range == 1 ? 1.0 : 2.0);
            const double baseHz = expMap(pitchKnob, 36.0, 440.0) * rangeMult
                                  * std::pow(2.0, clampVal(finiteOr(pitchCv[i]), 0.0, 8.0) * 0.5);

            const double atk = clampVal(atkKnob + finiteOr(atkCv[i]) * 0.2, 0.0, 1.0);
            const double dcySec = expMap(clampVal(dcyKnob + finiteOr(dcyCv[i]) * 0.2, 0.0, 1.0), 0.025, 1.6);
            const double morph = clampVal(morphKnob + finiteOr(morphCv[i]) * 0.2, 0.0, 1.0);
            const double harm = clampVal(harmKnob + finiteOr(harmCv[i]) * 0.2, 0.0, 1.0);
            const double spread = clampVal(spreadKnob + finiteOr(spreadCv[i]) * 0.2, 0.0, 1.0);
            const double fold = clampVal(foldKnob + finiteOr(foldCv[i]) * 0.2, 0.0, 1.0);

            const double pitchDrop = (mode == 1 ? 4.5 : (mode == 0 ? 1.8 : 0.3)) * (0.2 + atk);
            const double f0 = clampVal(baseHz * (1.0 + pitchDrop * m_pEnv), 18.0, sr * 0.4);

            double sum = 0.0;
            for (int o = 0; o < 6; ++o) {
                const double idx = static_cast<double>(o + 1);
                const double spreadRatio = (mode == 2)
                                               ? std::pow(idx, 1.0 + spread * 0.65) * (1.0 + (o & 1) * 0.17)
                                               : (1.0 + o * (0.5 + spread * 1.2));
                const double freq = clampVal(f0 * spreadRatio, 18.0, sr * 0.44);
                m_phases[static_cast<size_t>(o)] = wrapPhase(m_phases[static_cast<size_t>(o)] + freq / sr);
                const double ph = m_phases[static_cast<size_t>(o)];

                const double sSine = std::sin(kTwoPi * ph);
                const double sTri = 4.0 * std::abs(ph - 0.5) - 1.0;
                const double sSaw = 2.0 * ph - 1.0;
                const double w = morph < 0.5
                                     ? linearInterpolate(sSine, sTri, morph * 2.0)
                                     : linearInterpolate(sTri, sSaw, (morph - 0.5) * 2.0);
                const double partialGain = (o == 0) ? 1.0 : (harm / std::sqrt(idx));
                sum += w * partialGain;
            }
            sum = sum * 0.45 + m_rng.nextBipolar() * (1.0 - atk) * 0.25 * m_pEnv;

            double folded = 0.0;
            if (studioOs) {
                const double even = m_os.up(sum);
                const double odd = m_os.odd;
                folded = m_os.down(smoothWavefold(even, fold), smoothWavefold(odd, fold));
            } else {
                folded = smoothWavefold(sum, fold);
            }

            if (dampKnob > 0.01) {
                const double cut = expMap(1.0 - dampKnob, 220.0, 14000.0);
                folded = m_dampSvf.process(folded, cut, 0.8, sr).lp;
            }

            m_env *= std::exp(-1.0 / (dcySec * sr));
            m_pEnv *= std::exp(-1.0 / ((0.008 + atk * 0.045) * sr));
            if (m_env < 1e-6)
                m_env = 0.0;

            const double y = softLimitVoltage(folded * m_env * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phases.fill(0.0);
        m_os.reset();
        m_dampSvf.reset();
        m_env = 0.0;
        m_pEnv = 0.0;
        m_lastTrig = false;
        m_lastHitBtn = false;
    }

private:
    Pcg32 m_rng;
    Oversampler2x m_os;
    DrumSvf m_dampSvf;
    std::array<double, 6> m_phases{};
    double m_ledDecay;
    double m_env = 0.0;
    double m_pEnv = 0.0;
    bool m_lastTrig = false;
    bool m_lastHitBtn = false;
};

// ---------------------------------------------------------------------------
// SLICE SAMPLER - Dual-Deck Factory-Kit & Live-Recording Breakbeat Slicer
// ---------------------------------------------------------------------------
class SliceSamplerModule : public CoreModuleBase {
public:
    static constexpr int kMaxRecSeconds = 4;

    SliceSamplerModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("slice-sampler"), ui, false, sr, bs),
          m_rng(4242) {
        buildFactoryKits(sr);
        for (int d = 0; d < 2; ++d)
            m_recBuf[d].assign(static_cast<size_t>(sr * kMaxRecSeconds), 0.0f);
    }

    void process() override {
        const int kitIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("kit"))), 0.0, 4.0));
        static const QString kSuffix[2] = {QStringLiteral("A"), QStringLiteral("B")};

        for (int d = 0; d < 2; ++d) {
            const QString &suf = kSuffix[d];
            const double tuneSemi = clampVal(param(QStringLiteral("tune") + suf), -24.0, 24.0);
            const double level = clampVal(param(QStringLiteral("level") + suf), 0.0, 1.0);
            const int sliceKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("slice") + suf)), 1.0, 32.0));
            const int count = static_cast<int>(clampVal(std::round(param(QStringLiteral("count") + suf)), 1.0, 32.0));
            const bool useRec = param(QStringLiteral("source") + suf) >= 0.5;
            const int playMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("playMode") + suf)), 0.0, 3.0));
            const int order = static_cast<int>(clampVal(std::round(param(QStringLiteral("order") + suf)), 0.0, 3.0));
            const bool audBtn = param(QStringLiteral("audition") + suf) >= 0.5;
            const bool stopBtn = param(QStringLiteral("stop") + suf) >= 0.5;
            const bool recBtn = param(QStringLiteral("record") + suf) >= 0.5;

            const float *trig = m_inputs[QStringLiteral("trig") + suf].data();
            const float *cv1 = m_inputs[QStringLiteral("cv1") + suf].data();
            const float *cv2 = m_inputs[QStringLiteral("cv2") + suf].data();
            const float *recIn = m_inputs[QStringLiteral("rec") + suf].data();
            float *out = m_outputs[QStringLiteral("out") + suf].data();

            Deck &dk = m_decks[d];
            const auto &srcBuf = (useRec && dk.recLength > 64) ? m_recBuf[d] : m_factoryKits[static_cast<size_t>(kitIdx)];
            const int srcLen = (useRec && dk.recLength > 64) ? dk.recLength : static_cast<int>(srcBuf.size());

            if (stopBtn && !dk.lastStopBtn) {
                dk.playing = false;
                dk.recording = false;
            }
            dk.lastStopBtn = stopBtn;

            if (recBtn && !dk.lastRecBtn) {
                dk.recording = !dk.recording;
                if (dk.recording) {
                    dk.recPos = 0;
                    dk.recLength = 0;
                }
            }
            dk.lastRecBtn = recBtn;

            const bool audRise = audBtn && !dk.lastAudBtn;
            dk.lastAudBtn = audBtn;

            const double baseSpeed = std::pow(2.0, tuneSemi / 12.0);
            for (int i = 0; i < m_blockSize; ++i) {
                if (dk.recording) {
                    if (dk.recPos < static_cast<int>(m_recBuf[d].size())) {
                        m_recBuf[d][static_cast<size_t>(dk.recPos)] = static_cast<float>(finiteOr(recIn[i]) / 5.0);
                        ++dk.recPos;
                        dk.recLength = dk.recPos;
                    } else {
                        dk.recording = false;
                    }
                }

                const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
                const bool fire = (tHigh && !dk.lastTrig) || (i == 0 && audRise);
                dk.lastTrig = tHigh;

                if (fire && srcLen > 8) {
                    int sIdx = (sliceKnob - 1) % count;
                    if (order == 1)
                        sIdx = (dk.seqSlice++) % count;
                    else if (order == 2)
                        sIdx = static_cast<int>(m_rng.bounded(static_cast<uint32_t>(count)));
                    else if (order == 3)
                        sIdx = (count - 1 - ((dk.seqSlice++) % count));
                    // CV1 offsets slice index
                    sIdx = ((sIdx + static_cast<int>(std::round(finiteOr(cv1[i]) * 2.0))) % count + count) % count;

                    const int sliceLen = std::max(16, srcLen / count);
                    dk.start = sIdx * sliceLen;
                    dk.end = std::min(srcLen, dk.start + sliceLen);
                    dk.reverse = (playMode == 1);
                    dk.loop = (playMode == 2);
                    dk.playPos = dk.reverse ? static_cast<double>(dk.end - 1) : static_cast<double>(dk.start);
                    dk.playing = true;
                }

                double sample = 0.0;
                if (dk.playing && srcLen > 0) {
                    const double speed = baseSpeed * std::pow(2.0, clampVal(finiteOr(cv2[i]), -3.0, 3.0));
                    const int i0 = std::clamp(static_cast<int>(std::floor(dk.playPos)), 0, srcLen - 1);
                    const int i1 = std::min(srcLen - 1, i0 + 1);
                    const double frac = dk.playPos - std::floor(dk.playPos);
                    sample = linearInterpolate(srcBuf[static_cast<size_t>(i0)], srcBuf[static_cast<size_t>(i1)], frac);

                    dk.playPos += dk.reverse ? -speed : speed;
                    if (!dk.reverse && dk.playPos >= dk.end) {
                        if (dk.loop)
                            dk.playPos = dk.start;
                        else
                            dk.playing = false;
                    } else if (dk.reverse && dk.playPos < dk.start) {
                        if (dk.loop)
                            dk.playPos = dk.end - 1;
                        else
                            dk.playing = false;
                    }
                }
                out[i] = static_cast<float>(softLimitVoltage(sample * level * 5.0, 5.0));
            }

            m_leds[QStringLiteral("playing") + suf] = dk.playing ? 1.0 : 0.0;
            m_leds[QStringLiteral("recording") + suf] = dk.recording ? 1.0 : 0.0;
        }
    }

    void reset() override {
        resetBaseBuffers();
        for (int d = 0; d < 2; ++d) {
            m_decks[d].playing = false;
            m_decks[d].recording = false;
            m_decks[d].lastTrig = false;
        }
    }

private:
    struct Deck {
        bool playing = false;
        bool recording = false;
        bool reverse = false;
        bool loop = false;
        double playPos = 0.0;
        int start = 0;
        int end = 0;
        int seqSlice = 0;
        int recPos = 0;
        int recLength = 0;
        bool lastTrig = false;
        bool lastAudBtn = false;
        bool lastStopBtn = false;
        bool lastRecBtn = false;
    };

    void buildFactoryKits(int sr) {
        const int sliceSamples = std::max(512, sr / 4); // 4 distinct 250ms hits per 1-second kit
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
                    if (s == 0) { // Kick
                        const double f = 45.0 + k * 6.0 + 180.0 * std::exp(-t * 38.0);
                        ph = wrapPhase(ph + f / sr);
                        v = std::sin(kTwoPi * ph) * std::exp(-t * 9.0);
                    } else if (s == 1) { // Snare
                        ph = wrapPhase(ph + (170.0 + k * 20.0) / sr);
                        v = (std::sin(kTwoPi * ph) * 0.5 + rng.nextBipolar() * 0.65) * std::exp(-t * 16.0);
                    } else if (s == 2) { // Hat
                        v = (rng.nextBipolar() - (i > 0 ? buf[static_cast<size_t>(s * sliceSamples + i - 1)] * 0.5 : 0.0))
                            * std::exp(-t * 28.0);
                    } else { // Perc / Chord stab
                        const double f = 220.0 * std::pow(2.0, k * 2.0 / 12.0);
                        ph = wrapPhase(ph + f / sr);
                        v = (std::sin(kTwoPi * ph) + 0.5 * std::sin(kTwoPi * ph * 1.5)) * 0.6 * std::exp(-t * 12.0);
                    }
                    buf[static_cast<size_t>(s * sliceSamples + i)] = static_cast<float>(clampVal(v, -1.0, 1.0));
                }
            }
        }
    }

    Pcg32 m_rng;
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
            makeModeButton(QStringLiteral("playModeA"), QStringLiteral("PlyA"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeModeButton(QStringLiteral("orderA"), QStringLiteral("OrdA"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeModeButton(QStringLiteral("methodA"), QStringLiteral("CutA"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeModeButton(QStringLiteral("assign1A"), QStringLiteral("A1"), 1.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("assign2A"), QStringLiteral("A2"), 2.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("assign3A"), QStringLiteral("A3"), 0.0, {0.0, 1.0, 2.0, 3.0, 4.0}),
            makeModeButton(QStringLiteral("sourceB"), QStringLiteral("SrcB"), 0.0, {0.0, 1.0}, {QStringLiteral("KitB"), QStringLiteral("RecB")}),
            makeModeButton(QStringLiteral("playModeB"), QStringLiteral("PlyB"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeModeButton(QStringLiteral("orderB"), QStringLiteral("OrdB"), 0.0, {0.0, 1.0, 2.0, 3.0}),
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
