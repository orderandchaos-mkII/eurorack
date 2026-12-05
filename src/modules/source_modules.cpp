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
          m_pwmSlew(sr, 2.0),
          m_pCoarse(bindParam(QStringLiteral("coarse"))),
          m_pFine(bindParam(QStringLiteral("fine"))),
          m_pGlide(bindParam(QStringLiteral("glide"))),
          m_inVOct(bindInput(QStringLiteral("vOct"))),
          m_inFm(bindInput(QStringLiteral("fm"))),
          m_inPwm(bindInput(QStringLiteral("pwm"))),
          m_inSync(bindInput(QStringLiteral("sync"))),
          m_outTri(bindOutput(QStringLiteral("triangle"))),
          m_outSaw(bindOutput(QStringLiteral("ramp"))),
          m_outSqr(bindOutput(QStringLiteral("pulse"))) {
        m_pwmSlew.reset(0.5);
    }

    void process() override {
        const double base = expMap(*m_pCoarse, 4.3, 22000.0);
        const double fineMul = fastExp2(*m_pFine * (1.0 / 12.0));
        const double baseFine = base * fineMul;
        m_pitchSlew.setTimeMs(std::max(0.1, *m_pGlide));

        const float *vOctIn = m_inVOct;
        const float *fmIn = m_inFm;
        const float *pwmIn = m_inPwm;
        const float *syncIn = m_inSync;
        float *tri = m_outTri;
        float *saw = m_outSaw;
        float *sqr = m_outSqr;
        const double invSr = 1.0 / static_cast<double>(m_sampleRate);
        const double maxFreq = m_sampleRate * 0.45;

        for (int i = 0; i < m_blockSize; ++i) {
            const double vOctVal = clampVal(finiteOr(vOctIn[i]), -8.0, 8.0);
            const double fmVal = finiteOr(fmIn[i]);
            const double pwmVal = finiteOr(pwmIn[i], 2.5);
            const double syncVal = finiteOr(syncIn[i]);

            const double targetDuty = 0.05 + clampVal(pwmVal, 0.0, 5.0) * 0.18;
            const double smoothedVOct = m_pitchSlew.process(vOctVal);
            const double smoothedDuty = m_pwmSlew.process(targetDuty);

            const double requestedFreq =
                baseFine * fastExp2(smoothedVOct) + fmVal * 200.0;
            const double freq = clampVal(requestedFreq, 0.0, maxFreq);
            const double inc = freq * invSr;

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
    const double *m_pCoarse = nullptr;
    const double *m_pFine = nullptr;
    const double *m_pGlide = nullptr;
    const float *m_inVOct = nullptr;
    const float *m_inFm = nullptr;
    const float *m_inPwm = nullptr;
    const float *m_inSync = nullptr;
    float *m_outTri = nullptr;
    float *m_outSaw = nullptr;
    float *m_outSqr = nullptr;
};

// ---------------------------------------------------------------------------
// NSE - Digital White / Sample-Rate-Reduced Noise + Triggered VCA Mode
// ---------------------------------------------------------------------------
class NseModule : public CoreModuleBase {
public:
    NseModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("nse"), ui, false, sr, bs),
          m_rng(1337),
          m_maxHoldSamples(static_cast<double>(sr) * (501.0 / 44100.0)),
          m_attackSamples(std::max(1, static_cast<int>(std::lround(0.001 * sr)))) {}

    void process() override {
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const bool vcaMode = param(QStringLiteral("vcaMode")) >= 0.5;
        const float *trig = m_inputs[QStringLiteral("trigger")].data();
        float *out = m_outputs[QStringLiteral("noise")].data();

        const double sr = static_cast<double>(m_sampleRate);
        if (!vcaMode && m_lastVcaMode) {
            m_envPhase = 0;
            m_vcaLevel = 0.0;
        }
        m_lastVcaMode = vcaMode;

        const int downsampleFactor = vcaMode
                                         ? 1
                                         : std::max(1, static_cast<int>(std::lround(
                                                           1.0 + (1.0 - rate) * (1.0 - rate) * (m_maxHoldSamples - 1.0))));
        const int decaySamples = std::max(1, static_cast<int>(std::lround(0.01 * sr + rate * (0.5 * sr - 0.01 * sr))));

        for (int i = 0; i < m_blockSize; ++i) {
            const bool tHigh = std::isfinite(trig[i]) && trig[i] >= 1.0f;
            if (vcaMode && tHigh && !m_lastTrig) {
                m_envPhase = 1;
                m_envStart = m_vcaLevel;
                m_envSample = 0;
            }
            m_lastTrig = tHigh;

            if (m_sampleCounter >= downsampleFactor || downsampleFactor == 1) {
                m_sampleCounter = 0;
                m_held = m_rng.nextBipolar() * 5.0;
            }
            ++m_sampleCounter;

            double y = m_held;
            if (vcaMode) {
                if (m_envPhase == 1) {
                    ++m_envSample;
                    const double frac = std::min(1.0, static_cast<double>(m_envSample) / static_cast<double>(m_attackSamples));
                    m_vcaLevel = m_envStart + (1.0 - m_envStart) * frac;
                    if (m_envSample >= m_attackSamples) {
                        m_envPhase = 2;
                        m_envSample = 0;
                    }
                } else if (m_envPhase == 2) {
                    ++m_envSample;
                    m_vcaLevel = std::max(0.0, 1.0 - static_cast<double>(m_envSample) / static_cast<double>(decaySamples));
                    if (m_envSample >= decaySamples) {
                        m_envPhase = 0;
                        m_vcaLevel = 0.0;
                    }
                } else {
                    m_vcaLevel = 0.0;
                }
                y = m_held * m_vcaLevel;
            }
            out[i] = static_cast<float>(y);
        }

        m_leds[QStringLiteral("active")] = vcaMode ? clampVal(m_vcaLevel, 0.0, 1.0) : 1.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_rng.reseed(1337);
        m_sampleCounter = 0;
        m_held = 0.0;
        m_envPhase = 0;
        m_envSample = 0;
        m_envStart = 0.0;
        m_vcaLevel = 0.0;
        m_lastTrig = false;
        m_lastVcaMode = false;
    }

private:
    Pcg32 m_rng;
    double m_maxHoldSamples;
    int m_attackSamples;
    int m_sampleCounter = 0;
    double m_held = 0.0;
    int m_envPhase = 0;
    int m_envSample = 0;
    double m_envStart = 0.0;
    double m_vcaLevel = 0.0;
    bool m_lastTrig = false;
    bool m_lastVcaMode = false;
};

// ---------------------------------------------------------------------------
// WAVE - Dual-Collection 10-Bank 16-Frame Octave-Bandlimited Wavetable Oscillator
// ---------------------------------------------------------------------------
class WavetableModule : public CoreModuleBase {
public:
    static constexpr int kTableSize = 2048;
    static constexpr int kTableMask = kTableSize - 1;
    static constexpr int kFrames = 16;
    static constexpr int kBanksPerCol = 5;
    static constexpr int kTotalBanks = 10;
    static constexpr int kMipLevels = 9;
    static constexpr int kMaxHarmonics = 256;

    WavetableModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("wavetable"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))),
          m_syncLedDecay(std::exp(-static_cast<double>(bs) / (sr * 0.05))),
          m_pitchSlew(sr, 4.0),
          m_posSlew(sr, 2.0),
          m_lvlSlew(sr, 2.0),
          m_bankSmooth(1.0 - std::exp(-1.0 / (0.004 * sr))),
          m_studioSmooth(1.0 - std::exp(-1.0 / (0.008 * sr))),
          m_dcStep(1.0 - std::exp(-kTwoPi * 7.0 / sr)) {
        // Pre-warm shared octave-bandlimited wavetable banks on the non-RT GUI thread
        // so Block 0 on PipeWire's RT thread never trips RLIMIT_RTTIME (200 ms SIGKILL).
        (void)wavetables();
        m_bankWeights.fill(0.0);
        m_bankWeights[0] = 1.0;
    }

    void process() override {
        const auto &tables = wavetables();
        const double coarse = clampVal(param(QStringLiteral("coarse")), 0.0, 1.0);
        const double fine = clampVal(param(QStringLiteral("fine")), -6.0, 6.0);
        const double bankKnob = clampVal(param(QStringLiteral("bank")), 0.0, 4.0);
        const double posKnob = clampVal(param(QStringLiteral("position")), 0.0, 1.0);
        const double scanAmt = clampVal(param(QStringLiteral("scanAmt")), 0.0, 1.0);
        const double fmAmt = clampVal(param(QStringLiteral("fmAmt")), 0.0, 1.0);
        const double levelKnob = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const bool smooth = param(QStringLiteral("interp")) >= 0.5;
        const int col = param(QStringLiteral("collection")) >= 0.5 ? 1 : 0;

        if (m_first) {
            m_pitchSlew.reset(coarse);
            m_posSlew.reset(posKnob);
            m_lvlSlew.reset(levelKnob);
            const int b0 = col * kBanksPerCol + static_cast<int>(std::round(bankKnob));
            m_bankWeights.fill(0.0);
            m_bankWeights[static_cast<size_t>(std::clamp(b0, 0, kTotalBanks - 1))] = 1.0;
            m_studioMix = static_cast<double>(col);
            m_first = false;
        }

        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *fm = m_inputs[QStringLiteral("fm")].data();
        const float *posCv = m_inputs[QStringLiteral("position")].data();
        const float *bankCv = m_inputs[QStringLiteral("bankCv")].data();
        const float *sync = m_inputs[QStringLiteral("sync")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double maxHz = std::min(20000.0, sr * 0.45);
        double peak = 0.0;
        bool synced = false;

        for (int i = 0; i < m_blockSize; ++i) {
            const double sCoarse = m_pitchSlew.process(coarse);
            const double sPos = smooth ? m_posSlew.process(posKnob) : posKnob;
            const double sLvl = m_lvlSlew.process(levelKnob);
            m_studioMix += m_studioSmooth * (static_cast<double>(col) - m_studioMix);

            const double baseHz = expMap(sCoarse, 10.0, 10000.0);
            const double vOctVal = clampVal(finiteOr(vOct[i]), -10.0, 10.0);
            const double fmMod = clampVal(finiteOr(fm[i]), -10.0, 10.0) * fmAmt * 200.0;
            const double freq = clampVal(baseHz * std::pow(2.0, vOctVal + fine / 12.0) + fmMod, 0.1, maxHz);
            const double inc = freq / sr;

            const double syncV = finiteOr(sync[i]);
            const bool syncRising = (syncV > 2.5 && m_lastSyncV <= 2.5);
            double syncFrac = 0.0;
            if (syncRising) {
                const double denom = syncV - m_lastSyncV;
                syncFrac = (denom > 1e-9) ? clampVal((2.5 - m_lastSyncV) / denom, 0.0, 1.0) : 0.0;
                synced = true;
            }
            m_lastSyncV = syncV;

            const int targetBank = col * kBanksPerCol
                                   + static_cast<int>(std::round(clampVal(bankKnob + finiteOr(bankCv[i]), 0.0, 4.0)));
            for (int b = 0; b < kTotalBanks; ++b)
                m_bankWeights[static_cast<size_t>(b)] += m_bankSmooth * ((b == targetBank ? 1.0 : 0.0) - m_bankWeights[static_cast<size_t>(b)]);

            const double pNorm = clampVal(sPos + (finiteOr(posCv[i]) / 5.0) * scanAmt, 0.0, 1.0);
            const double framePos = pNorm * (kFrames - 1);
            const int f0 = std::min(kFrames - 1, static_cast<int>(std::floor(framePos)));
            const int f1 = std::min(kFrames - 1, f0 + 1);
            const double fFrac = smooth ? (framePos - f0) : 0.0;

            // Bandlimited mipmap selection + crossfade
            const double allowedHarm = std::max(1.0, (0.45 * sr) / std::max(1.0, freq));
            int mipHi = 0;
            static constexpr int kLimits[kMipLevels] = {256, 128, 64, 32, 16, 8, 4, 2, 1};
            while (mipHi < kMipLevels - 1 && kLimits[mipHi] > allowedHarm)
                ++mipHi;
            const int mipLo = std::max(0, mipHi - 1);
            double mipBlend = 0.0;
            if (mipHi != mipLo) {
                const double ratio = (static_cast<double>(kLimits[mipHi]) * 2.0) / allowedHarm;
                mipBlend = clampVal(std::log2(std::max(1e-6, ratio)), 0.0, 1.0);
            }

            if (syncRising) {
                // Fractional hard sync reset (smooth BLEP step transition in Studio mode)
                const double oldSample = sampleBanks(tables, m_phase, f0, f1, fFrac, mipLo, mipHi, mipBlend);
                m_phase = wrapPhase((1.0 - syncFrac) * inc);
                const double newSample = sampleBanks(tables, m_phase, f0, f1, fFrac, mipLo, mipHi, mipBlend);
                m_syncStepResidual = (oldSample - newSample) * m_studioMix;
            } else {
                m_phase = wrapPhase(m_phase + inc);
                m_syncStepResidual *= 0.25;
            }

            double sample = sampleBanks(tables, m_phase, f0, f1, fFrac, mipLo, mipHi, mipBlend);
            if (std::abs(m_syncStepResidual) > 1e-6)
                sample += m_syncStepResidual * 0.5;

            m_dcState += m_dcStep * (sample - m_dcState);
            const double studioSample = (sample - m_dcState) * 0.9;
            const double finalSample = linearInterpolate(sample, studioSample, m_studioMix);
            const double volts = clampVal(finalSample * sLvl * 5.0, -5.0, 5.0);

            out[i] = static_cast<float>(volts);
            peak = std::max(peak, std::abs(volts));
        }

        m_leds[QStringLiteral("level")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("level")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("sync")] = synced ? 1.0 : m_leds[QStringLiteral("sync")] * m_syncLedDecay;
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_lastSyncV = 0.0;
        m_syncStepResidual = 0.0;
        m_dcState = 0.0;
        m_first = true;
    }

private:
    static double catmullRom(const std::vector<float> &tbl, double phase) {
        const double pos = phase * kTableSize;
        const int i1 = static_cast<int>(pos) & kTableMask;
        const int i0 = (i1 - 1) & kTableMask;
        const int i2 = (i1 + 1) & kTableMask;
        const int i3 = (i1 + 2) & kTableMask;
        const double t = pos - std::floor(pos);
        const double y0 = tbl[static_cast<size_t>(i0)];
        const double y1 = tbl[static_cast<size_t>(i1)];
        const double y2 = tbl[static_cast<size_t>(i2)];
        const double y3 = tbl[static_cast<size_t>(i3)];
        const double a0 = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
        const double a1 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
        const double a2 = -0.5 * y0 + 0.5 * y2;
        return ((a0 * t + a1) * t + a2) * t + y1;
    }

    struct BankStorage {
        // [bank][frame][mip] -> vector<float>(kTableSize)
        std::vector<std::vector<std::vector<std::vector<float>>>> data;
    };

    double sampleBanks(const BankStorage &tables, double phase, int f0, int f1, double fFrac,
                       int mipLo, int mipHi, double mipBlend) const {
        double sum = 0.0;
        for (int b = 0; b < kTotalBanks; ++b) {
            const double w = m_bankWeights[static_cast<size_t>(b)];
            if (w < 1e-4)
                continue;
            const auto &bank = tables.data[static_cast<size_t>(b)];
            auto readFrame = [&](int f) {
                const double sLo = catmullRom(bank[static_cast<size_t>(f)][static_cast<size_t>(mipLo)], phase);
                if (mipLo == mipHi || mipBlend <= 1e-4)
                    return sLo;
                const double sHi = catmullRom(bank[static_cast<size_t>(f)][static_cast<size_t>(mipHi)], phase);
                return linearInterpolate(sLo, sHi, mipBlend);
            };
            const double s0 = readFrame(f0);
            const double val = (fFrac > 1e-4 && f1 != f0) ? linearInterpolate(s0, readFrame(f1), fFrac) : s0;
            sum += val * w;
        }
        return sum;
    }

    static double smoothstep(double edge0, double edge1, double x) {
        const double t = clampVal((x - edge0) / (edge1 - edge0), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    static double pseudoRandom(int seed) {
        uint32_t x = static_cast<uint32_t>(seed) * 747796405u + 2891336453u;
        x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
        x = (x >> 22u) ^ x;
        return static_cast<double>(x) / 4294967296.0;
    }

    static const BankStorage &wavetables() {
        static const BankStorage kStorage = []() {
            static constexpr int kLimits[kMipLevels] = {256, 128, 64, 32, 16, 8, 4, 2, 1};
            // Precompute exact 2048-point unit circle sin/cos tables (eliminates serial phasor dependency)
            std::array<double, kTableSize> sinLut{};
            std::array<double, kTableSize> cosLut{};
            for (int n = 0; n < kTableSize; ++n) {
                const double ang = kTwoPi * static_cast<double>(n) / static_cast<double>(kTableSize);
                sinLut[static_cast<size_t>(n)] = std::sin(ang);
                cosLut[static_cast<size_t>(n)] = std::cos(ang);
            }
            BankStorage st;
            st.data.resize(kTotalBanks);
            std::vector<double> sinC(kMaxHarmonics + 1), cosC(kMaxHarmonics + 1);
            std::vector<double> accum(kTableSize);

            for (int b = 0; b < kTotalBanks; ++b) {
                st.data[static_cast<size_t>(b)].resize(kFrames);
                for (int f = 0; f < kFrames; ++f) {
                    std::fill(sinC.begin(), sinC.end(), 0.0);
                    std::fill(cosC.begin(), cosC.end(), 0.0);
                    const double t = static_cast<double>(f) / static_cast<double>(kFrames - 1);

                    if (b == 0) { // Basic
                        auto anchor = [](int a, int h) -> double {
                            switch (a) {
                            case 0: return h == 1 ? 1.0 : 0.0;
                            case 1: return (h & 1) ? (((((h - 1) / 2) & 1) ? -1.0 : 1.0) * 1.25 / (h * h)) : 0.0;
                            case 2: return ((h & 1) ? 1.0 : -1.0) * 0.85 / h;
                            case 3: return (h & 1) ? (1.0 / h) : 0.0;
                            default: return 1.25 * std::sin(kPi * h * 0.28) / h;
                            }
                        };
                        const double pos = t * 4.0;
                        const int a0 = std::min(3, static_cast<int>(std::floor(pos)));
                        const double fr = pos - a0;
                        for (int h = 1; h <= kMaxHarmonics; ++h)
                            sinC[static_cast<size_t>(h)] = linearInterpolate(anchor(a0, h), anchor(a0 + 1, h), fr);
                    } else if (b == 1) { // Bright
                        const double slope = 2.35 - t * 1.65;
                        for (int h = 1; h <= kMaxHarmonics; ++h) {
                            const double ripple = 0.88 + 0.12 * std::sin(h * (0.35 + t * 1.8));
                            const double sign = ((h & 1) == 0 && t < 0.3) ? -1.0 : 1.0;
                            sinC[static_cast<size_t>(h)] = sign * ripple / std::pow(h, slope);
                        }
                    } else if (b == 2) { // Hollow
                        const double duty = 0.5 - t * 0.37;
                        const double evenMix = smoothstep(0.35, 1.0, t);
                        for (int h = 1; h <= kMaxHarmonics; ++h) {
                            double amp = std::abs(std::sin(kPi * h * duty)) / h;
                            if ((h & 1) == 0)
                                amp *= 0.12 + evenMix * 0.78;
                            const double ph = -kPi * h * duty;
                            sinC[static_cast<size_t>(h)] = amp * std::cos(ph);
                            cosC[static_cast<size_t>(h)] = amp * std::sin(ph);
                        }
                    } else if (b == 3) { // Formant
                        static constexpr double kV[5][3] = {
                            {2.0, 4.5, 9.0}, {2.8, 6.0, 13.5}, {4.2, 8.0, 18.0},
                            {5.8, 11.5, 24.0}, {8.5, 16.0, 32.0}
                        };
                        const double pos = t * 4.0;
                        const int v0 = std::min(3, static_cast<int>(std::floor(pos)));
                        const double vf = pos - v0;
                        double c[3];
                        for (int k = 0; k < 3; ++k)
                            c[k] = linearInterpolate(kV[v0][k], kV[v0 + 1][k], vf);
                        for (int h = 1; h <= kMaxHarmonics; ++h) {
                            double amp = 0.03 / std::pow(h, 1.15);
                            for (int k = 0; k < 3; ++k) {
                                const double w = 0.9 + c[k] * (0.15 + k * 0.03);
                                const double d = (h - c[k]) / w;
                                amp += (1.2 - k * 0.25) * std::exp(-d * d) / std::pow(h, 0.35);
                            }
                            sinC[static_cast<size_t>(h)] = amp;
                        }
                    } else if (b == 4) { // Digital
                        const double noisyMix = smoothstep(0.55, 1.0, t);
                        const int comb = 2 + static_cast<int>(std::floor(t * 7.0));
                        for (int h = 1; h <= kMaxHarmonics; ++h) {
                            const double fold = std::abs(std::sin(h * (0.72 + t * 5.7)));
                            const double cb = (h % comb == 0) ? 1.4 : 0.22;
                            const double r = pseudoRandom((f + 1) * 97 + h * 13);
                            const double ord = (0.35 + 0.45 * fold + 0.2 * cb) / std::pow(h, 0.82);
                            const double nsy = (0.18 + r * 0.82) / std::pow(h, 0.68);
                            const double amp = linearInterpolate(ord, nsy, noisyMix);
                            const double ph = (1.0 - noisyMix) * h * t * 0.9 + noisyMix * r * kTwoPi;
                            sinC[static_cast<size_t>(h)] = amp * std::cos(ph);
                            cosC[static_cast<size_t>(h)] = amp * std::sin(ph);
                        }
                    } else { // Studio families 0..4
                        const int fam = b - kBanksPerCol;
                        for (int h = 1; h <= kMaxHarmonics; ++h) {
                            if (fam == 0) {
                                cosC[static_cast<size_t>(h)] = std::sin(kPi * h * (0.5 - 0.44 * t)) / h;
                            } else if (fam == 1) {
                                const double d = (h - 3.0 - 6.0 * t) / (1.4 + t);
                                const double body = 0.7 + 1.2 * std::exp(-d * d);
                                const double br = 0.92 + 0.72 * t;
                                sinC[static_cast<size_t>(h)] = body * (1.0 - ((h & 1) == 0 ? 0.42 * t : 0.0)) / std::pow(h, br);
                            } else if (fam == 2) {
                                const double f1 = (h - 3.0 - t * 3.2) / 0.95;
                                const double f2 = (h - 13.0 + t * 6.7) / 1.6;
                                const double f3 = (h - 19.0 - t * 4.2) / 2.7;
                                sinC[static_cast<size_t>(h)] =
                                    (0.09 + 1.4 * std::exp(-f1 * f1) + 1.8 * std::exp(-f2 * f2) + 0.8 * std::exp(-f3 * f3))
                                    / std::pow(h, 0.7);
                            } else if (fam == 3) {
                                const double bell = h == 1 ? 0.7 : h == 3 ? 0.62 : h == 7 ? 0.52 : h == 12 ? 0.34 : 0.0;
                                const double glass = h == 1 ? 0.65 : h == 4 ? 0.65 : h == 11 ? 0.48 : h == 19 ? 0.39 : 0.0;
                                sinC[static_cast<size_t>(h)] = bell + t * (glass - bell);
                            } else {
                                const double teeth = 0.5 + 0.5 * std::cos(kTwoPi * h / (3.2 + 5.8 * t));
                                const double ph = 0.9 * std::sin(0.7 * h + 2.0 * t);
                                const double amp = (0.14 + teeth * teeth * teeth) / std::pow(h, 1.32 - 0.58 * t);
                                sinC[static_cast<size_t>(h)] = amp * std::cos(ph);
                                cosC[static_cast<size_t>(h)] = amp * std::sin(ph);
                            }
                        }
                    }

                    if (std::hypot(sinC[1], cosC[1]) < 0.001)
                        sinC[1] += 0.05;

                    // Synthesize incrementally from 1 harmonic up to 256 and snapshot at each mip level!
                    auto &mips = st.data[static_cast<size_t>(b)][static_cast<size_t>(f)];
                    mips.resize(kMipLevels);
                    std::fill(accum.begin(), accum.end(), 0.0);
                    int nextMip = kMipLevels - 1; // 1, 2, 4, ..., 256
                    for (int h = 1; h <= kMaxHarmonics; ++h) {
                        const double sc = sinC[static_cast<size_t>(h)];
                        const double cc = cosC[static_cast<size_t>(h)];
                        if (sc != 0.0 || cc != 0.0) {
                            int phaseIdx = 0;
                            for (int n = 0; n < kTableSize; ++n) {
                                accum[static_cast<size_t>(n)] +=
                                    sc * sinLut[static_cast<size_t>(phaseIdx)]
                                    + cc * cosLut[static_cast<size_t>(phaseIdx)];
                                phaseIdx = (phaseIdx + h) & kTableMask;
                            }
                        }
                        if (nextMip >= 0 && h == kLimits[nextMip]) {
                            double mean = 0.0;
                            for (double v : accum)
                                mean += v;
                            mean /= static_cast<double>(kTableSize);
                            double pk = 1e-6;
                            for (double v : accum)
                                pk = std::max(pk, std::abs(v - mean));
                            auto &tbl = mips[static_cast<size_t>(nextMip)];
                            tbl.resize(kTableSize);
                            for (int n = 0; n < kTableSize; ++n)
                                tbl[static_cast<size_t>(n)] = static_cast<float>((accum[static_cast<size_t>(n)] - mean) / pk);
                            --nextMip;
                        }
                    }
                }
            }
            return st;
        }();
        return kStorage;
    }

    double m_ledDecay;
    double m_syncLedDecay;
    SlewFilter m_pitchSlew, m_posSlew, m_lvlSlew;
    double m_bankSmooth;
    double m_studioSmooth;
    double m_dcStep;
    std::array<double, kTotalBanks> m_bankWeights{};
    double m_studioMix = 0.0;
    double m_phase = 0.0;
    double m_lastSyncV = 0.0;
    double m_syncStepResidual = 0.0;
    double m_dcState = 0.0;
    bool m_first = true;
};

// ---------------------------------------------------------------------------
// CPLX VCO - Thru-Zero FM & 31-Partial Bandlimited Harmonic Complex Oscillator
// ---------------------------------------------------------------------------
class ComplexVcoModule : public CoreModuleBase {
public:
    static constexpr int kMaxHarmonic = 31;

    ComplexVcoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("complex-vco"), ui, false, sr, bs),
          m_acCoeff(std::exp(-kTwoPi * 16.0 / sr)) {}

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

        const double baseFreq = lfMode ? expMap(coarse, 0.003, 30.0) : expMap(coarse, 10.0, 5000.0);
        const double sr = static_cast<double>(m_sampleRate);
        const double taperLo = sr * 0.40;
        const double taperHi = sr * 0.45;
        static constexpr double kTriScale = 8.0 / (kPi * kPi);
        static constexpr double kEvenNorm = 1.65;
        static constexpr double kOddNorm = 1.35;
        double lastFull = 0.0;

        auto nyquistGain = [&](double f) -> double {
            if (f <= taperLo) return 1.0;
            if (f >= taperHi) return 0.0;
            const double t = (taperHi - f) / (taperHi - taperLo);
            return t * t * (3.0 - 2.0 * t);
        };

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rst = std::isfinite(resetIn[i]) && resetIn[i] >= 1.0f;
            if (rst && !m_lastReset) {
                m_phase = 0.0;
                m_corePhase = 0.0;
            }
            m_lastReset = rst;

            const bool flp = std::isfinite(flipIn[i]) && flipIn[i] >= 1.0f;
            if (flp && !m_lastFlip)
                m_dir = -m_dir;
            m_lastFlip = flp;

            const double pitch = clampVal(finiteOr(vOct[i]) + finiteOr(expFm[i]) * expFmAmt, -10.0, 10.0);
            const double pitched = baseFreq * std::pow(2.0, pitch + fine / 12.0);

            double linIn = finiteOr(tzFm[i]) + (tzBias ? 5.0 : 0.0);
            if (tzAc) {
                m_acOut = quietVal(m_acCoeff * (m_acOut + linIn - m_acIn));
                m_acIn = linIn;
                linIn = m_acOut;
            }
            const double freq = clampVal(pitched + baseFreq * 2.0 * (linIn / 5.0) * tzFmAmt,
                                         -taperHi, taperHi) * m_dir;
            const double absFreq = std::abs(freq);
            const double inc = freq / sr;
            m_phase = wrapPhase(m_phase + inc);
            m_corePhase = wrapPhase(m_corePhase + inc * 0.5);

            // Bandlimited Fourier triangle on independent 0.5x corePhase (unaffected by PM!)
            const double coreAngle = kTwoPi * m_corePhase;
            const double cCos1 = std::cos(coreAngle);
            const double cSin1 = std::sin(coreAngle);
            double coreCos = cCos1;
            double coreSin = cSin1;
            const double cCos2 = cCos1 * cCos1 - cSin1 * cSin1;
            const double cSin2 = 2.0 * cSin1 * cCos1;
            double coreTri = 0.0;
            const double coreHz = absFreq * 0.5;
            for (int h = 1; h <= kMaxHarmonic; h += 2) {
                const double g = nyquistGain(coreHz * h);
                if (g <= 0.0)
                    break;
                coreTri += g * coreCos / static_cast<double>(h * h);
                const double nc = coreCos * cCos2 - coreSin * cSin2;
                coreSin = coreSin * cCos2 + coreCos * cSin2;
                coreCos = nc;
            }
            coreTri *= kTriScale;

            // Phase-modulated 31-partial fund / even / odd harmonics via Chebyshev trig recurrence
            const double modPhase = wrapPhase(m_phase + (finiteOr(phaseCv[i]) / 5.0) * phaseAmt * 2.5);
            const double theta = kTwoPi * modPhase;
            const double cos1 = std::cos(theta);
            const double sin1 = std::sin(theta);
            double cosH = cos1;
            double sinH = sin1;
            const double fund = sin1 * nyquistGain(absFreq);
            double even = 0.0;
            double odd = 0.0;
            for (int h = 2; h <= kMaxHarmonic; ++h) {
                const double nc = cosH * cos1 - sinH * sin1;
                sinH = sinH * cos1 + cosH * sin1;
                cosH = nc;
                const double g = nyquistGain(absFreq * h);
                if (g <= 0.0)
                    break;
                if ((h & 1) == 0)
                    even += (g / static_cast<double>(h)) * sinH;
                else
                    odd += (g / static_cast<double>(h)) * sinH;
            }
            even /= kEvenNorm;
            odd /= kOddNorm;

            const double fV = fund * fundLvl * clampVal(finiteOr(fundAm[i], 5.0) / 5.0, -2.0, 2.0) * 5.0;
            const double eV = even * evenLvl * clampVal(finiteOr(evenAm[i], 5.0) / 5.0, -2.0, 2.0) * 5.0;
            const double oV = odd * oddLvl * clampVal(finiteOr(oddAm[i], 5.0) / 5.0, -2.0, 2.0) * 5.0;
            const double fullV = softLimitVoltage(fV + eV + oV, 5.0);

            outCore[i] = static_cast<float>(softLimitVoltage(coreTri * 5.0, 5.0));
            outFund[i] = static_cast<float>(softLimitVoltage(fV, 5.0));
            outEven[i] = static_cast<float>(softLimitVoltage(eV, 5.0));
            outOdd[i] = static_cast<float>(softLimitVoltage(oV, 5.0));
            outFull[i] = static_cast<float>(fullV);
            lastFull = fullV / 5.0;
        }

        m_leds[QStringLiteral("positive")] = lastFull >= 0.0 ? clampVal(lastFull, 0.0, 1.0) : 0.0;
        m_leds[QStringLiteral("negative")] = lastFull < 0.0 ? clampVal(-lastFull, 0.0, 1.0) : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_corePhase = 0.0;
        m_dir = 1.0;
        m_acIn = m_acOut = 0.0;
        m_lastReset = false;
        m_lastFlip = false;
    }

