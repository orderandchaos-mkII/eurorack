#include "core_modules.h"
#include "module_base.h"

#include <array>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// VCF - 24dB/oct Transistor Ladder Filter
// ---------------------------------------------------------------------------
class VcfModule : public CoreModuleBase {
public:
    VcfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vcf"), ui, false, sr, bs),
          m_cutoffSlew(sr, 2.0) {}

    void process() override {
        const double cutoffKnob = clampVal(param(QStringLiteral("cutoff")), 0.0, 1.0);
        const double cutoffHz = 20.0 * std::pow(1000.0, cutoffKnob);
        const double baseRes = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);

        const float *audioIn = m_inputs[QStringLiteral("audio")].data();
        const float *cutoffCV = m_inputs[QStringLiteral("cutoffCV")].data();
        const float *resCV = m_inputs[QStringLiteral("resCV")].data();
        float *lpf = m_outputs[QStringLiteral("lpf")].data();
        float *bpf = m_outputs[QStringLiteral("bpf")].data();
        float *hpf = m_outputs[QStringLiteral("hpf")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double cvMod = clampVal(finiteOr(cutoffCV[i]), 0.0, 5.0) / 5.0;
            const double modulatedHz = cutoffHz * std::pow(4.0, cvMod);
            const double res = clampVal(baseRes + finiteOr(resCV[i]) / 10.0, 0.0, 1.1);
            const double k = res * 4.0;

            const double cutoffSmooth = m_cutoffSlew.process(modulatedHz);
            const double fc = clampVal(cutoffSmooth / m_sampleRate, 0.0001, 0.45);
            const double g = std::tan(kPi * fc);
            const double G = g / (1.0 + g);

            const double compensation = 1.0 + k * 0.5;
            double input = (finiteOr(audioIn[i]) / 5.0) * compensation;
            if (res >= 0.98 && !m_selfOscSeeded) {
                input += 1e-9;
                m_selfOscSeeded = true;
            } else if (res < 0.9) {
                m_selfOscSeeded = false;
            }

            const double feedback = std::isfinite(m_delay[3]) ? m_delay[3] : 0.0;
            const double u = input - std::tanh(feedback * k);

            for (int p = 0; p < 4; ++p) {
                const double prevStage = (p == 0) ? u : m_stage[static_cast<size_t>(p - 1)];
                const double prevDelay = std::isfinite(m_delay[static_cast<size_t>(p)])
                                             ? m_delay[static_cast<size_t>(p)]
                                             : 0.0;
                const double v = G * (prevStage - prevDelay);
                const double nextStage = v + prevDelay;
                const double nextDelay = nextStage + v;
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

// ---------------------------------------------------------------------------
// ANALOG VCF - Stereo 3-Mode Diode / Ladder / SEM Oversampled Filter
// ---------------------------------------------------------------------------
class AnalogVcfModule : public CoreModuleBase {
public:
    AnalogVcfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("analog-vcf"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double cutoffKnob = clampVal(param(QStringLiteral("cutoff")), 0.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const double driveKnob = clampVal(param(QStringLiteral("drive")), 0.0, 1.0);
        const double cvAmt = clampVal(param(QStringLiteral("cvAmt")), -1.0, 1.0);
        const double response = clampVal(param(QStringLiteral("response")), 0.0, 1.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *cutCv = m_inputs[QStringLiteral("cutoffCV")].data();
        const float *resCv = m_inputs[QStringLiteral("resCV")].data();
        const float *drvCv = m_inputs[QStringLiteral("driveCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double osSr = static_cast<double>(m_sampleRate) * 2.0;
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double cutNorm = clampVal(cutoffKnob + (finiteOr(cutCv[i]) / 5.0) * cvAmt * 0.6, 0.0, 1.0);
            const double hz = expMap(cutNorm, 20.0, 18000.0);
            const double res = clampVal(resKnob + finiteOr(resCv[i]) / 10.0, 0.0, 1.0);
            const double drv = 1.0 + clampVal(driveKnob + finiteOr(drvCv[i]) / 10.0, 0.0, 1.0) * 5.0;

            const double g = std::tan(kPi * clampVal(hz / osSr, 0.0001, 0.45));
            const double G = g / (1.0 + g);

            const double inSamples[2] = {finiteOr(inL[i]) / 5.0, finiteOr(inR[i]) / 5.0};
            double outs[2] = {0.0, 0.0};

            for (int ch = 0; ch < 2; ++ch) {
                const double even = m_os[ch].up(inSamples[ch]);
                const double odd = m_os[ch].odd;
                const double y0 = stepChannel(m_ch[ch], even, G, g, res, drv, response, mode);
                const double y1 = stepChannel(m_ch[ch], odd, G, g, res, drv, response, mode);
                outs[ch] = softLimitVoltage(m_os[ch].down(y0, y1) * 5.0, 5.0);
            }

            outL[i] = static_cast<float>(outs[0]);
            outR[i] = static_cast<float>(outs[1]);
            peak = std::max(peak, std::max(std::abs(outs[0]), std::abs(outs[1])));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (int c = 0; c < 2; ++c) {
            m_ch[c] = {};
            m_os[c].reset();
        }
    }

private:
    struct ChannelState {
        std::array<double, 4> s{};
        double ic1 = 0.0;
        double ic2 = 0.0;
    };

    static double stepChannel(ChannelState &st, double x, double G, double g, double res,
                              double drv, double response, int mode) {
        const double driven = std::tanh(x * drv);
        if (mode == 2) {
            // 12 dB/oct Oberheim SEM State-Variable morphing LP -> Notch -> HP
            const double k = 2.0 - 1.92 * res;
            const double a1 = 1.0 / (1.0 + g * (g + k));
            const double a2 = g * a1;
            const double a3 = g * a2;
            const double v3 = driven - st.ic2;
            const double v1 = a1 * st.ic1 + a2 * v3;
            const double v2 = st.ic2 + a2 * st.ic1 + a3 * v3;
            st.ic1 = quietVal(2.0 * v1 - st.ic1);
            st.ic2 = quietVal(2.0 * v2 - st.ic2);
            const double lp = v2;
            const double bp = v1;
            const double hp = driven - k * v1 - v2;
            const double notch = lp + hp;
            return response < 0.5
                       ? linearInterpolate(lp, notch * 0.7 + bp * 0.3, response * 2.0)
                       : linearInterpolate(notch * 0.7 + bp * 0.3, hp, (response - 0.5) * 2.0);
        }

        // Diode (mode 0) vs Transistor Ladder (mode 1)
        const double fbScale = (mode == 0) ? (res * 3.6) : (res * 3.92);
        const double u = driven - std::tanh(st.s[3] * fbScale);
        double sig = u;
        for (int p = 0; p < 4; ++p) {
            const double stageG = (mode == 0 && p == 0) ? std::min(0.95, G * 1.45) : G;
            st.s[static_cast<size_t>(p)] = quietVal(st.s[static_cast<size_t>(p)] + stageG * (sig - st.s[static_cast<size_t>(p)]));
            sig = (mode == 0) ? std::tanh(st.s[static_cast<size_t>(p)] * 1.15) : st.s[static_cast<size_t>(p)];
        }
        return sig * (1.0 + res * 0.6);
    }

    std::array<ChannelState, 2> m_ch{};
    std::array<Oversampler2x, 2> m_os{};
    double m_ledDecay;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// DJ FILTER - Stereo Bipolar LP/HP Performance Filter with Tilt
// ---------------------------------------------------------------------------
class DjFilterModule : public CoreModuleBase {
public:
    DjFilterModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("dj-filter"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double sweepKnob = clampVal(param(QStringLiteral("sweep")), -1.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const double tiltKnob = clampVal(param(QStringLiteral("tilt")), -1.0, 1.0);
        const double lpAmt = clampVal(param(QStringLiteral("lpAmount")), -1.0, 1.0);
        const double hpAmt = clampVal(param(QStringLiteral("hpAmount")), -1.0, 1.0);
        const bool limited = param(QStringLiteral("limit")) >= 0.5;
        const int tiltRoute = static_cast<int>(clampVal(std::round(param(QStringLiteral("tiltRoute"))), 0.0, 2.0));
        const bool bias5V = param(QStringLiteral("offset")) >= 0.5;
        const bool bypassed = param(QStringLiteral("bypass")) >= 0.5;

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *masterCv = m_inputs[QStringLiteral("masterCV")].data();
        const float *lpCv = m_inputs[QStringLiteral("lpCV")].data();
        const float *hpCv = m_inputs[QStringLiteral("hpCV")].data();
        const float *tiltCv = m_inputs[QStringLiteral("tiltCV")].data();
        const float *resCv = m_inputs[QStringLiteral("resCV")].data();

        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double overPeak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double xL = finiteOr(inL[i]);
            const double xR = finiteOr(inR[i]);

            if (bypassed) {
                outL[i] = static_cast<float>(xL);
                outR[i] = static_cast<float>(xR);
                continue;
            }

            const double bias = bias5V ? 0.5 : 0.0;
            const double sw = clampVal(sweepKnob + finiteOr(masterCv[i]) / 5.0 - bias, -1.0, 1.0);
            const double tilt = clampVal(tiltKnob + finiteOr(tiltCv[i]) / 5.0, -1.0, 1.0);
            const double res = clampVal(resKnob + finiteOr(resCv[i]) / 10.0, 0.0, 0.95);
            const double k = 2.0 - 1.85 * res;

            const double lpMin = limited ? 60.0 : 20.0;
            const double hpMax = limited ? 10000.0 : 18000.0;

            const double lpBase = sw < 0.0 ? (1.0 + sw) : 1.0;
            const double hpBase = sw > 0.0 ? sw : 0.0;

            const double tiltLp = (tiltRoute != 2) ? tilt * 0.25 : 0.0;
            const double tiltHp = (tiltRoute != 0) ? tilt * 0.25 : 0.0;

            const double lpHz[2] = {
                expMap(clampVal(lpBase + (finiteOr(lpCv[i]) / 5.0) * lpAmt - tiltLp, 0.0, 1.0), lpMin, 20000.0),
                expMap(clampVal(lpBase + (finiteOr(lpCv[i]) / 5.0) * lpAmt + tiltLp, 0.0, 1.0), lpMin, 20000.0)
            };
            const double hpHz[2] = {
                expMap(clampVal(hpBase + (finiteOr(hpCv[i]) / 5.0) * hpAmt - tiltHp, 0.0, 1.0), 18.0, hpMax),
                expMap(clampVal(hpBase + (finiteOr(hpCv[i]) / 5.0) * hpAmt + tiltHp, 0.0, 1.0), 18.0, hpMax)
            };

            const double inCh[2] = {xL, xR};
            double yCh[2] = {0.0, 0.0};
            for (int ch = 0; ch < 2; ++ch) {
                // Cascade 12dB SVF LP -> 12dB SVF HP
                const double gLp = std::tan(kPi * clampVal(lpHz[ch] / sr, 0.0002, 0.45));
                const double a1L = 1.0 / (1.0 + gLp * (gLp + k));
                const double v3L = inCh[ch] - m_lpIc2[ch];
                const double v1L = a1L * m_lpIc1[ch] + gLp * a1L * v3L;
                const double v2L = m_lpIc2[ch] + gLp * a1L * m_lpIc1[ch] + gLp * gLp * a1L * v3L;
                m_lpIc1[ch] = quietVal(2.0 * v1L - m_lpIc1[ch]);
                m_lpIc2[ch] = quietVal(2.0 * v2L - m_lpIc2[ch]);

                const double gHp = std::tan(kPi * clampVal(hpHz[ch] / sr, 0.0002, 0.45));
                const double a1H = 1.0 / (1.0 + gHp * (gHp + k));
                const double v3H = v2L - m_hpIc2[ch];
                const double v1H = a1H * m_hpIc1[ch] + gHp * a1H * v3H;
                const double v2H = m_hpIc2[ch] + gHp * a1H * m_hpIc1[ch] + gHp * gHp * a1H * v3H;
                m_hpIc1[ch] = quietVal(2.0 * v1H - m_hpIc1[ch]);
                m_hpIc2[ch] = quietVal(2.0 * v2H - m_hpIc2[ch]);
                const double hp = v2L - k * v1H - v2H;

                overPeak = std::max(overPeak, std::abs(hp));
                yCh[ch] = softLimitVoltage(hp, 10.0);
            }
            outL[i] = static_cast<float>(yCh[0]);
            outR[i] = static_cast<float>(yCh[1]);
        }

        m_leds[QStringLiteral("active")] = bypassed ? 0.0 : 1.0;
        m_leds[QStringLiteral("over")] =
            clampVal(std::max(overPeak > 5.5 ? (overPeak - 5.5) / 4.5 : 0.0,
                              m_leds[QStringLiteral("over")] * m_ledDecay),
                     0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_lpIc1.fill(0.0);
        m_lpIc2.fill(0.0);
        m_hpIc1.fill(0.0);
        m_hpIc2.fill(0.0);
    }

private:
    std::array<double, 2> m_lpIc1{};
    std::array<double, 2> m_lpIc2{};
    std::array<double, 2> m_hpIc1{};
    std::array<double, 2> m_hpIc2{};
    double m_ledDecay;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// LPG - Vactrol Low Pass Gate (Both / LP / VCA + Strike Ping)
// ---------------------------------------------------------------------------
class LpgModule : public CoreModuleBase {
public:
    LpgModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("lpg"), ui, false, sr, bs) {}

    void process() override {
        const double levelKnob = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double toneKnob = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *audio = m_inputs[QStringLiteral("audio")].data();
        const float *cv = m_inputs[QStringLiteral("cv")].data();
        const float *strike = m_inputs[QStringLiteral("strike")].data();
        const float *dampCv = m_inputs[QStringLiteral("dampCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double attackCoeff = 1.0 - std::exp(-1.0 / (0.0025 * sr));
        const double pingDecay = std::exp(-1.0 / (0.014 * sr));

        for (int i = 0; i < m_blockSize; ++i) {
            const bool sHigh = std::isfinite(strike[i]) && strike[i] >= 1.0f;
            if (sHigh && !m_lastStrike)
                m_ping = 1.0;
            m_lastStrike = sHigh;

            m_ping *= pingDecay;
            if (m_ping < 1e-6)
                m_ping = 0.0;

            const double damp = clampVal(dampKnob + finiteOr(dampCv[i]) / 5.0, 0.0, 1.0);
            const double decaySec = expMap(1.0 - damp, 0.035, 1.6);
            // Non-linear vactrol tail: slows down as it gets dimmer
            const double effDecay = decaySec * (0.4 + 1.4 * (1.0 - m_vactrol));
            const double relCoeff = 1.0 - std::exp(-1.0 / (effDecay * sr));

            const double target = clampVal(levelKnob + finiteOr(cv[i]) / 8.0 + m_ping, 0.0, 1.0);
            m_vactrol += (target - m_vactrol) * (target > m_vactrol ? attackCoeff : relCoeff);
            m_vactrol = quietVal(clampVal(m_vactrol, 0.0, 1.0));

            const double x = finiteOr(audio[i]);
            const double maxHz = expMap(toneKnob, 1200.0, 16000.0);
            const double cutoffHz = expMap(m_vactrol, 28.0, maxHz);
            const double g = std::tan(kPi * clampVal(cutoffHz / sr, 0.0002, 0.45));
            const double k = 2.0 - 1.75 * resKnob;
            const double a1 = 1.0 / (1.0 + g * (g + k));
            const double v3 = x - m_ic2;
            const double v1 = a1 * m_ic1 + g * a1 * v3;
            const double v2 = m_ic2 + g * a1 * m_ic1 + g * g * a1 * v3;
            m_ic1 = quietVal(2.0 * v1 - m_ic1);
            m_ic2 = quietVal(2.0 * v2 - m_ic2);

            double y = 0.0;
            if (mode == 0) // LP only
                y = v2;
            else if (mode == 2) // VCA only
                y = x * m_vactrol;
            else // Both (classic Buchla 292)
                y = v2 * (0.15 + 0.85 * m_vactrol);

            out[i] = static_cast<float>(softLimitVoltage(y, 5.0));
        }

        m_leds[QStringLiteral("open")] = clampVal(m_vactrol, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_vactrol = 0.0;
        m_ping = 0.0;
        m_ic1 = 0.0;
        m_ic2 = 0.0;
        m_lastStrike = false;
    }

private:
    double m_vactrol = 0.0;
    double m_ping = 0.0;
    double m_ic1 = 0.0;
    double m_ic2 = 0.0;
    bool m_lastStrike = false;
};

// ---------------------------------------------------------------------------
// FORMANT - Stereo 3-Band Parallel Vowel Formant Filter
// ---------------------------------------------------------------------------
class FormantModule : public CoreModuleBase {
public:
    FormantModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("formant"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        // 5 cardinal vowels: A, E, I, O, U (F1, F2, F3 in Hz)
        static const double kVowels[5][3] = {
            {730.0, 1090.0, 2440.0}, // A
            {530.0, 1840.0, 2480.0}, // E
            {270.0, 2290.0, 3010.0}, // I
            {570.0, 840.0, 2410.0},  // O
            {300.0, 870.0, 2240.0},  // U
        };
        static const double kGains[3] = {1.0, 0.65, 0.35};

        const double vowelKnob = clampVal(param(QStringLiteral("vowel")), 0.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const double shiftKnob = clampVal(param(QStringLiteral("shift")), 0.0, 1.0);
        const double drive = 1.0 + clampVal(param(QStringLiteral("drive")), 0.0, 1.0) * 3.5;
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const bool studioOs = param(QStringLiteral("quality")) >= 0.5;

        const float *inL = m_inputs[QStringLiteral("audio")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *vowelCv = m_inputs[QStringLiteral("vowelCV")].data();
        const float *shiftCv = m_inputs[QStringLiteral("shiftCV")].data();
        const float *resCv = m_inputs[QStringLiteral("resCV")].data();
        float *outL = m_outputs[QStringLiteral("out")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double effSr = static_cast<double>(m_sampleRate) * (studioOs ? 2.0 : 1.0);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double vNorm = clampVal(vowelKnob + finiteOr(vowelCv[i]) * 0.1, 0.0, 1.0) * 4.0;
            const int v0 = std::min(3, static_cast<int>(std::floor(vNorm)));
            const double vf = vNorm - v0;
            const double shiftMult = std::pow(2.0, (clampVal(shiftKnob + finiteOr(shiftCv[i]) * 0.1, 0.0, 1.0) - 0.5) * 2.0);
            const double res = clampVal(resKnob + finiteOr(resCv[i]) * 0.1, 0.0, 1.0);
            const double q = 2.0 + res * 16.0;
            const double k = 1.0 / q;

            double gBand[3];
            for (int b = 0; b < 3; ++b) {
                const double f = linearInterpolate(kVowels[v0][b], kVowels[v0 + 1][b], vf) * shiftMult;
                gBand[b] = std::tan(kPi * clampVal(f / effSr, 0.0005, 0.44));
            }

            const double xCh[2] = {finiteOr(inL[i]), finiteOr(inR[i])};
            double yCh[2] = {0.0, 0.0};

            for (int ch = 0; ch < 2; ++ch) {
                auto stepBank = [&](double sample) {
                    const double sat = std::tanh((sample / 5.0) * drive) * 5.0;
                    double sum = 0.0;
                    for (int b = 0; b < 3; ++b) {
                        const double g = gBand[b];
                        const double a1 = 1.0 / (1.0 + g * (g + k));
                        const double v3 = sat - m_ic2[ch][b];
                        const double v1 = a1 * m_ic1[ch][b] + g * a1 * v3;
                        const double v2 = m_ic2[ch][b] + g * a1 * m_ic1[ch][b] + g * g * a1 * v3;
                        m_ic1[ch][b] = quietVal(2.0 * v1 - m_ic1[ch][b]);
                        m_ic2[ch][b] = quietVal(2.0 * v2 - m_ic2[ch][b]);
                        sum += v1 * kGains[b];
                    }
                    return sum;
                };

                double wet = 0.0;
                if (studioOs) {
                    const double even = m_os[ch].up(xCh[ch]);
                    const double odd = m_os[ch].odd;
                    wet = m_os[ch].down(stepBank(even), stepBank(odd));
                } else {
                    wet = stepBank(xCh[ch]);
                }
                yCh[ch] = softLimitVoltage(linearInterpolate(xCh[ch], wet, mix), 5.0);
            }

            outL[i] = static_cast<float>(yCh[0]);
            outR[i] = static_cast<float>(yCh[1]);
            peak = std::max(peak, std::max(std::abs(yCh[0]), std::abs(yCh[1])));
        }

        m_leds[QStringLiteral("level")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("level")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (int c = 0; c < 2; ++c) {
            m_ic1[c].fill(0.0);
            m_ic2[c].fill(0.0);
            m_os[c].reset();
        }
    }

private:
    std::array<std::array<double, 3>, 2> m_ic1{};
    std::array<std::array<double, 3>, 2> m_ic2{};
    std::array<Oversampler2x, 2> m_os{};
    double m_ledDecay;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// RESBANK - Polyphonic Modal / Sympathetic / Inharmonic Resonator Bank
// ---------------------------------------------------------------------------
class ResbankModule : public CoreModuleBase {
public:
    static constexpr int kMaxVoices = 4;
    static constexpr int kModes = 12;

    ResbankModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("resbank"), ui, false, sr, bs),
          m_rng(7711) {
        for (auto &v : m_voices)
            v.pitchHz = 220.0;
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("audio"))
            m_audioConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("audio"))
            m_audioConnected = false;
    }

    void process() override {
        const double freqKnob = clampVal(param(QStringLiteral("frequency")), 0.0, 1.0);
        const double freqAmt = clampVal(param(QStringLiteral("frequencyAmt")), -1.0, 1.0);
        const double structKnob = clampVal(param(QStringLiteral("structure")), 0.0, 1.0);
        const double structAmt = clampVal(param(QStringLiteral("structureAmt")), -1.0, 1.0);
        const double brightKnob = clampVal(param(QStringLiteral("brightness")), 0.0, 1.0);
        const double brightAmt = clampVal(param(QStringLiteral("brightnessAmt")), -1.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damping")), 0.0, 1.0);
        const double dampAmt = clampVal(param(QStringLiteral("dampingAmt")), -1.0, 1.0);
        const double posKnob = clampVal(param(QStringLiteral("position")), 0.0, 1.0);
        const double posAmt = clampVal(param(QStringLiteral("positionAmt")), -1.0, 1.0);
        const int model = static_cast<int>(clampVal(std::round(param(QStringLiteral("model"))), 0.0, 2.0));
        const int polySetting = static_cast<int>(clampVal(std::round(param(QStringLiteral("polyphony"))), 0.0, 2.0));
        const int polyVoices = (polySetting == 0) ? 1 : (polySetting == 1 ? 2 : 4);

        const float *vOct = m_inputs[QStringLiteral("vOct")].data();
        const float *freqCv = m_inputs[QStringLiteral("frequencyCv")].data();
        const float *structCv = m_inputs[QStringLiteral("structureCv")].data();
        const float *brightCv = m_inputs[QStringLiteral("brightnessCv")].data();
        const float *dampCv = m_inputs[QStringLiteral("dampingCv")].data();
        const float *posCv = m_inputs[QStringLiteral("positionCv")].data();
        const float *strum = m_inputs[QStringLiteral("strum")].data();
        const float *audioIn = m_inputs[QStringLiteral("audio")].data();

        float *outMix = m_outputs[QStringLiteral("mix")].data();
        float *outOdd = m_outputs[QStringLiteral("odd")].data();
        float *outEven = m_outputs[QStringLiteral("even")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double baseHz = expMap(freqKnob, 32.7, 1046.5);
        const double structure = clampVal(structKnob + finiteOr(structCv[0]) * 0.1 * structAmt, 0.0, 1.0);
        const double brightness = clampVal(brightKnob + finiteOr(brightCv[0]) * 0.1 * brightAmt, 0.0, 1.0);
        const double damping = clampVal(dampKnob + finiteOr(dampCv[0]) * 0.1 * dampAmt, 0.0, 1.0);
        const double position = clampVal(posKnob + finiteOr(posCv[0]) * 0.1 * posAmt, 0.02, 0.98);

        // Precompute per-voice modal filter coefficients for the block
        const double stiffness = (model == 0) ? (structure * structure * 0.06)
                                              : (model == 1 ? structure * 0.01 : 0.04 + structure * 0.25);
        const double baseDecay = expMap(damping, 0.06, 4.5);

        for (int v = 0; v < polyVoices; ++v) {
            Voice &vc = m_voices[static_cast<size_t>(v)];
            if (polyVoices == 1) {
                const double p = clampVal(finiteOr(vOct[0]) + finiteOr(freqCv[0]) * freqAmt, -5.0, 5.0);
                vc.pitchHz = clampVal(baseHz * std::pow(2.0, p), 25.0, sr * 0.25);
            }
            for (int m = 0; m < kModes; ++m) {
                const double n = static_cast<double>(m + 1);
                double ratio = n * std::sqrt(1.0 + stiffness * n * n);
                if (model == 1) {
                    // Sympathetic chord strings (root, fifth, octave, major third)
                    static const double kChord[4] = {1.0, 1.5, 2.0, 1.25};
                    ratio = kChord[m % 4] * (1.0 + (m / 4));
                }
                const double modeHz = clampVal(vc.pitchHz * ratio, 20.0, sr * 0.44);
                const double modeDecay = baseDecay / std::pow(n, 1.4 - brightness * 1.05);
                const double r = std::exp(-1.0 / std::max(2.0, modeDecay * sr));
                const double w = kTwoPi * modeHz / sr;
                vc.a1[static_cast<size_t>(m)] = 2.0 * r * std::cos(w);
                vc.a2[static_cast<size_t>(m)] = -(r * r);
                const double posAmp = std::sin(kPi * n * position);
                const double hiTilt = std::pow(0.45 + brightness * 0.55, m * 0.45);
                vc.gain[static_cast<size_t>(m)] = posAmp * hiTilt * (1.0 - r) * 1.4;
            }
        }

        for (int i = 0; i < m_blockSize; ++i) {
            const bool sHigh = std::isfinite(strum[i]) && strum[i] >= 1.0f;
            if (sHigh && !m_lastStrum) {
                m_activeVoice = (m_activeVoice + 1) % polyVoices;
                const double p = clampVal(finiteOr(vOct[i]) + finiteOr(freqCv[i]) * freqAmt, -5.0, 5.0);
                m_voices[static_cast<size_t>(m_activeVoice)].pitchHz =
                    clampVal(baseHz * std::pow(2.0, p), 25.0, sr * 0.25);
                m_voices[static_cast<size_t>(m_activeVoice)].malletLeft = std::max(12, static_cast<int>(sr * 0.004));
            }
            m_lastStrum = sHigh;

            const double ext = m_audioConnected ? (finiteOr(audioIn[i]) * 0.5) : 0.0;
            double sumOdd = 0.0;
            double sumEven = 0.0;

            for (int v = 0; v < polyVoices; ++v) {
                Voice &vc = m_voices[static_cast<size_t>(v)];
                double exc = (v == m_activeVoice) ? ext : 0.0;
                if (vc.malletLeft > 0) {
                    exc += m_rng.nextBipolar() * 2.5 * (static_cast<double>(vc.malletLeft) / std::max(1.0, sr * 0.004));
                    --vc.malletLeft;
                }
                double vSum = 0.0;
                for (int m = 0; m < kModes; ++m) {
                    const size_t idx = static_cast<size_t>(m);
                    const double y = exc * vc.gain[idx] + vc.a1[idx] * vc.y1[idx] + vc.a2[idx] * vc.y2[idx];
                    vc.y2[idx] = vc.y1[idx];
                    vc.y1[idx] = quietVal(y);
                    vSum += y;
                }
                if (v % 2 == 0)
                    sumOdd += vSum;
                else
                    sumEven += vSum;
            }

            if (polyVoices == 1)
                sumEven = sumOdd * 0.85;

            const double oddV = softLimitVoltage(sumOdd * 4.5, 5.0);
            const double evenV = softLimitVoltage(sumEven * 4.5, 5.0);
            outOdd[i] = static_cast<float>(oddV);
            outEven[i] = static_cast<float>(evenV);
            outMix[i] = static_cast<float>(softLimitVoltage((oddV + evenV) * 0.65, 5.0));
        }

        m_leds[QStringLiteral("model")] = static_cast<double>(model) / 2.0;
        m_leds[QStringLiteral("voice")] = static_cast<double>(m_activeVoice + 1) / static_cast<double>(polyVoices);
    }

    void reset() override {
        resetBaseBuffers();
        for (auto &v : m_voices) {
            v.y1.fill(0.0);
            v.y2.fill(0.0);
            v.malletLeft = 0;
        }
        m_activeVoice = 0;
        m_lastStrum = false;
    }

private:
    struct Voice {
        double pitchHz = 220.0;
        int malletLeft = 0;
        std::array<double, kModes> a1{};
        std::array<double, kModes> a2{};
        std::array<double, kModes> gain{};
        std::array<double, kModes> y1{};
        std::array<double, kModes> y2{};
    };

    std::array<Voice, kMaxVoices> m_voices{};
    Pcg32 m_rng;
    int m_activeVoice = 0;
    bool m_lastStrum = false;
    bool m_audioConnected = false;
};

} // namespace

void appendFilterModules(QList<ModuleDefinition> &out) {
    // VCF
    {
        UiContract ui;
        ui.leds = {QStringLiteral("cutoff")};
        ui.knobs = {
            makeKnob(QStringLiteral("cutoff"), QStringLiteral("Freq"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("resonance"), QStringLiteral("Res"), 0.0, 1.0, 0.3),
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
        out.append(def);
    }

    // ANALOG VCF
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("cutoff"), QStringLiteral("Cutoff"), 0.0, 1.0, 0.55),
            makeKnob(QStringLiteral("resonance"), QStringLiteral("Res"), 0.0, 1.0, 0.3, 0.0, true),
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.2, 0.0, true),
            makeKnob(QStringLiteral("cvAmt"), QStringLiteral("CV Amt"), -1.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("response"), QStringLiteral("SEM"), 0.0, 1.0, 0.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Diode"), QStringLiteral("Ladder"), QStringLiteral("SEM")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cutoffCV"), QStringLiteral("Cut"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("resCV"), QStringLiteral("Res"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("driveCV"), QStringLiteral("Drv"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("analog-vcf");
        def.name = QStringLiteral("ANALOG VCF");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("filter");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<AnalogVcfModule>(ui, sr, bs); };
        out.append(def);
    }

    // DJ FILTER
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active"), QStringLiteral("over")};
        ui.knobs = {
            makeKnob(QStringLiteral("sweep"), QStringLiteral("Sweep"), -1.0, 1.0, 0.0),
            makeKnob(QStringLiteral("resonance"), QStringLiteral("Res"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("tilt"), QStringLiteral("Tilt"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("lpAmount"), QStringLiteral("LP CV"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("hpAmount"), QStringLiteral("HP CV"), -1.0, 1.0, 0.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("limit"), QStringLiteral("Range"), 1.0, {0.0, 1.0},
                       {QStringLiteral("Full"), QStringLiteral("Limit")}),
            makeSwitch(QStringLiteral("tiltRoute"), QStringLiteral("Tilt"), 1.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("LP"), QStringLiteral("Both"), QStringLiteral("HP")}),
            makeSwitch(QStringLiteral("offset"), QStringLiteral("Bias"), 0.0, {0.0, 1.0},
                       {QStringLiteral("CV"), QStringLiteral("+5V")}),
        };
        ui.buttons = {
            makeButton(QStringLiteral("bypass"), QStringLiteral("Byp"), 0.0, true, false),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("L"), SignalType::Audio, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("R"), SignalType::Audio, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("masterCV"), QStringLiteral("Mstr"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("lpCV"), QStringLiteral("LP"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("hpCV"), QStringLiteral("HP"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("tiltCV"), QStringLiteral("Tilt"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("resCV"), QStringLiteral("Res"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -10.0, 10.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("dj-filter");
        def.name = QStringLiteral("DJ FILTER");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("filter");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<DjFilterModule>(ui, sr, bs); };
        out.append(def);
    }

    // LPG
    {
        UiContract ui;
        ui.leds = {QStringLiteral("open")};
        ui.knobs = {
            makeKnob(QStringLiteral("level"), QStringLiteral("Level"), 0.0, 1.0, 0.0),
            makeKnob(QStringLiteral("damp"), QStringLiteral("Damp"), 0.0, 1.0, 0.35),
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), 0.0, 1.0, 0.65),
            makeKnob(QStringLiteral("resonance"), QStringLiteral("Res"), 0.0, 1.0, 0.0),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("mode"), QStringLiteral("Mode"), 1.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("LP"), QStringLiteral("Both"), QStringLiteral("VCA")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cv"), QStringLiteral("CV"), SignalType::Cv, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("strike"), QStringLiteral("Strk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("dampCV"), QStringLiteral("Damp"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("lpg");
        def.name = QStringLiteral("LPG");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("filter");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<LpgModule>(ui, sr, bs); };
        out.append(def);
    }

    // FORMANT
    {
        UiContract ui;
        ui.leds = {QStringLiteral("level")};
        ui.knobs = {
            makeKnob(QStringLiteral("vowel"), QStringLiteral("Vowel"), 0.0, 1.0, 0.25, 0.0, true),
            makeKnob(QStringLiteral("resonance"), QStringLiteral("Res"), 0.0, 1.0, 0.55, 0.0, true),
            makeKnob(QStringLiteral("shift"), QStringLiteral("Shift"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.25, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("quality"), QStringLiteral("Studio"), 0.0, {0.0, 1.0}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("vowelCV"), QStringLiteral("Vwl"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("shiftCV"), QStringLiteral("Shft"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("resCV"), QStringLiteral("Res"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("formant");
        def.name = QStringLiteral("FORMANT");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("filter");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<FormantModule>(ui, sr, bs); };
        out.append(def);
    }

    // RESBANK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("model"), QStringLiteral("voice")};
        ui.knobs = {
            makeKnob(QStringLiteral("frequency"), QStringLiteral("Freq"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("frequencyAmt"), QStringLiteral("FM"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("structure"), QStringLiteral("Strct"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("structureAmt"), QStringLiteral("S CV"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("brightness"), QStringLiteral("Brght"), 0.0, 1.0, 0.6, 0.0, true),
            makeKnob(QStringLiteral("brightnessAmt"), QStringLiteral("B CV"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("damping"), QStringLiteral("Damp"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("dampingAmt"), QStringLiteral("D CV"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("position"), QStringLiteral("Pos"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("positionAmt"), QStringLiteral("P CV"), -1.0, 1.0, 0.0, 0.0, true),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("model"), QStringLiteral("Model"), 0.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("Modal"), QStringLiteral("Symp"), QStringLiteral("Inhrm")}),
            makeModeButton(QStringLiteral("polyphony"), QStringLiteral("Poly"), 0.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("1V"), QStringLiteral("2V"), QStringLiteral("4V")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("vOct"), QStringLiteral("V/Oct"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("frequencyCv"), QStringLiteral("Freq"), SignalType::Cv, true, -5.0, 5.0, 1.0 / 12.0),
            makePort(QStringLiteral("structureCv"), QStringLiteral("Strct"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("brightnessCv"), QStringLiteral("Brght"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("dampingCv"), QStringLiteral("Damp"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("positionCv"), QStringLiteral("Pos"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("strum"), QStringLiteral("Strum"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("mix"), QStringLiteral("Mix"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("odd"), QStringLiteral("Odd"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("even"), QStringLiteral("Even"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("resbank");
        def.name = QStringLiteral("RESBANK");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("filter");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ResbankModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
