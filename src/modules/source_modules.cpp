#include "core_modules.h"
#include "module_base.h"

#include <QJsonObject>

#include <array>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// VCO - CEM3340 PolyBLEP Analog Oscillator (±5V outputs)
// ---------------------------------------------------------------------------
class VcoModule : public CoreModuleBase {
public:
    VcoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vco"), ui, false, sr, bs),
          m_pitchSlew(sr, 5.0),
          m_pwmSlew(sr, 2.0) {
        m_pwmSlew.reset(0.5);
    }

    void process() override {
        const double base = expMap(param(QStringLiteral("coarse")), 4.3, 22000.0);
        const double fine = param(QStringLiteral("fine"));
        m_pitchSlew.setTimeMs(std::max(0.1, param(QStringLiteral("glide"))));

        const float *vOctIn = m_inputs[QStringLiteral("vOct")].data();
        const float *fmIn = m_inputs[QStringLiteral("fm")].data();
        const float *pwmIn = m_inputs[QStringLiteral("pwm")].data();
        const float *syncIn = m_inputs[QStringLiteral("sync")].data();
        float *tri = m_outputs[QStringLiteral("triangle")].data();
        float *saw = m_outputs[QStringLiteral("ramp")].data();
        float *sqr = m_outputs[QStringLiteral("pulse")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double vOctVal = clampVal(finiteOr(vOctIn[i]), -8.0, 8.0);
            const double fmVal = finiteOr(fmIn[i]);
            const double pwmVal = finiteOr(pwmIn[i], 2.5);
            const double syncVal = finiteOr(syncIn[i]);

            const double targetDuty = 0.05 + clampVal(pwmVal, 0.0, 5.0) / 5.0 * 0.90;
            const double smoothedVOct = m_pitchSlew.process(vOctVal);
            const double smoothedDuty = m_pwmSlew.process(targetDuty);

            const double requestedFreq =
                base * std::pow(2.0, smoothedVOct) * std::pow(2.0, fine / 12.0) + fmVal * 200.0;
            const double freq = clampVal(requestedFreq, 0.0, m_sampleRate * 0.45);
            const double inc = freq / m_sampleRate;

            const bool syncHigh = syncVal >= 1.0;
            if (!m_lastSync && syncHigh)
                m_phase = 0.0;
            m_lastSync = syncHigh;

            m_phase = wrapPhase(m_phase + inc);
            const double t = m_phase;

            const double sawVal = 2.0 * t - 1.0 - polyBlep(t, inc);
            const double sqrVal = (t < smoothedDuty ? 1.0 : -1.0)
                                  + polyBlep(t, inc)
                                  - polyBlep(wrapPhase(t - smoothedDuty), inc);
            const double triVal = 4.0 * std::abs(t - 0.5) - 1.0;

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

// ---------------------------------------------------------------------------
// NSE - Digital White / Sample-Rate-Reduced Noise + Triggered VCA Mode
// ---------------------------------------------------------------------------
class NseModule : public CoreModuleBase {
public:
    NseModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("nse"), ui, false, sr, bs),
          m_rng(1337),
          m_envDecay(std::exp(-1.0 / (0.045 * sr))) {}

    void process() override {
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const bool vcaMode = param(QStringLiteral("vcaMode")) >= 0.5;
        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        float *out = m_outputs[QStringLiteral("noise")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double stepFreq = expMap(rate, 25.0, sr);
        const double inc = std::min(1.0, stepFreq / sr);

        double peak = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (tHigh && !m_lastTrig) {
                m_env = 1.0;
                if (!vcaMode)
                    m_held = m_rng.nextBipolar() * 5.0;
            }
            m_lastTrig = tHigh;

            m_phase += inc;
            if (m_phase >= 1.0) {
                m_phase -= std::floor(m_phase);
                m_held = m_rng.nextBipolar() * 5.0;
            }

            const double y = vcaMode ? (m_held * m_env) : m_held;
            m_env *= m_envDecay;
            if (m_env < 1e-6)
                m_env = 0.0;
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("active")] = clampVal(peak / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_rng.reseed(1337);
        m_phase = 0.0;
        m_held = 0.0;
        m_env = 0.0;
        m_lastTrig = false;
    }

private:
    Pcg32 m_rng;
    double m_envDecay;
    double m_phase = 0.0;
    double m_held = 0.0;
    double m_env = 0.0;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// WAVE - Dual-Collection 5-Bank Morphing Wavetable Oscillator
// ---------------------------------------------------------------------------
class WavetableModule : public CoreModuleBase {
public:
    static constexpr int kTableSize = 256;
    static constexpr int kFrames = 8;
    static constexpr int kBanks = 5;

    WavetableModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("wavetable"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        const auto &tables = wavetables();
        const double coarse = clampVal(param(QStringLiteral("coarse")), 0.0, 1.0);
        const double fine = clampVal(param(QStringLiteral("fine")), -6.0, 6.0);
        const double bankKnob = clampVal(param(QStringLiteral("bank")), 0.0, 4.0);
        const double posKnob = clampVal(param(QStringLiteral("position")), 0.0, 1.0);
        const double scanAmt = clampVal(param(QStringLiteral("scanAmt")), 0.0, 1.0);
        const double fmAmt = clampVal(param(QStringLiteral("fmAmt")), 0.0, 1.0);
        const double level = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const bool smooth = param(QStringLiteral("interp")) >= 0.5;
        const int col = param(QStringLiteral("collection")) >= 0.5 ? 1 : 0;

        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *fm = m_inputs[QStringLiteral("fm")].data();
        const float *posCv = m_inputs[QStringLiteral("position")].data();
        const float *bankCv = m_inputs[QStringLiteral("bankCv")].data();
        const float *sync = m_inputs[QStringLiteral("sync")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double baseFreq = expMap(coarse, 16.35, 4186.0);
        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;
        bool synced = false;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool sHigh = std::isfinite(sync[i]) && sync[i] >= 1.0f;
            if (sHigh && !m_lastSync) {
                m_phase = 0.0;
                synced = true;
            }
            m_lastSync = sHigh;

            const double pitch = clampVal(finiteOr(vOct[i]), -10.0, 10.0);
            const double fmMod = finiteOr(fm[i]) * fmAmt * 300.0;
            const double freq = clampVal(baseFreq * std::pow(2.0, pitch + fine / 12.0) + fmMod,
                                         0.5, sr * 0.45);
            m_phase = wrapPhase(m_phase + freq / sr);

            const int bIdx = static_cast<int>(
                clampVal(std::round(bankKnob + finiteOr(bankCv[i]) * 0.8), 0.0, 4.0));
            const double pNorm = clampVal(posKnob + (finiteOr(posCv[i]) / 5.0) * scanAmt, 0.0, 1.0);
            const double framePos = pNorm * (kFrames - 1);
            const int f0 = std::min(kFrames - 1, static_cast<int>(std::floor(framePos)));
            const int f1 = std::min(kFrames - 1, f0 + 1);
            const double fFrac = smooth ? (framePos - f0) : 0.0;

            const double tablePos = m_phase * kTableSize;
            const int idx0 = static_cast<int>(tablePos) & (kTableSize - 1);
            const int idx1 = (idx0 + 1) & (kTableSize - 1);
            const double tFrac = tablePos - std::floor(tablePos);

            const auto &tbl0 = tables[static_cast<size_t>(col * kBanks + bIdx)][static_cast<size_t>(f0)];
            const auto &tbl1 = tables[static_cast<size_t>(col * kBanks + bIdx)][static_cast<size_t>(f1)];
            const double s0 = linearInterpolate(tbl0[static_cast<size_t>(idx0)], tbl0[static_cast<size_t>(idx1)], tFrac);
            const double s1 = linearInterpolate(tbl1[static_cast<size_t>(idx0)], tbl1[static_cast<size_t>(idx1)], tFrac);
            const double sample = linearInterpolate(s0, s1, fFrac) * 5.0 * level;

            out[i] = static_cast<float>(softLimitVoltage(sample, 5.0));
            peak = std::max(peak, std::abs(sample));
        }

        m_leds[QStringLiteral("level")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("level")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("sync")] = synced ? 1.0 : m_leds[QStringLiteral("sync")] * m_ledDecay;
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_lastSync = false;
    }

private:
    using Frame = std::array<float, kTableSize>;
    using Bank = std::array<Frame, kFrames>;

    static const std::array<Bank, kBanks * 2> &wavetables() {
        static const std::array<Bank, kBanks * 2> kTables = []() {
            std::array<Bank, kBanks * 2> all{};
            for (int col = 0; col < 2; ++col) {
                for (int b = 0; b < kBanks; ++b) {
                    for (int f = 0; f < kFrames; ++f) {
                        const double morph = static_cast<double>(f) / (kFrames - 1);
                        double maxV = 1e-6;
                        for (int n = 0; n < kTableSize; ++n) {
                            const double ph = static_cast<double>(n) / kTableSize;
                            const double a = kTwoPi * ph;
                            double v = 0.0;
                            if (col == 0) {
                                switch (b) {
                                case 0: // Analog morph: sine -> tri -> saw -> pulse
                                    v = (1.0 - morph) * std::sin(a)
                                        + morph * (std::sin(a) + 0.5 * std::sin(2.0 * a) + 0.33 * std::sin(3.0 * a)
                                                   + 0.25 * std::sin(4.0 * a) + 0.2 * std::sin(5.0 * a));
                                    break;
                                case 1: // Vocal formants
                                    v = std::sin(a) + 0.7 * std::sin((2.0 + morph * 5.0) * a)
                                        + 0.4 * std::sin((5.0 + morph * 6.0) * a);
                                    break;
                                case 2: // Harmonic organ drawbars
                                    for (int h = 1; h <= 8; ++h)
                                        v += std::sin(h * a) * std::pow(0.5 + 0.45 * morph, h - 1) / h;
                                    break;
                                case 3: // Phase-modulated FM bells
                                    v = std::sin(a + (0.2 + morph * 3.5) * std::sin(3.0 * a));
                                    break;
                                default: // Wavefolded Chebyshev
                                    v = std::sin(a * (1.0 + morph * 0.5) + morph * 2.2 * std::sin(2.0 * a))
                                        + 0.4 * std::cos(5.0 * a * (1.0 + 0.5 * morph));
                                    break;
                                }
                            } else {
                                switch (b) {
                                case 0: // Studio warm brass
                                    for (int h = 1; h <= 10; ++h)
                                        v += std::sin(h * a) * std::exp(-0.18 * h * (1.2 - morph)) / std::sqrt(h);
                                    break;
                                case 1: // Hollow woodwind (odd harmonics)
                                    for (int h = 1; h <= 11; h += 2)
                                        v += std::sin(h * a) * std::pow(0.4 + 0.55 * morph, (h - 1) * 0.5) / h;
                                    break;
                                case 2: // PPG glass digital
                                    v = 0.6 * std::sin(a) + 0.5 * std::sin((4.0 + std::round(morph * 6.0)) * a)
                                        + 0.35 * std::sin((7.0 + std::round(morph * 5.0)) * a);
                                    break;
                                case 3: // Sync-like sweep
                                    v = std::sin(a * (1.0 + morph * 5.0)) * (1.0 - ph);
                                    break;
                                default: // Metallic cluster
                                    v = std::sin(a) + 0.6 * std::sin(2.76 * a * (1.0 + morph))
                                        + 0.5 * std::sin(5.40 * a) + 0.3 * std::sin(8.93 * a);
                                    break;
                                }
                            }
                            all[static_cast<size_t>(col * kBanks + b)][static_cast<size_t>(f)][static_cast<size_t>(n)] =
                                static_cast<float>(v);
                            maxV = std::max(maxV, std::abs(v));
                        }
                        for (float &s : all[static_cast<size_t>(col * kBanks + b)][static_cast<size_t>(f)])
                            s = static_cast<float>(s / maxV);
                    }
                }
            }
            return all;
        }();
        return kTables;
    }

    double m_ledDecay;
    double m_phase = 0.0;
    bool m_lastSync = false;
};

// ---------------------------------------------------------------------------
// CPLX VCO - Thru-Zero FM & Harmonic Complex Oscillator
// ---------------------------------------------------------------------------
class ComplexVcoModule : public CoreModuleBase {
public:
    ComplexVcoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("complex-vco"), ui, false, sr, bs),
          m_acCoeff(std::exp(-kTwoPi * 12.0 / sr)) {}

    void process() override {
        const double coarse = clampVal(param(QStringLiteral("coarse")), 0.0, 1.0);
        const double fine = clampVal(param(QStringLiteral("fine")), -12.0, 12.0);
        const bool lfMode = param(QStringLiteral("range")) >= 0.5;
        const double expFmAmt = clampVal(param(QStringLiteral("expFmAmt")), -1.0, 1.0);
        const double tzFmAmt = clampVal(param(QStringLiteral("tzFmAmt")), -1.0, 1.0);
        const bool tzAc = param(QStringLiteral("tzFmAc")) >= 0.5;
        const bool tzBias = param(QStringLiteral("tzFmBias")) >= 0.5;
        const double phaseAmt = clampVal(param(QStringLiteral("phaseAmt")), -1.0, 1.0);
        const double fundLvl = clampVal(param(QStringLiteral("fundLevel")), -1.0, 1.0);
        const double evenLvl = clampVal(param(QStringLiteral("evenLevel")), -1.0, 1.0);
        const double oddLvl = clampVal(param(QStringLiteral("oddLevel")), -1.0, 1.0);

        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *expFm = m_inputs[QStringLiteral("expFm")].data();
        const float *tzFm = m_inputs[QStringLiteral("tzFm")].data();
        const float *phaseCv = m_inputs[QStringLiteral("phase")].data();
        const float *resetIn = m_inputs[QStringLiteral("reset")].data();
        const float *flipIn = m_inputs[QStringLiteral("flip")].data();
        const float *fundAm = m_inputs[QStringLiteral("fundAm")].data();
        const float *evenAm = m_inputs[QStringLiteral("evenAm")].data();
        const float *oddAm = m_inputs[QStringLiteral("oddAm")].data();

        float *outCore = m_outputs[QStringLiteral("core")].data();
        float *outFund = m_outputs[QStringLiteral("fund")].data();
        float *outEven = m_outputs[QStringLiteral("even")].data();
        float *outOdd = m_outputs[QStringLiteral("odd")].data();
        float *outFull = m_outputs[QStringLiteral("full")].data();

        const double baseFreq = lfMode ? expMap(coarse, 0.05, 80.0) : expMap(coarse, 16.35, 4186.0);
        const double sr = static_cast<double>(m_sampleRate);
        double lastCore = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rst = std::isfinite(resetIn[i]) && resetIn[i] >= 1.0f;
            if (rst && !m_lastReset)
                m_phase = 0.0;
            m_lastReset = rst;

            const bool flp = std::isfinite(flipIn[i]) && flipIn[i] >= 1.0f;
            if (flp && !m_lastFlip)
                m_dir = -m_dir;
            m_lastFlip = flp;

            const double pitch = clampVal(finiteOr(vOct[i]) + finiteOr(expFm[i]) * expFmAmt, -10.0, 10.0);
            const double carrierFreq = baseFreq * std::pow(2.0, pitch + fine / 12.0);

            double tzRaw = finiteOr(tzFm[i], 5.0);
            if (tzAc) {
                m_acLp = m_acLp * m_acCoeff + tzRaw * (1.0 - m_acCoeff);
                tzRaw -= m_acLp;
            }
            const double tzScale = tzBias ? (tzRaw / 5.0) : (1.0 + (tzRaw / 5.0) * tzFmAmt * 4.0);
            const double effectiveFreq = clampVal(carrierFreq * tzScale * m_dir, -sr * 0.45, sr * 0.45);
            m_phase = wrapPhase(m_phase + effectiveFreq / sr);

            const double pMod = wrapPhase(m_phase + (finiteOr(phaseCv[i]) / 5.0) * phaseAmt * 0.5);
            const double theta = kTwoPi * pMod;

            const double coreTri = 4.0 * std::abs(pMod - 0.5) - 1.0;
            const double fund = std::sin(theta);
            const double even = std::sin(2.0 * theta) * 0.65 + std::sin(4.0 * theta) * 0.35;
            const double odd = std::sin(3.0 * theta) * 0.65 + std::sin(5.0 * theta) * 0.35;

            const double fG = fundLvl * (finiteOr(fundAm[i], 5.0) / 5.0);
            const double eG = evenLvl * (finiteOr(evenAm[i], 5.0) / 5.0);
            const double oG = oddLvl * (finiteOr(oddAm[i], 5.0) / 5.0);
            const double full = (fund * fG + even * eG + odd * oG);

            outCore[i] = static_cast<float>(softLimitVoltage(coreTri * 5.0, 5.0));
            outFund[i] = static_cast<float>(softLimitVoltage(fund * 5.0, 5.0));
            outEven[i] = static_cast<float>(softLimitVoltage(even * 5.0, 5.0));
            outOdd[i] = static_cast<float>(softLimitVoltage(odd * 5.0, 5.0));
            outFull[i] = static_cast<float>(softLimitVoltage(full * 4.0, 5.0));
            lastCore = coreTri;
        }

        m_leds[QStringLiteral("positive")] = lastCore >= 0.0 ? clampVal(lastCore, 0.0, 1.0) : 0.0;
        m_leds[QStringLiteral("negative")] = lastCore < 0.0 ? clampVal(-lastCore, 0.0, 1.0) : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_dir = 1.0;
        m_acLp = 0.0;
        m_lastReset = false;
        m_lastFlip = false;
    }

private:
    double m_acCoeff;
    double m_phase = 0.0;
    double m_dir = 1.0;
    double m_acLp = 0.0;
    bool m_lastReset = false;
    bool m_lastFlip = false;
};

// ---------------------------------------------------------------------------
// ENSEMBLE - 16-Oscillator Harmonic & Chord Ensemble Voice (4ms-inspired)
// ---------------------------------------------------------------------------
class EnsembleVcoModule : public CoreModuleBase {
public:
    static constexpr int kMaxOsc = 16;

    EnsembleVcoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("ensemble-vco"), ui, false, sr, bs),
          m_rng(404) {
        m_phases.fill(0.0);
        m_frozenRatios.fill(1.0);
        for (int i = 0; i < kMaxOsc; ++i)
            m_driftPhase[static_cast<size_t>(i)] = m_rng.nextUnit();
    }

    void process() override {
        static const double kScaleIntervals[10][8] = {
            {0, 12, 19, 24, 28, 31, 34, 36}, // 0: harmonic series
            {0, 2, 4, 5, 7, 9, 11, 12},      // 1: major
            {0, 2, 3, 5, 7, 8, 10, 12},      // 2: minor
            {0, 4, 7, 11, 12, 16, 19, 23},   // 3: maj7
            {0, 3, 7, 10, 12, 15, 19, 22},   // 4: min7
            {0, 2, 7, 12, 14, 19, 24, 26},   // 5: sus2/5ths
            {0, 2, 4, 7, 9, 12, 14, 16},     // 6: pentatonic maj
            {0, 3, 5, 7, 10, 12, 15, 17},    // 7: pentatonic min
            {0, 2, 4, 6, 8, 10, 12, 14},     // 8: wholetone
            {0, 7, 12, 19, 24, 31, 36, 43},  // 9: fifths stack
        };

        const double rootKnob = clampVal(param(QStringLiteral("root")), 0.0, 1.0);
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), -2.0, 2.0);
        const double fineKnob = clampVal(param(QStringLiteral("fine")), -1.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double scaleKnob = clampVal(param(QStringLiteral("scale")), 0.0, 9.0);
        const int scaleGroup = static_cast<int>(clampVal(std::round(param(QStringLiteral("scaleGroup"))), 0.0, 2.0));
        const double detune = clampVal(param(QStringLiteral("detune")), 0.0, 1.0);
        const bool brassWave = param(QStringLiteral("wave")) >= 0.5;
        const double drift = clampVal(param(QStringLiteral("drift")), 0.0, 1.0);
        const int oscCount = static_cast<int>(clampVal(std::round(param(QStringLiteral("oscillatorCount"))), 1.0, 16.0));
        const double balanceKnob = clampVal(param(QStringLiteral("balance")), 0.0, 1.0);
        const double crossFmKnob = clampVal(param(QStringLiteral("crossFm")), 0.0, 1.0);
        const double twistKnob = clampVal(param(QStringLiteral("twist")), 0.0, 1.0);
        const double warpKnob = clampVal(param(QStringLiteral("warp")), 0.0, 1.0);
        const int stereoMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("stereoMode"))), 0.0, 2.0));
        const bool frozenParam = param(QStringLiteral("freeze")) >= 0.5;
        const bool learnOn = param(QStringLiteral("learnMode")) >= 0.5;

        const float *rootCv = m_inputs[QStringLiteral("root")].data();
        const float *pitchCv = m_inputs[QStringLiteral("pitch")].data();
        const float *scaleCv = m_inputs[QStringLiteral("scaleCv")].data();
        const float *spreadCv = m_inputs[QStringLiteral("spreadCv")].data();
        const float *balCv = m_inputs[QStringLiteral("balanceCv")].data();
        const float *fmCv = m_inputs[QStringLiteral("crossFmCv")].data();
        const float *twistCv = m_inputs[QStringLiteral("twistCv")].data();
        const float *warpCv = m_inputs[QStringLiteral("warpCv")].data();
        const float *freezeTrig = m_inputs[QStringLiteral("freeze")].data();

        float *outMono = m_outputs[QStringLiteral("mono")].data();
        float *outA = m_outputs[QStringLiteral("outA")].data();
        float *outB = m_outputs[QStringLiteral("outB")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double baseRootHz = expMap(rootKnob, 32.7, 523.25);

        // Compute per-block target oscillator ratios (frozen if freeze active)
        const int sIdx = static_cast<int>(clampVal(std::round(scaleKnob + finiteOr(scaleCv[0]) * 1.5), 0.0, 9.0));
        const double spread = clampVal(spreadKnob + finiteOr(spreadCv[0]) * 0.15, 0.0, 1.0);
        const double balance = clampVal(balanceKnob + finiteOr(balCv[0]) * 0.15, 0.0, 1.0);
        const double crossFm = clampVal(crossFmKnob + finiteOr(fmCv[0]) * 0.15, 0.0, 1.0);
        const double twist = clampVal(twistKnob + finiteOr(twistCv[0]) * 0.15, 0.0, 1.0);
        const double warp = clampVal(warpKnob + finiteOr(warpCv[0]) * 0.15, 0.0, 1.0);

        const bool frozen = frozenParam || (std::isfinite(freezeTrig[0]) && freezeTrig[0] >= 1.0f);
        double ratios[kMaxOsc];
        for (int o = 0; o < oscCount; ++o) {
            if (frozen) {
                ratios[o] = m_frozenRatios[static_cast<size_t>(o)];
                continue;
            }
            double semi = 0.0;
            if (scaleGroup == 0 && sIdx == 0) {
                // Pure harmonic / overtone spread
                const double harmonic = 1.0 + o * (0.25 + spread * 1.5);
                semi = 12.0 * std::log2(harmonic);
            } else {
                const int deg = o % 8;
                const int oct = o / 8;
                semi = kScaleIntervals[sIdx][deg] * (0.25 + spread * 1.1) + oct * 12.0 * (0.5 + spread);
                if (scaleGroup == 2)
                    semi += (o % 3) * 0.07; // microtonal shimmer
            }
            const double detuneSemi = ((o & 1) ? 1.0 : -1.0) * detune * 0.35 * (1.0 + (o % 4) * 0.25);
            const double driftLfo = std::sin(kTwoPi * m_driftPhase[static_cast<size_t>(o)]) * drift * 0.18;
            ratios[o] = std::pow(2.0, (semi + detuneSemi + driftLfo) / 12.0);
            m_frozenRatios[static_cast<size_t>(o)] = ratios[o];
        }

        for (int o = 0; o < oscCount; ++o) {
            m_driftPhase[static_cast<size_t>(o)] =
                wrapPhase(m_driftPhase[static_cast<size_t>(o)] + (0.08 + o * 0.017) * m_blockSize / sr);
        }

        const double normGain = 1.0 / std::sqrt(static_cast<double>(oscCount));
        for (int i = 0; i < m_blockSize; ++i) {
            const double rootPitch = clampVal(finiteOr(rootCv[i]) + pitchKnob + finiteOr(pitchCv[i]) + fineKnob / 12.0,
                                              -6.0, 6.0);
            const double f0 = baseRootHz * std::pow(2.0, rootPitch);

            double sumA = 0.0;
            double sumB = 0.0;
            double prevSample = 0.0;

            for (int o = 0; o < oscCount; ++o) {
                const double freq = clampVal(f0 * ratios[o], 10.0, sr * 0.45);
                double &ph = m_phases[static_cast<size_t>(o)];
                ph = wrapPhase(ph + freq / sr);

                const double modPh = wrapPhase(ph + prevSample * crossFm * 0.12);
                const double warped = std::pow(modPh, 1.0 + warp * 1.8);
                double s = brassWave
                               ? std::tanh(2.4 * std::sin(kTwoPi * warped) + 0.6 * std::sin(kTwoPi * 2.0 * warped))
                               : std::sin(kTwoPi * warped);
                if (twist > 0.001)
                    s = std::sin(s * (1.0 + twist * 2.6) * kPi * 0.5);

                // Spectral tilt across oscillators via balance
                const double pos = oscCount > 1 ? static_cast<double>(o) / (oscCount - 1) : 0.5;
                const double tilt = 1.0 - std::abs(pos - balance) * 0.7;
                s *= tilt;
                prevSample = s;

                double panA = 0.707;
                double panB = 0.707;
                if (stereoMode == 0) { // alternating odd/even
                    panA = (o % 2 == 0) ? 1.0 : 0.25;
                    panB = (o % 2 == 1) ? 1.0 : 0.25;
                } else if (stereoMode == 1) { // spectral L->R fan
                    panA = 1.0 - pos * 0.85;
                    panB = 0.15 + pos * 0.85;
                }
                sumA += s * panA;
                sumB += s * panB;
            }

            const double aV = softLimitVoltage(sumA * normGain * 4.5, 5.0);
            const double bV = softLimitVoltage(sumB * normGain * 4.5, 5.0);
            outA[i] = static_cast<float>(aV);
            outB[i] = static_cast<float>(bV);
            outMono[i] = static_cast<float>((aV + bV) * 0.5);
        }

        m_leds[QStringLiteral("learn")] = learnOn ? 1.0 : 0.0;
        m_leds[QStringLiteral("freeze")] = frozen ? 1.0 : 0.0;
        m_leds[QStringLiteral("scale")] = static_cast<double>(sIdx) / 9.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phases.fill(0.0);
        m_frozenRatios.fill(1.0);
    }