private:
    double m_acCoeff;
    double m_phase = 0.0;
    double m_corePhase = 0.0;
    double m_dir = 1.0;
    double m_acIn = 0.0;
    double m_acOut = 0.0;
    bool m_lastReset = false;
    bool m_lastFlip = false;
};

// ---------------------------------------------------------------------------
// ENSEMBLE - 16-Oscillator Scale/CrossFM/Twist/Warp/Brass Ensemble (4ms-inspired)
// ---------------------------------------------------------------------------
class EnsembleVcoModule : public CoreModuleBase {
public:
    static constexpr int kMaxOsc = 16;

    EnsembleVcoModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("ensemble-vco"), ui, false, sr, bs),
          m_rng(404),
          m_smooth8ms(1.0 - std::exp(-1.0 / (0.008 * sr))),
          m_dcStep(1.0 - std::exp(-kTwoPi * 10.0 / sr)) {
        reset();
    }

    void process() override {
        // Exact 3x10 SCALE_GROUPS from eurorack-js/src/js/modules/ensemble-vco/index.js
        static const std::vector<double> kScales[3][10] = {
            {
                {0,1,2,3,4,5,6,7,8,9,10,11}, {0,2,4,5,7,9,11}, {0,2,3,5,7,8,10},
                {0,2,3,5,7,9,10}, {0,2,4,7,9}, {0,3,5,7,10}, {0,2,5,7,10},
                {0,1,4,5,7,8,11}, {0,2,4,6,8,10}, {0,3,6,9}
            },
            {
                {0,12}, {0,7.02,12}, {0,3.86,7.02,10.88,12}, {0,5.04,7.02,12},
                {0,2.04,3.86,5.51,7.02,8.41,9.69,10.88,12}, {0,4.98,9.69,12},
                {0,6,12}, {0,2.31,4.62,6.93,9.24,12}, {0,1.12,4.77,7.31,10.16,12},
                {0,0.14,7.02,7.16,12}
            },
            {
                {0,5,9,14}, {0,3,7,10,15}, {0,4,11,16}, {0,2.5,6.5,10.5,15},
                {0,1.7,5.4,9.8,14.3}, {0,6.8,11.1,17}, {0,3.2,8.1,13.7},
                {0,2,7,12,19}, {0,4.5,9.5,15.5}, {0,1,4,8,13,19}
            }
        };

        const double rootKnob = clampVal(param(QStringLiteral("root")), 0.0, 1.0);
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), -2.0, 2.0);
        const double fineKnob = clampVal(param(QStringLiteral("fine")), -1.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double scaleKnob = clampVal(param(QStringLiteral("scale")), 0.0, 9.0);
        const int scaleGroup = static_cast<int>(clampVal(std::round(param(QStringLiteral("scaleGroup"))), 0.0, 2.0));
        const double detune = clampVal(param(QStringLiteral("detune")), 0.0, 1.0);
        const double waveTarget = param(QStringLiteral("wave")) >= 0.5 ? 1.0 : 0.0;
        const double driftTarget = clampVal(param(QStringLiteral("drift")), 0.0, 1.0);
        const int oscCount = static_cast<int>(clampVal(std::round(param(QStringLiteral("oscillatorCount"))), 1.0, 16.0));
        const double balanceKnob = clampVal(param(QStringLiteral("balance")), 0.0, 1.0);
        const double crossFmKnob = clampVal(param(QStringLiteral("crossFm")), 0.0, 1.0);
        const int crossFmMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("crossFmMode"))), 0.0, 2.0));
        const double twistKnob = clampVal(param(QStringLiteral("twist")), 0.0, 1.0);
        const int twistMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("twistMode"))), 0.0, 2.0));
        const double warpKnob = clampVal(param(QStringLiteral("warp")), 0.0, 1.0);
        const int warpMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("warpMode"))), 0.0, 2.0));
        const double crossfade = clampVal(param(QStringLiteral("crossfade")), 0.0, 1.0);
        const int stereoMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("stereoMode"))), 0.0, 2.0));
        const int freezeMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("freezeMode"))), 0.0, 2.0));
        const bool freezeParam = param(QStringLiteral("freeze")) >= 0.5;
        const bool learnOn = param(QStringLiteral("learnMode")) >= 0.5;

        if (m_first) {
            m_waveMix = waveTarget;
            m_driftAmt = driftTarget;
            m_first = false;
        }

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
        const double baseRootHz = expMap(rootKnob, 27.5, 440.0);
        int lastScaleIdx = 0;

        auto quantizeScale = [](double posSemi, const std::vector<double> &notes, int group, double xf) -> double {
            const int n = static_cast<int>(notes.size());
            if (n <= 1) return 0.0;
            double octShift = 0.0;
            double degPos = posSemi;
            if (group < 2) {
                const double span = (group == 0) ? 12.0 : std::max(1.0, notes.back());
                octShift = std::floor(posSemi / span) * span;
                degPos = posSemi - octShift;
            }
            const int maxIdx = (group == 1) ? std::max(1, n - 1) : n;
            const double scaled = clampVal(degPos / 12.0, 0.0, 4.0) * static_cast<double>(maxIdx);
            const int i0 = std::clamp(static_cast<int>(std::floor(scaled)), 0, n - 1);
            const int i1 = std::min(n - 1, i0 + 1);
            const double frac = scaled - std::floor(scaled);
            const double s = frac * frac * (3.0 - 2.0 * frac);
            return octShift + linearInterpolate(notes[static_cast<size_t>(i0)], notes[static_cast<size_t>(i1)], s * xf);
        };

        auto twistPhase = [](double ph, double amt, int mode, bool &silent) -> double {
            silent = false;
            if (amt <= 1e-4) return ph;
            if (mode == 0) {
                const double pw = 1.0 + 5.0 * amt;
                return ph < 0.5 ? (0.5 * std::pow(2.0 * ph, pw)) : (1.0 - 0.5 * std::pow(2.0 * (1.0 - ph), pw));
            }
            if (mode == 1) {
                const double width = std::max(0.05, 1.0 - 0.9 * amt);
                if (ph >= width) {
                    silent = true;
                    return 0.0;
                }
                return ph / width;
            }
            const double steps = std::max(4.0, std::round(64.0 - 60.0 * amt));
            return std::floor(ph * steps) / steps;
        };

        auto warpSample = [](double x, double amt, int mode) -> double {
            if (amt <= 1e-4) return x;
            if (mode == 0) { // Fold
                const double d = x * (1.0 + 6.0 * amt);
                const double folded = std::sin(kPi * 0.5 * d);
                return linearInterpolate(x, folded, std::min(1.0, amt * 2.0));
            }
            if (mode == 1) { // Chebyshev T_order(x)
                const int order = static_cast<int>(std::round(1.0 + 15.0 * amt));
                double t0 = 1.0, t1 = x;
                for (int k = 2; k <= order; ++k) {
                    const double t2 = 2.0 * x * t1 - t0;
                    t0 = t1;
                    t1 = t2;
                }
                return t1;
            }
            const double segs = std::round(2.0 + 6.0 * amt);
            const double q = std::round(x * segs) / segs;
            return linearInterpolate(x, q, amt);
        };

        auto brassSaw = [](double ph, double halfInc) -> double {
            if (halfInc > 0.023) {
                const double blend = clampVal((halfInc - 0.023) / (0.055 - 0.023), 0.0, 1.0);
                double saw = 2.0 * ph - 1.0 - polyBlep(ph, halfInc);
                if (blend > 0.0) {
                    const int lim = std::max(1, static_cast<int>(std::floor(0.25 / halfInc)));
                    double add = 0.0;
                    for (int h = 1; h <= lim; ++h)
                        add += std::sin(kTwoPi * h * ph) / static_cast<double>(h);
                    add *= -2.0 / kPi;
                    saw = linearInterpolate(saw, add, blend);
                }
                return saw;
            }
            return 2.0 * ph - 1.0 - polyBlep(ph, halfInc);
        };

        for (int i = 0; i < m_blockSize; ++i) {
            m_waveMix += m_smooth8ms * (waveTarget - m_waveMix);
            m_driftAmt += m_smooth8ms * (driftTarget - m_driftAmt);

            const bool fTrigHigh = std::isfinite(freezeTrig[i]) && freezeTrig[i] > 2.5f;
            if (fTrigHigh && !m_lastFreezeTrig)
                m_freezeLatched = !m_freezeLatched;
            m_lastFreezeTrig = fTrigHigh;
            const bool isFrozen = freezeParam ^ m_freezeLatched;

            const int sIdx = static_cast<int>(std::round(clampVal(scaleKnob + (finiteOr(scaleCv[i]) / 5.0) * 9.0, 0.0, 9.0)));
            lastScaleIdx = sIdx;
            const auto &notes = kScales[scaleGroup][sIdx];

            const double spread = clampVal(spreadKnob + finiteOr(spreadCv[i]) / 5.0, 0.0, 1.0);
            const double balance = clampVal(balanceKnob + finiteOr(balCv[i]) / 5.0, 0.0, 1.0);
            const double crossFm = clampVal(crossFmKnob + finiteOr(fmCv[i]) / 5.0, 0.0, 1.0);
            const double twist = clampVal(twistKnob + finiteOr(twistCv[i]) / 5.0, 0.0, 1.0);
            const double warp = clampVal(warpKnob + finiteOr(warpCv[i]) / 5.0, 0.0, 1.0);
            const double rootSemi = clampVal(finiteOr(rootCv[i]), -5.0, 5.0) * 12.0;
            const double postSemi = pitchKnob * 24.0 + clampVal(finiteOr(pitchCv[i]), -5.0, 5.0) * 12.0 + fineKnob;

            // Update slow piecewise-linear ±6 cent seeded drift
            for (int v = 0; v < oscCount; ++v) {
                const size_t vi = static_cast<size_t>(v);
                if (--m_driftRem[vi] <= 0) {
                    m_driftRem[vi] = static_cast<int>(sr * (2.0 + m_rng.nextUnit() * 4.0));
                    m_driftTarget[vi] = m_rng.nextBipolar() * 0.06; // ±6 cents in semitones
                }
                m_driftVal[vi] += (m_driftTarget[vi] - m_driftVal[vi]) / static_cast<double>(std::max(1, m_driftRem[vi]));
            }

            // Snapshot previous sines for voice-order-independent Cross-FM
            const std::array<double, kMaxOsc> modSines = m_prevSines;

            // Compute balance weights (cached across samples when balance & oscCount unchanged)
            if (std::abs(balance - m_cachedBalance) > 1e-7 || oscCount != m_cachedOscCount) {
                double wSq = 0.0;
                const double invCount = oscCount > 1 ? (1.0 / static_cast<double>(oscCount - 1)) : 0.0;
                for (int v = 0; v < oscCount; ++v) {
                    const double pos = static_cast<double>(v) * invCount;
                    const double w = balance < 0.5
                                         ? fastExp2(-pos * (0.5 - balance) * 11.541560327111707)
                                         : fastExp2(-(1.0 - pos) * (balance - 0.5) * 11.541560327111707);
                    m_cachedWeights[static_cast<size_t>(v)] = w;
                    wSq += w * w;
                }
                const double invNorm = 1.0 / std::sqrt(std::max(1e-9, wSq));
                for (int v = 0; v < oscCount; ++v)
                    m_cachedWeights[static_cast<size_t>(v)] *= invNorm;
                m_cachedBalance = balance;
                m_cachedOscCount = oscCount;
            }

            double sumMono = 0.0, sumA = 0.0, sumB = 0.0;
            double bEvenM = 0.0, bOddM = 0.0, bEvenA = 0.0, bOddA = 0.0, bEvenB = 0.0, bOddB = 0.0;
            const bool doBrass = m_waveMix > 1e-4;
            const double invSr = 1.0 / sr;
            const double maxHz = sr * 0.44;
            const double invCountM1 = oscCount > 1 ? (1.0 / static_cast<double>(oscCount - 1)) : 0.0;

            for (int v = 0; v < oscCount; ++v) {
                const size_t vi = static_cast<size_t>(v);
                const bool voiceFrozen = isFrozen && (freezeMode == 0 ? (v == 0)
                                                      : (freezeMode == 1 ? (v < oscCount / 2) : ((v & 1) == 0)));
                double hz = m_frozenHz[vi];
                if (!voiceFrozen) {
                    const double qSemi = quantizeScale(rootSemi + spread * static_cast<double>(v) * 2.5,
                                                       notes, scaleGroup, crossfade);
                    const double detOffset = oscCount > 1
                                                 ? (static_cast<double>(v) * invCountM1 * 2.0 - 1.0) * (detune * 0.4)
                                                 : 0.0;
                    const double totalSemi = qSemi + postSemi + detOffset + m_driftVal[vi] * m_driftAmt;
                    hz = clampVal(baseRootHz * fastExp2(totalSemi * (1.0 / 12.0)), 8.0, maxHz);
                    m_frozenHz[vi] = hz;
                }

                const double fmSrc = (crossFmMode == 0) ? modSines[0]
                                     : (crossFmMode == 1 ? modSines[static_cast<size_t>(v == 0 ? (oscCount - 1) : (v - 1))]
                                                         : modSines[static_cast<size_t>(oscCount - 1)]);
                const double modHz = clampVal(hz * (1.0 + fmSrc * crossFm * 0.45), 8.0, maxHz);
                const double inc = modHz * invSr;
                const double halfInc = inc * 0.5;
                const double ph0 = m_phases[vi];
                const double phHalf = wrapPhase(ph0 + halfInc);
                m_phases[vi] = wrapPhase(ph0 + inc);

                const double w = m_cachedWeights[vi];
                const bool toA = (stereoMode == 0) ? ((v & 1) == 0)
                                 : (stereoMode == 1 ? (v < oscCount / 2) : (v == 0));

                // Sine path
                bool sil = false;
                const double tp = twistPhase(ph0, twist, twistMode, sil);
                const double sineVal = sil ? 0.0 : warpSample(fastSinTurns(tp), warp, warpMode);
                m_prevSines[vi] = sineVal;
                const double sw = sineVal * w;
                sumMono += sw;
                if (toA) sumA += sw; else sumB += sw;

                // 2x oversampled Brass path
                if (doBrass) {
                    bool sil0 = false, sil1 = false;
                    const double tp0 = twistPhase(ph0, twist, twistMode, sil0);
                    const double tp1 = twistPhase(phHalf, twist, twistMode, sil1);
                    const double br0 = sil0 ? 0.0 : warpSample(brassSaw(tp0, halfInc), warp, warpMode);
                    const double br1 = sil1 ? 0.0 : warpSample(brassSaw(tp1, halfInc), warp, warpMode);
                    bEvenM += br0 * w; bOddM += br1 * w;
                    if (toA) { bEvenA += br0 * w; bOddA += br1 * w; }
                    else { bEvenB += br0 * w; bOddB += br1 * w; }
                }
            }

            double finalM = softLimitVoltage(sumMono * 2.2, 4.80, 0.90);
            double finalA = softLimitVoltage(sumA * 2.2, 4.80, 0.90);
            double finalB = softLimitVoltage(sumB * 2.2, 4.80, 0.90);

            if (doBrass) {
                const double bm = m_osMono.down(softLimitVoltage(bEvenM * 3.0, 4.5), softLimitVoltage(bOddM * 3.0, 4.5));
                const double ba = m_osA.down(softLimitVoltage(bEvenA * 3.0, 4.5), softLimitVoltage(bOddA * 3.0, 4.5));
                const double bb = m_osB.down(softLimitVoltage(bEvenB * 3.0, 4.5), softLimitVoltage(bOddB * 3.0, 4.5));
                m_dcM += m_dcStep * (bm - m_dcM);
                m_dcA += m_dcStep * (ba - m_dcA);
                m_dcB += m_dcStep * (bb - m_dcB);
                finalM = softLimitVoltage(linearInterpolate(finalM, bm - m_dcM, m_waveMix), 5.0);
                finalA = softLimitVoltage(linearInterpolate(finalA, ba - m_dcA, m_waveMix), 5.0);
                finalB = softLimitVoltage(linearInterpolate(finalB, bb - m_dcB, m_waveMix), 5.0);
            }

            outMono[i] = static_cast<float>(finalM);
            outA[i] = static_cast<float>(finalA);
            outB[i] = static_cast<float>(finalB);
        }

        m_leds[QStringLiteral("learn")] = learnOn ? 1.0 : 0.0;
        m_leds[QStringLiteral("freeze")] = (freezeParam ^ m_freezeLatched) ? 1.0 : 0.0;
        m_leds[QStringLiteral("scale")] = static_cast<double>(lastScaleIdx) / 9.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phases.fill(0.0);
        m_prevSines.fill(0.0);
        m_frozenHz.fill(110.0);
        m_driftVal.fill(0.0);
        m_driftTarget.fill(0.0);
        m_driftRem.fill(1);
        m_osMono.reset();
        m_osA.reset();
        m_osB.reset();
        m_dcM = m_dcA = m_dcB = 0.0;
        m_freezeLatched = false;
        m_lastFreezeTrig = false;
        m_first = true;
    }