private:
    Pcg32 m_rng;
    std::array<double, kMaxOsc> m_phases{};
    std::array<double, kMaxOsc> m_frozenRatios{};
    std::array<double, kMaxOsc> m_driftPhase{};
};

// ---------------------------------------------------------------------------
// PLUCK - Karplus-Strong Plucked & Bowed String Physical Model
// ---------------------------------------------------------------------------
class PluckModule : public CoreModuleBase {
public:
    static constexpr int kVoiceCount = 4;
    static constexpr double kPitchMinHz = 55.0;
    static constexpr double kPitchOctaves = 5.0;
    static constexpr double kMinFreqHz = 20.0;
    static constexpr double kQuietThreshold = 1e-5;
    static constexpr double kRefSampleRate = 44100.0;

    struct Voice {
        std::vector<float> buffer;
        std::vector<float> bridge;
        bool active = false;
        bool bowed = false;
        int writeIndex = 0;
        int bowWrite = 0;
        double delaySamples = 0.0;
        double frequency = 0.0;
        double decay = 0.0;
        double decaySeconds = 0.0;
        double damp = 0.0;
        double position = 0.5;
        double loopGain = 0.0;
        double dampingCoeff = 0.0;
        double dampingState = 0.0;
        double bridgeLoss = 0.0;
        double bowSpeed = 0.0;
        double energy = 0.0;
        int quietSamples = 0;
        int ageSamples = 0;
    };

    PluckModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("pluck"), ui, false, sr, bs),
          m_delayBufferSize(nextPow2(static_cast<int>(std::ceil(2.0 * sr / kMinFreqHz)) + 8)),
          m_delayMask(m_delayBufferSize - 1),
          m_pressureSlew(sr, 8.0),
          m_bowAttack(1.0 - std::exp(-1.0 / (2.0 * sr * 0.012))),
          m_bowDcStep(1.0 - std::exp(-kTwoPi * 7.0 / sr)),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.18))),
          m_dcBlockPole(std::pow(0.995, kRefSampleRate / sr)),
          m_energyRelease(std::pow(0.9995, kRefSampleRate / sr)),
          m_quietSamplesReq(static_cast<int>(std::lround(sr * (4096.0 / 44100.0)))) {
        for (Voice &v : m_voices) {
            v.buffer.assign(static_cast<size_t>(m_delayBufferSize), 0.0f);
            v.bridge.assign(static_cast<size_t>(m_delayBufferSize), 0.0f);
        }
    }

    void process() override {
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double posKnob = clampVal(param(QStringLiteral("position")), 0.0, 1.0);
        const double pressKnob = clampVal(param(QStringLiteral("pressure")), 0.0, 1.0);
        const bool bowMode = param(QStringLiteral("mode")) >= 0.5;

        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *dmpCv = m_inputs[QStringLiteral("dampCV")].data();
        const float *posCv = m_inputs[QStringLiteral("positionCV")].data();
        const float *prsCv = m_inputs[QStringLiteral("pressureCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        double peak = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double tVal = finiteOr(trig[i]);
            if (tVal >= 1.0 && m_lastTrig < 1.0) {
                triggerVoice(pitchKnob, decayKnob, dampKnob, posKnob,
                             finiteOr(vOct[i]), finiteOr(dcyCv[i]), finiteOr(dmpCv[i]),
                             finiteOr(posCv[i]), bowMode);
            }
            m_lastTrig = tVal;

            const double pressure = m_pressureSlew.process(clampVal(pressKnob + finiteOr(prsCv[i]) / 5.0, 0.0, 1.0));
            double even = 0.0;
            double odd = 0.0;
            double mix = 0.0;

            for (int vi = 0; vi < kVoiceCount; ++vi) {
                Voice &v = m_voices[static_cast<size_t>(vi)];
                if (!v.active)
                    continue;
                if (!v.bowed) {
                    mix += processPluckVoice(v, vi, pitchKnob, finiteOr(vOct[i]));
                    continue;
                }
                const bool newest = (vi == m_latestVoiceIndex);
                const bool touching = newest && bowMode && tVal >= 1.0 && pressure > 1e-5;
                if (newest)
                    setVoicePitch(v, pitchToFreq(pitchKnob, finiteOr(vOct[i])));
                even += bowSample(v, pressure, touching);
                const double s = bowSample(v, pressure, touching);
                odd += s;
                v.energy = std::max(std::abs(s), v.energy * m_energyRelease);
                v.quietSamples = (!touching && v.energy < kQuietThreshold) ? (v.quietSamples + 1) : 0;
                if (v.quietSamples > m_quietSamplesReq)
                    deactivateVoice(v);
            }

            double bow = 0.0;
            if (even != 0.0 || odd != 0.0)
                m_bowFilterSamples = 32;
            if (m_bowFilterSamples > 0) {
                bow = m_bowOutput.down(4.75 * std::tanh(0.72 * even), 4.75 * std::tanh(0.72 * odd));
                --m_bowFilterSamples;
            }
            m_bowDc += m_bowDcStep * (bow - m_bowDc);

            const double dcBlocked = mix - m_dcX1 + m_dcBlockPole * m_dcY1;
            m_dcX1 = mix;
            m_dcY1 = quietVal(dcBlocked);

            const double sample = clampVal(5.0 * std::tanh(dcBlocked * 0.72) + bow - m_bowDc, -5.0, 5.0);
            out[i] = static_cast<float>(std::isfinite(sample) ? sample : 0.0);
            peak = std::max(peak, static_cast<double>(std::abs(out[i])));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (Voice &v : m_voices)
            deactivateVoice(v);
        m_bowOutput.reset();
        m_pressureSlew.reset();
        m_lastTrig = 0.0;
        m_nextVoiceIndex = 0;
        m_latestVoiceIndex = -1;
        m_noiseSeed = 0x1234abcdu;
        m_bowDc = 0.0;
        m_bowFilterSamples = 0;
        m_dcX1 = 0.0;
        m_dcY1 = 0.0;
    }

private:
    static int nextPow2(int v) {
        int s = 1;
        while (s < v)
            s <<= 1;
        return s;
    }

    double randomBipolar() {
        m_noiseSeed = m_noiseSeed * 1664525u + 1013904223u;
        return static_cast<double>(m_noiseSeed) / 2147483648.0 - 1.0;
    }

    double pitchToFreq(double pitch, double vOct) const {
        const double base = kPitchMinHz * std::pow(2.0, clampVal(pitch, 0.0, 1.0) * kPitchOctaves);
        const double octaveOffset = clampVal(vOct, -8.0, 8.0);
        return clampVal(base * std::pow(2.0, octaveOffset), kMinFreqHz, m_sampleRate * 0.25);
    }

    double coeffAtSr(double refCoeff) const {
        return 1.0 - std::pow(1.0 - refCoeff, kRefSampleRate / static_cast<double>(m_sampleRate));
    }

    double readCircular(const std::vector<float> &buf, double pos) const {
        const double wrapped = std::fmod(pos, static_cast<double>(m_delayBufferSize));
        const double p = wrapped < 0.0 ? wrapped + m_delayBufferSize : wrapped;
        const int i0 = static_cast<int>(p) & m_delayMask;
        const int i1 = (i0 + 1) & m_delayMask;
        const double frac = p - std::floor(p);
        return static_cast<double>(buf[static_cast<size_t>(i0)]) * (1.0 - frac)
               + static_cast<double>(buf[static_cast<size_t>(i1)]) * frac;
    }

    void setVoicePitch(Voice &v, double freq) const {
        v.frequency = clampVal(freq, kMinFreqHz, m_sampleRate * 0.25);
        v.delaySamples = clampVal(static_cast<double>(m_sampleRate) / v.frequency, 2.5,
                                  static_cast<double>(m_delayBufferSize - 4));
        v.loopGain = clampVal(std::exp(-v.delaySamples / (v.decaySeconds * static_cast<double>(m_sampleRate))),
                              0.0, 0.99995);
    }

    void deactivateVoice(Voice &v) {
        v.active = false;
        v.bowed = false;
        std::fill(v.buffer.begin(), v.buffer.end(), 0.0f);
        std::fill(v.bridge.begin(), v.bridge.end(), 0.0f);
        v.writeIndex = 0;
        v.bowWrite = 0;
        v.delaySamples = 0.0;
        v.frequency = 0.0;
        v.energy = 0.0;
        v.quietSamples = 0;
        v.ageSamples = 0;
        v.dampingState = 0.0;
        v.bridgeLoss = 0.0;
        v.bowSpeed = 0.0;
    }

    void triggerVoice(double pitchKnob, double decayKnob, double dampKnob, double posKnob,
                      double vOct, double decayCv, double dampCv, double posCv, bool bowed) {
        Voice &v = m_voices[static_cast<size_t>(m_nextVoiceIndex)];
        std::fill(v.buffer.begin(), v.buffer.end(), 0.0f);
        v.bowed = bowed;
        if (bowed) {
            std::fill(v.bridge.begin(), v.bridge.end(), 0.0f);
            v.bridgeLoss = 0.0;
            v.bowWrite = 0;
            v.bowSpeed = 0.0;
        }
        v.active = true;
        v.decay = clampVal(decayKnob + decayCv / 5.0, 0.0, 1.0);
        v.decaySeconds = 0.04 * std::pow(300.0, v.decay);
        v.damp = clampVal(dampKnob + dampCv / 5.0, 0.0, 1.0);
        v.position = clampVal(posKnob + posCv / 5.0, 0.02, 0.98);
        const double refDamp = 0.035 + std::pow(v.damp, 1.45) * 0.89;
        v.dampingCoeff = coeffAtSr(refDamp);
        v.dampingState = 0.0;
        v.energy = 1.0;
        v.quietSamples = 0;
        v.ageSamples = 0;

        setVoicePitch(v, pitchToFreq(pitchKnob, vOct));

        const int excitationLen = std::min(m_delayBufferSize - 4, static_cast<int>(std::ceil(v.delaySamples)) + 2);
        const int pickOffset = std::max(1, static_cast<int>(std::floor(excitationLen * v.position)));
        const double refExc = 0.045 + std::pow(v.damp, 1.35) * 0.82;
        const double excCoeff = coeffAtSr(refExc);
        const double amplitude = 0.42 + v.damp * 0.16;
        double excState = 0.0;

        for (int i = 0; !bowed && i < excitationLen; ++i) {
            excState += excCoeff * (randomBipolar() - excState);
            const double pickTap = (i >= pickOffset) ? static_cast<double>(v.buffer[static_cast<size_t>(i - pickOffset)]) : 0.0;
            const double env = std::sin(kPi * (i + 0.5) / static_cast<double>(excitationLen));
            v.buffer[static_cast<size_t>(i)] = static_cast<float>((excState - pickTap * 0.55) * env * amplitude);
        }

        v.writeIndex = excitationLen & m_delayMask;
        m_latestVoiceIndex = m_nextVoiceIndex;
        m_nextVoiceIndex = (m_nextVoiceIndex + 1) % kVoiceCount;
    }

    double bowSample(Voice &v, double pressure, bool touching) const {
        const double bridgeLength = v.delaySamples * v.position;
        const double loss = 0.33 + v.damp * 0.55;
        const double filterDelay = (1.0 - loss) / loss;
        const double bridgeWave = readCircular(v.bridge, v.bowWrite - std::max(1.0, bridgeLength * 2.0 - filterDelay));
        v.bridgeLoss += loss * (bridgeWave - v.bridgeLoss);
        const double fromBridge = -v.bridgeLoss;
        const double fromNut = -readCircular(v.buffer, v.bowWrite - std::max(1.0, (v.delaySamples - bridgeLength) * 2.0));
        v.bowSpeed += m_bowAttack * ((touching ? (0.05 + pressure * 0.28) : 0.0) - v.bowSpeed);
        const double relative = v.bowSpeed - (fromNut + fromBridge);
        const double slope = 14.0 - 10.0 * pressure;
        const double scaled = 0.75 + std::abs(relative) * slope;
        const double s2 = scaled * scaled;
        const double friction = (touching && pressure > 0.0) ? std::min(1.0, 1.0 / (s2 * s2)) : 0.0;
        const double force = relative * friction;
        const double lossPerLeg = touching ? 0.996 : std::sqrt(v.loopGain);
        v.buffer[static_cast<size_t>(v.bowWrite)] = static_cast<float>((fromBridge + force) * lossPerLeg);
        v.bridge[static_cast<size_t>(v.bowWrite)] = static_cast<float>((fromNut + force) * lossPerLeg);
        v.bowWrite = (v.bowWrite + 1) & m_delayMask;
        return v.bridgeLoss * 1.6;
    }

    double processPluckVoice(Voice &v, int voiceIdx, double pitchKnob, double vOct) {
        if (!v.active)
            return 0.0;
        if (voiceIdx == m_latestVoiceIndex)
            setVoicePitch(v, pitchToFreq(pitchKnob, vOct));

        const double main = readCircular(v.buffer, static_cast<double>(v.writeIndex) - v.delaySamples);
        const double tapDelay = clampVal(v.delaySamples * v.position, 1.5, v.delaySamples - 1.0);
        const double positionTap = readCircular(v.buffer, static_cast<double>(v.writeIndex) - tapDelay);
        const double bridgeTap = readCircular(v.buffer, static_cast<double>(v.writeIndex)
                                                            - clampVal(v.delaySamples * 0.5, 1.5, v.delaySamples - 1.0));

        v.dampingState += v.dampingCoeff * (main - v.dampingState);
        const double feedback = quietVal(v.dampingState * v.loopGain);
        v.buffer[static_cast<size_t>(v.writeIndex)] = static_cast<float>(std::isfinite(feedback) ? feedback : 0.0);
        v.writeIndex = (v.writeIndex + 1) & m_delayMask;

        const double positionColor = main - positionTap * 0.42;
        const double sample = finiteOr(positionColor * 0.82 + bridgeTap * 0.18);

        v.energy = std::max(std::abs(sample), v.energy * m_energyRelease);
        v.quietSamples = (v.energy < kQuietThreshold) ? (v.quietSamples + 1) : 0;
        ++v.ageSamples;

        if (v.quietSamples > m_quietSamplesReq || v.ageSamples > m_sampleRate * 30)
            deactivateVoice(v);
        return sample;
    }

    int m_delayBufferSize;
    int m_delayMask;
    std::array<Voice, kVoiceCount> m_voices;
    Oversampler2x m_bowOutput;
    SlewFilter m_pressureSlew;
    double m_bowAttack;
    double m_bowDcStep;
    double m_ledDecay;
    double m_dcBlockPole;
    double m_energyRelease;
    int m_quietSamplesReq;
    double m_lastTrig = 0.0;
    int m_nextVoiceIndex = 0;
    int m_latestVoiceIndex = -1;
    uint32_t m_noiseSeed = 0x1234abcdu;
    double m_bowDc = 0.0;
    int m_bowFilterSamples = 0;
    double m_dcX1 = 0.0;
    double m_dcY1 = 0.0;
};

// ---------------------------------------------------------------------------
// DRONE VOICE - Stereo Dual-Engine Swarm/Metal Resonator Drone Synth
// ---------------------------------------------------------------------------
class DroneVoiceModule : public CoreModuleBase {
public:
    static constexpr int kVoices = 6;

    DroneVoiceModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("drone-voice"), ui, false, sr, bs),
          m_combL(static_cast<size_t>(std::max(2048, sr / 4)), 0.0f),
          m_combR(static_cast<size_t>(std::max(2048, sr / 4)), 0.0f),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {
        reseedVoices(7);
    }

    void process() override {
        const double rootKnob = clampVal(param(QStringLiteral("root")), 0.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double morphKnob = clampVal(param(QStringLiteral("morph")), 0.0, 1.0);
        const double scanKnob = clampVal(param(QStringLiteral("scan")), 0.0, 1.0);
        const int seed = static_cast<int>(clampVal(std::round(param(QStringLiteral("seed"))), 0.0, 31.0));
        const double tone = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double time = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double formKnob = clampVal(param(QStringLiteral("form")), 0.0, 1.0);
        const double feedback = clampVal(param(QStringLiteral("feedback")), -1.0, 1.0);
        const double sourceLvl = clampVal(param(QStringLiteral("source")), 0.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double level = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const bool metalEngine = param(QStringLiteral("engine")) >= 0.5;

        if (seed != m_lastSeed)
            reseedVoices(seed);

        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *spreadCv = m_inputs[QStringLiteral("spreadCv")].data();
        const float *morphCv = m_inputs[QStringLiteral("morphCv")].data();
        const float *scanCv = m_inputs[QStringLiteral("scanCv")].data();
        const float *formCv = m_inputs[QStringLiteral("formCv")].data();
        const float *levelCv = m_inputs[QStringLiteral("levelCv")].data();
        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inputs[QStringLiteral("inR")].data();

        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double baseHz = expMap(rootKnob, 27.5, 440.0);
        const double lpAlpha = 0.03 + tone * 0.85;
        const int combSize = static_cast<int>(m_combL.size());
        const double combDelayL = clampVal(expMap(time, 0.004, 0.18) * sr, 8.0, combSize - 4.0);
        const double combDelayR = clampVal(combDelayL * 1.13, 8.0, combSize - 4.0);

        double pkL = 0.0;
        double pkR = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double f0 = baseHz * std::pow(2.0, clampVal(finiteOr(vOct[i]), -6.0, 6.0));
            const double spread = clampVal(spreadKnob + finiteOr(spreadCv[i]) * 0.1, 0.0, 1.0);
            const double morph = clampVal(morphKnob + finiteOr(morphCv[i]) * 0.1, 0.0, 1.0);
            const double scan = clampVal(scanKnob + finiteOr(scanCv[i]) * 0.1, 0.0, 1.0);
            const double form = clampVal(formKnob + finiteOr(formCv[i]) * 0.1, 0.0, 1.0);
            const double vcaGain = clampVal(finiteOr(levelCv[i], 5.0), 0.0, 5.0) / 5.0;

            double voiceL = 0.0;
            double voiceR = 0.0;
            for (int v = 0; v < kVoices; ++v) {
                const double ratio = metalEngine
                                         ? (1.0 + m_metalRatios[static_cast<size_t>(v)] * (0.5 + spread * 1.5))
                                         : std::pow(2.0, m_detuneOffsets[static_cast<size_t>(v)] * spread * 1.5);
                const double freq = clampVal(f0 * ratio, 12.0, sr * 0.45);
                double &ph = m_phases[static_cast<size_t>(v)];
                ph = wrapPhase(ph + freq / sr);

                double s = 0.0;
                if (metalEngine) {
                    s = std::sin(kTwoPi * ph + morph * 2.5 * std::sin(kTwoPi * ph * (1.5 + scan)));
                } else {
                    const double tri = 4.0 * std::abs(ph - 0.5) - 1.0;
                    const double saw = 2.0 * ph - 1.0;
                    const double sqr = ph < (0.2 + 0.6 * scan) ? 1.0 : -1.0;
                    s = morph < 0.5
                            ? linearInterpolate(tri, saw, morph * 2.0)
                            : linearInterpolate(saw, sqr, (morph - 0.5) * 2.0);
                }

                const double pan = static_cast<double>(v) / (kVoices - 1);
                voiceL += s * (1.0 - pan * 0.75);
                voiceR += s * (0.25 + pan * 0.75);
            }

            const double dryL = (voiceL / 3.0) * sourceLvl * 4.0 + finiteOr(inL[i]);
            const double dryR = (voiceR / 3.0) * sourceLvl * 4.0 + finiteOr(inR[i]);

            // Resonant stereo comb/resonator body
            const double tapL = linearCircularRead(m_combL.data(), combSize, m_combIdx - combDelayL * (0.5 + form));
            const double tapR = linearCircularRead(m_combR.data(), combSize, m_combIdx - combDelayR * (0.5 + form));
            m_dampL += lpAlpha * (tapL - m_dampL);
            m_dampR += lpAlpha * (tapR - m_dampR);

            const double fb = clampVal(feedback * 0.88, -0.88, 0.88);
            m_combL[static_cast<size_t>(m_combIdx)] = static_cast<float>(softLimitVoltage(dryL + m_dampL * fb, 8.0));
            m_combR[static_cast<size_t>(m_combIdx)] = static_cast<float>(softLimitVoltage(dryR + m_dampR * fb, 8.0));
            m_combIdx = (m_combIdx + 1) % combSize;

            const double yL = softLimitVoltage(linearInterpolate(dryL, m_dampL, mix) * level * vcaGain, 5.0);
            const double yR = softLimitVoltage(linearInterpolate(dryR, m_dampR, mix) * level * vcaGain, 5.0);
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            pkL = std::max(pkL, std::abs(yL));
            pkR = std::max(pkR, std::abs(yR));
        }

        m_leds[QStringLiteral("left")] =
            clampVal(std::max(pkL / 5.0, m_leds[QStringLiteral("left")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("right")] =
            clampVal(std::max(pkR / 5.0, m_leds[QStringLiteral("right")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_phases.fill(0.0);
        std::fill(m_combL.begin(), m_combL.end(), 0.0f);
        std::fill(m_combR.begin(), m_combR.end(), 0.0f);
        m_combIdx = 0;
        m_dampL = 0.0;
        m_dampR = 0.0;
    }

private:
    void reseedVoices(int seed) {
        m_lastSeed = seed;
        Pcg32 rng(seed + 11);
        for (int v = 0; v < kVoices; ++v) {
            m_detuneOffsets[static_cast<size_t>(v)] = (v - 2.5) * 0.14 + rng.nextBipolar() * 0.05;
            m_metalRatios[static_cast<size_t>(v)] = 0.35 + v * 0.67 + rng.nextUnit() * 0.45;
        }
    }

    std::vector<float> m_combL;
    std::vector<float> m_combR;
    double m_ledDecay;
    std::array<double, kVoices> m_phases{};
    std::array<double, kVoices> m_detuneOffsets{};
    std::array<double, kVoices> m_metalRatios{};
    int m_combIdx = 0;
    int m_lastSeed = -1;
    double m_dampL = 0.0;
    double m_dampR = 0.0;
};

} // namespace

void appendSourceModules(QList<ModuleDefinition> &out) {
    // VCO
    {
        UiContract ui;
        ui.knobs = {
            makeKnob(QStringLiteral("coarse"), QStringLiteral("Coarse"), 0.0, 1.0, 0.4),
            makeKnob(QStringLiteral("fine"), QStringLiteral("Fine"), -6.0, 6.0, 0.0),
            makeKnob(QStringLiteral("glide"), QStringLiteral("Glide"), 0.0, 100.0, 5.0),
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
        out.append(def);
    }

    // NSE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 1.0),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("vcaMode"), QStringLiteral("VCA"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Off"), QStringLiteral("On")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("noise"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("nse");
        def.name = QStringLiteral("NSE");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("source");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<NseModule>(ui, sr, bs); };
        out.append(def);
    }

    // WAVE (wavetable)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("level"), QStringLiteral("sync")};
        ui.knobs = {
            makeKnob(QStringLiteral("coarse"), QStringLiteral("Coarse"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("fine"), QStringLiteral("Fine"), -6.0, 6.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("bank"), QStringLiteral("Bank"), 0.0, 4.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("position"), QStringLiteral("Pos"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("scanAmt"), QStringLiteral("Scan"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("fmAmt"), QStringLiteral("FM"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("level"), QStringLiteral("Level"), 0.0, 1.0, 0.9, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("collection"), QStringLiteral("Set"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Factory"), QStringLiteral("Studio")}),
            makeSwitch(QStringLiteral("interp"), QStringLiteral("Morph"), 1.0, {0.0, 1.0},
                       {QStringLiteral("Step"), QStringLiteral("Smooth")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("fm"), QStringLiteral("FM"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("position"), QStringLiteral("Pos"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("bankCv"), QStringLiteral("Bank"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("sync"), QStringLiteral("Sync"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("wavetable");
        def.name = QStringLiteral("WAVE");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-seven");
        def.category = QStringLiteral("source");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<WavetableModule>(ui, sr, bs); };
        out.append(def);
    }

    // CPLX VCO (complex-vco)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("positive"), QStringLiteral("negative")};
        ui.knobs = {
            makeKnob(QStringLiteral("coarse"), QStringLiteral("Coarse"), 0.0, 1.0, 0.42),
            makeKnob(QStringLiteral("fine"), QStringLiteral("Fine"), -12.0, 12.0, 0.0),
            makeKnob(QStringLiteral("expFmAmt"), QStringLiteral("Exp FM"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("tzFmAmt"), QStringLiteral("TZ FM"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("phaseAmt"), QStringLiteral("Phase"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("fundLevel"), QStringLiteral("Fund"), -1.0, 1.0, 0.8, 0.0, true),
            makeKnob(QStringLiteral("evenLevel"), QStringLiteral("Even"), -1.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("oddLevel"), QStringLiteral("Odd"), -1.0, 1.0, 0.5, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("range"), QStringLiteral("LF"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("tzFmAc"), QStringLiteral("AC"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("tzFmBias"), QStringLiteral("Bias"), 0.0, {0.0, 1.0}),
        };
        ui.inputs = {
            makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("expFm"), QStringLiteral("Exp"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("tzFm"), QStringLiteral("TZ FM"), SignalType::Cv, true, -5.0, 5.0, 5.0),
            makePort(QStringLiteral("phase"), QStringLiteral("Phase"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Reset"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("flip"), QStringLiteral("Flip"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("fundAm"), QStringLiteral("F AM"), SignalType::Cv, true, -5.0, 5.0, 5.0),
            makePort(QStringLiteral("evenAm"), QStringLiteral("E AM"), SignalType::Cv, true, -5.0, 5.0, 5.0),
            makePort(QStringLiteral("oddAm"), QStringLiteral("O AM"), SignalType::Cv, true, -5.0, 5.0, 5.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("core"), QStringLiteral("Core"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("fund"), QStringLiteral("Fund"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("even"), QStringLiteral("Even"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("odd"), QStringLiteral("Odd"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("full"), QStringLiteral("Full"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("complex-vco");
        def.name = QStringLiteral("CPLX VCO");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("source");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ComplexVcoModule>(ui, sr, bs); };
        out.append(def);
    }

    // ENSEMBLE (ensemble-vco)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("learn"), QStringLiteral("freeze"), QStringLiteral("scale")};
        ui.knobs = {
            makeKnob(QStringLiteral("root"), QStringLiteral("Root"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), -2.0, 2.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("fine"), QStringLiteral("Fine"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("spread"), QStringLiteral("Spread"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("scale"), QStringLiteral("Scale"), 0.0, 9.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("detune"), QStringLiteral("Detune"), 0.0, 1.0, 0.08, 0.0, true),
            makeKnob(QStringLiteral("oscillatorCount"), QStringLiteral("Voices"), 1.0, 16.0, 8.0, 1.0, true),
            makeKnob(QStringLiteral("balance"), QStringLiteral("Bal"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("crossfade"), QStringLiteral("XFade"), 0.0, 1.0, 0.75, 0.0, true),
            makeKnob(QStringLiteral("crossFm"), QStringLiteral("X-FM"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("twist"), QStringLiteral("Twist"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("warp"), QStringLiteral("Warp"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("drift"), QStringLiteral("Drift"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("learnNote"), QStringLiteral("Note"), -24.0, 48.0, 7.0, 1.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("wave"), QStringLiteral("Wave"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Sine"), QStringLiteral("Brass")}),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("scaleGroup"), QStringLiteral("Grp"), 0.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("Harm"), QStringLiteral("Tone"), QStringLiteral("Micr")}),
            makeModeButton(QStringLiteral("crossFmMode"), QStringLiteral("FM"), 0.0, {0.0, 1.0, 2.0}),
            makeModeButton(QStringLiteral("twistMode"), QStringLiteral("Twst"), 0.0, {0.0, 1.0, 2.0}),
            makeModeButton(QStringLiteral("warpMode"), QStringLiteral("Warp"), 0.0, {0.0, 1.0, 2.0}),
            makeModeButton(QStringLiteral("stereoMode"), QStringLiteral("St"), 0.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("Alt"), QStringLiteral("Fan"), QStringLiteral("Mono")}),
            makeModeButton(QStringLiteral("freezeMode"), QStringLiteral("FrzM"), 0.0, {0.0, 1.0, 2.0}),
            makeButton(QStringLiteral("freeze"), QStringLiteral("Frz"), 0.0, true, false),
            makeButton(QStringLiteral("learnMode"), QStringLiteral("Lrn"), 0.0, true, false),
            makeButton(QStringLiteral("addNote"), QStringLiteral("Add"), 0.0, true, true),
            makeButton(QStringLiteral("deleteNote"), QStringLiteral("Del"), 0.0, true, true),
            makeButton(QStringLiteral("resetScale"), QStringLiteral("Fact"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("root"), QStringLiteral("Root"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("pitch"), QStringLiteral("Pitch"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("scaleCv"), QStringLiteral("Scale"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("spreadCv"), QStringLiteral("Sprd"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("balanceCv"), QStringLiteral("Bal"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("crossFmCv"), QStringLiteral("X-FM"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("twistCv"), QStringLiteral("Twst"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("warpCv"), QStringLiteral("Warp"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("learn"), QStringLiteral("Lrn"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("freeze"), QStringLiteral("Frz"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("mono"), QStringLiteral("Mono"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outA"), QStringLiteral("A"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outB"), QStringLiteral("B"), SignalType::Audio, false, -5.0, 5.0),
        };
        ui.state = {
            StateDef{QStringLiteral("scaleMemory"), QJsonObject{}, {}},
        };

        ModuleDefinition def;
        def.id = QStringLiteral("ensemble-vco");
        def.name = QStringLiteral("ENSEMBLE");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-seven");
        def.category = QStringLiteral("source");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<EnsembleVcoModule>(ui, sr, bs); };
        out.append(def);
    }

    // PLUCK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Pitch"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.65, 0.0, true),
            makeKnob(QStringLiteral("damp"), QStringLiteral("Damp"), 0.0, 1.0, 0.65, 0.0, true),
            makeKnob(QStringLiteral("position"), QStringLiteral("Pos"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("pressure"), QStringLiteral("Press"), 0.0, 1.0, 0.55, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Excite"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Pluck"), QStringLiteral("Bow")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("vOct"), QStringLiteral("V/O"), SignalType::Cv, true, -8.0, 8.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("dampCV"), QStringLiteral("Dmp"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("positionCV"), QStringLiteral("Pos"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("pressureCV"), QStringLiteral("Prs"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("pluck");
        def.name = QStringLiteral("PLUCK");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<PluckModule>(ui, sr, bs); };
        out.append(def);
    }

    // DRONE VOICE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("left"), QStringLiteral("right")};
        ui.knobs = {
            makeKnob(QStringLiteral("root"), QStringLiteral("Root"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("spread"), QStringLiteral("Sprd"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("morph"), QStringLiteral("Mrph"), 0.0, 1.0, 0.3, 0.0, true),
            makeKnob(QStringLiteral("scan"), QStringLiteral("Scan"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("seed"), QStringLiteral("Seed"), 0.0, 31.0, 7.0, 1.0, true),
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), 0.0, 1.0, 0.65, 0.0, true),
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("form"), QStringLiteral("Form"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("feedback"), QStringLiteral("Feed"), -1.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("source"), QStringLiteral("Src"), 0.0, 1.0, 0.7, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("level"), QStringLiteral("Lvl"), 0.0, 1.0, 0.8, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("engine"), QStringLiteral("Eng"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Swarm"), QStringLiteral("Metal")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -8.0, 8.0, 0.0),
            makePort(QStringLiteral("spreadCv"), QStringLiteral("Sprd"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("morphCv"), QStringLiteral("Mrph"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("scanCv"), QStringLiteral("Scan"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("formCv"), QStringLiteral("Form"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("levelCv"), QStringLiteral("VCA"), SignalType::Cv, true, 0.0, 5.0, 5.0),
            makePort(QStringLiteral("inL"), QStringLiteral("In L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("Out L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("drone-voice");
        def.name = QStringLiteral("DRONE VOICE");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("voice");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<DroneVoiceModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