private:
    Pcg32 m_rng;
    double m_smooth8ms;
    double m_dcStep;
    std::array<double, kMaxOsc> m_phases{};
    std::array<double, kMaxOsc> m_prevSines{};
    std::array<double, kMaxOsc> m_frozenHz{};
    std::array<double, kMaxOsc> m_driftVal{};
    std::array<double, kMaxOsc> m_driftTarget{};
    std::array<int, kMaxOsc> m_driftRem{};
    Oversampler2x m_osMono, m_osA, m_osB;
    double m_dcM = 0.0, m_dcA = 0.0, m_dcB = 0.0;
    double m_waveMix = 0.0, m_driftAmt = 0.0;
    bool m_freezeLatched = false;
    bool m_lastFreezeTrig = false;
    bool m_first = true;
    double m_cachedBalance = -1.0;
    int m_cachedOscCount = -1;
    std::array<double, kMaxOsc> m_cachedWeights{};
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
// DRONE VOICE - 8-Sine Swarm + 4-Line Stereo Space/Metal Comb Network + 2x Sat
// ---------------------------------------------------------------------------
class DroneVoiceModule : public CoreModuleBase {
public:
    static constexpr int kVoices = 8;
    static constexpr int kLines = 4;

    DroneVoiceModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("drone-voice"), ui, false, sr, bs),
          m_lineLen(std::max(4096, static_cast<int>(std::ceil(sr * 0.55)) + 16)),
          m_apLenL(std::max(16, static_cast<int>(std::lround(sr * 0.0079)))),
          m_apLenR(std::max(16, static_cast<int>(std::lround(sr * 0.0117)))),
          m_smooth8ms(1.0 - std::exp(-1.0 / (0.008 * sr))),
          m_dcStep(1.0 - std::exp(-kTwoPi * 7.0 / sr)),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {
        for (int ch = 0; ch < 2; ++ch) {
            for (int l = 0; l < kLines; ++l)
                m_lines[ch][static_cast<size_t>(l)].assign(static_cast<size_t>(m_lineLen), 0.0f);
        }
        m_apBufL.assign(static_cast<size_t>(m_apLenL), 0.0f);
        m_apBufR.assign(static_cast<size_t>(m_apLenR), 0.0f);
        reseedVoices(7);
    }

    void process() override {
        static constexpr double kPartials[kVoices] = {0, 0, 0, 1, 1, 2, 3, 5};

        const double rootKnob = clampVal(param(QStringLiteral("root")), 0.0, 1.0);
        const double spreadKnob = clampVal(param(QStringLiteral("spread")), 0.0, 1.0);
        const double morphKnob = clampVal(param(QStringLiteral("morph")), 0.0, 1.0);
        const double scanKnob = clampVal(param(QStringLiteral("scan")), 0.0, 1.0);
        const int seed = static_cast<int>(clampVal(std::round(param(QStringLiteral("seed"))), 0.0, 31.0));
        const double toneKnob = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double timeKnob = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double formKnob = clampVal(param(QStringLiteral("form")), 0.0, 1.0);
        const double fbKnob = clampVal(param(QStringLiteral("feedback")), -1.0, 1.0);
        const double sourceKnob = clampVal(param(QStringLiteral("source")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double levelKnob = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const double engineTarget = param(QStringLiteral("engine")) >= 0.5 ? 1.0 : 0.0;

        if (seed != m_lastSeed)
            reseedVoices(seed);
        if (m_first) {
            m_engineSmooth = engineTarget;
            m_toneSmooth = toneKnob;
            m_timeSmooth = timeKnob;
            m_fbSmooth = fbKnob;
            m_sourceSmooth = sourceKnob;
            m_mixSmooth = mixKnob;
            m_levelSmooth = levelKnob;
            m_first = false;
        }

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
        const double invSr = 1.0 / sr;
        const double baseHz = 16.35 * fastExp2(5.0 * rootKnob);
        static constexpr double kLog2Of100 = 6.643856189774724;
        // Precomputed cos/sin of 2*pi/7 for angle-addition recurrence of scan cosine weights
        static constexpr double kCosStep7 =  0.62348980185873353052; // cos(2*pi/7)
        static constexpr double kSinStep7 =  0.78183148246802980871; // sin(2*pi/7)
        double pkL = 0.0, pkR = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            m_engineSmooth += m_smooth8ms * (engineTarget - m_engineSmooth);
            m_toneSmooth += m_smooth8ms * (toneKnob - m_toneSmooth);
            m_timeSmooth += m_smooth8ms * (timeKnob - m_timeSmooth);
            m_fbSmooth += m_smooth8ms * (fbKnob - m_fbSmooth);
            m_sourceSmooth += m_smooth8ms * (sourceKnob - m_sourceSmooth);
            m_mixSmooth += m_smooth8ms * (mixKnob - m_mixSmooth);
            m_levelSmooth += m_smooth8ms * (levelKnob - m_levelSmooth);

            const double f0 = clampVal(baseHz * fastExp2(clampVal(finiteOr(vOct[i]), -6.0, 6.0)), 12.0, sr * 0.44);
            const double spread = clampVal(spreadKnob + finiteOr(spreadCv[i]) * 0.2, 0.0, 1.0);
            const double morph = clampVal(morphKnob + finiteOr(morphCv[i]) * 0.2, 0.0, 1.0);
            const double scan = clampVal(scanKnob + finiteOr(scanCv[i]) * 0.2, 0.0, 1.0);
            const double form = clampVal(formKnob + finiteOr(formCv[i]) * 0.2, 0.0, 1.0);
            const double vca = clampVal(finiteOr(levelCv[i], 5.0), 0.0, 5.0) * 0.2;

            double cScan = fastCosTurns(scan);
            double sScan = fastSinTurns(scan);
            double sumA = 0.0, sumB = 0.0;
            for (int v = 0; v < kVoices; ++v) {
                const size_t vi = static_cast<size_t>(v);
                const double ratio = (v == 0) ? 1.0 : ((1.0 + kPartials[v] * morph) * (1.0 + 0.032 * spread * m_offsets[vi]));
                const double hz = f0 * ratio;
                const double normHz = hz * invSr;
                const double nyqFade = clampVal((0.48 - normHz) * 20.0, 0.0, 1.0);
                m_phases[vi] = wrapPhase(m_phases[vi] + std::min(normHz, 0.48));
                double w = 0.85;
                if (v > 0) {
                    w = 0.12 + 0.64 * (0.5 + 0.5 * cScan);
                    // Rotate by -2*pi/7 for next partial: cos(a - b) = c*cb + s*sb, sin(a - b) = s*cb - c*sb
                    const double nextC = cScan * kCosStep7 + sScan * kSinStep7;
                    const double nextS = sScan * kCosStep7 - cScan * kSinStep7;
                    cScan = nextC;
                    sScan = nextS;
                }
                const double s = fastSinTurns(m_phases[vi]) * w * nyqFade;
                sumA += ((v == 0 || (v & 1)) ? 1.0 : 0.35) * s;
                sumB += ((v == 0 || !(v & 1)) ? 1.0 : 0.35) * s;
            }

            const double srcL = sumA * m_sourceSmooth * 1.8 + finiteOr(inL[i]);
            const double srcR = sumB * m_sourceSmooth * 1.8 + finiteOr(inR[i]);

            if (std::abs(m_toneSmooth - m_cachedToneSmooth) > 1e-6) {
                const double toneHz = std::min(sr * 0.4, 180.0 * fastExp2(m_toneSmooth * kLog2Of100));
                m_cachedToneCoeff = 1.0 - std::exp(-kTwoPi * toneHz * invSr);
                m_cachedToneSmooth = m_toneSmooth;
            }
            const double toneCoeff = m_cachedToneCoeff;
            m_toneStateL = quietVal(m_toneStateL + toneCoeff * (srcL - m_toneStateL));
            m_toneStateR = quietVal(m_toneStateR + toneCoeff * (srcR - m_toneStateR));

            // VCA sits UPSTREAM of the space/comb network so closing VCA leaves tails ringing!
            const double dryL = m_toneStateL * vca;
            const double dryR = m_toneStateR * vca;

            const double echoSamples = sr * (0.028 + 0.34 * m_timeSmooth * m_timeSmooth);
            const double period = (sr / f0) * (0.7 + 1.6 * (echoSamples * invSr));
            const double fb = clampVal(m_fbSmooth * 0.915, -0.915, 0.915);
            const double apGain = form * 0.64;

            const double dryCh[2] = {dryL, dryR};
            double wetCh[2] = {0.0, 0.0};
            for (int ch = 0; ch < 2; ++ch) {
                double lineSum = 0.0;
                for (int l = 0; l < kLines; ++l) {
                    const size_t li = static_cast<size_t>(l);
                    const double echoD = echoSamples * (m_echoBase[ch][li] + form * l * 0.048);
                    const double combD = period / (1.0 + form * m_combSpread[ch][li]);
                    const double targetD = clampVal(linearInterpolate(echoD, combD, m_engineSmooth),
                                                    2.0, static_cast<double>(m_lineLen - 4));
                    m_curDelay[ch][li] += m_smooth8ms * (targetD - m_curDelay[ch][li]);
                    const double tap = linearCircularRead(m_lines[ch][li].data(), m_lineLen,
                                                          static_cast<double>(m_lineWrite[ch][li]) - m_curDelay[ch][li]);
                    m_lineDc[ch][li] = quietVal(m_lineDc[ch][li] + m_dcStep * (tap - m_lineDc[ch][li]));
                    const double cleanTap = tap - m_lineDc[ch][li];
                    m_lines[ch][li][static_cast<size_t>(m_lineWrite[ch][li])] =
                        static_cast<float>(softLimitVoltage(dryCh[ch] * 0.35 + cleanTap * fb, 8.0));
                    if (++m_lineWrite[ch][li] >= m_lineLen)
                        m_lineWrite[ch][li] = 0;
                    lineSum += cleanTap;
                }
                lineSum *= 0.5;
                // Schroeder allpass diffuser
                auto &apBuf = (ch == 0) ? m_apBufL : m_apBufR;
                const int apLen = (ch == 0) ? m_apLenL : m_apLenR;
                int &apIdx = (ch == 0) ? m_apIdxL : m_apIdxR;
                const double apRead = static_cast<double>(apBuf[static_cast<size_t>(apIdx)]);
                const double apIn = quietVal(lineSum + apRead * apGain);
                apBuf[static_cast<size_t>(apIdx)] = static_cast<float>(apIn);
                if (++apIdx >= apLen)
                    apIdx = 0;
                wetCh[ch] = apRead - apIn * apGain;
            }

            const double preL = linearInterpolate(dryL, wetCh[0], m_mixSmooth) * m_levelSmooth;
            const double preR = linearInterpolate(dryR, wetCh[1], m_mixSmooth) * m_levelSmooth;

            // 2x oversampled output saturator (4.75 * tanh(x / 4.75)) + 7 Hz DC block
            constexpr double kInvSat = 1.0 / 4.75;
            const double eL = m_osL.up(preL);
            const double satL = m_osL.down(4.75 * fastTanh(eL * kInvSat), 4.75 * fastTanh(m_osL.odd * kInvSat));
            const double eR = m_osR.up(preR);
            const double satR = m_osR.down(4.75 * fastTanh(eR * kInvSat), 4.75 * fastTanh(m_osR.odd * kInvSat));
            m_outDcL = quietVal(m_outDcL + m_dcStep * (satL - m_outDcL));
            m_outDcR = quietVal(m_outDcR + m_dcStep * (satR - m_outDcR));

            const double yL = clampVal(satL - m_outDcL, -5.0, 5.0);
            const double yR = clampVal(satR - m_outDcR, -5.0, 5.0);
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
        for (int ch = 0; ch < 2; ++ch) {
            for (int l = 0; l < kLines; ++l) {
                std::fill(m_lines[ch][static_cast<size_t>(l)].begin(), m_lines[ch][static_cast<size_t>(l)].end(), 0.0f);
                m_lineWrite[ch][static_cast<size_t>(l)] = 0;
                m_lineDc[ch][static_cast<size_t>(l)] = 0.0;
                m_curDelay[ch][static_cast<size_t>(l)] = 200.0;
            }
        }
        std::fill(m_apBufL.begin(), m_apBufL.end(), 0.0f);
        std::fill(m_apBufR.begin(), m_apBufR.end(), 0.0f);
        m_apIdxL = m_apIdxR = 0;
        m_toneStateL = m_toneStateR = 0.0;
        m_outDcL = m_outDcR = 0.0;
        m_osL.reset();
        m_osR.reset();
        m_first = true;
    }

private:
    void reseedVoices(int seed) {
        m_lastSeed = seed;
        Pcg32 rng(seed + 11);
        for (int v = 0; v < kVoices; ++v)
            m_offsets[static_cast<size_t>(v)] = rng.nextBipolar();
        for (int ch = 0; ch < 2; ++ch) {
            for (int l = 0; l < kLines; ++l) {
                const double tap = rng.nextUnit();
                m_echoBase[ch][static_cast<size_t>(l)] = 0.77 + 0.28 * tap;
                m_combSpread[ch][static_cast<size_t>(l)] = l * 0.47 + 0.32 * tap;
            }
        }
    }

    int m_lineLen;
    int m_apLenL, m_apLenR;
    double m_smooth8ms;
    double m_dcStep;
    double m_ledDecay;
    std::array<double, kVoices> m_phases{};
    std::array<double, kVoices> m_offsets{};
    std::array<std::array<std::vector<float>, kLines>, 2> m_lines{};
    std::array<std::array<int, kLines>, 2> m_lineWrite{};
    std::array<std::array<double, kLines>, 2> m_lineDc{};
    std::array<std::array<double, kLines>, 2> m_curDelay{};
    std::array<std::array<double, kLines>, 2> m_echoBase{};
    std::array<std::array<double, kLines>, 2> m_combSpread{};
    std::vector<float> m_apBufL, m_apBufR;
    int m_apIdxL = 0, m_apIdxR = 0;
    Oversampler2x m_osL, m_osR;
    double m_cachedToneSmooth = -1.0;
    double m_cachedToneCoeff = 0.1;
    double m_toneStateL = 0.0, m_toneStateR = 0.0;
    double m_outDcL = 0.0, m_outDcR = 0.0;
    double m_engineSmooth = 0.0, m_toneSmooth = 0.5, m_timeSmooth = 0.5;
    double m_fbSmooth = 0.0, m_sourceSmooth = 0.8, m_mixSmooth = 0.5, m_levelSmooth = 0.8;
    int m_lastSeed = -1;
    bool m_first = true;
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
