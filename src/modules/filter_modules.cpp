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
          m_cutoffSlew(sr, 2.0),
          m_pCutoff(bindParam(QStringLiteral("cutoff"))),
          m_pRes(bindParam(QStringLiteral("resonance"))),
          m_inAudio(bindInput(QStringLiteral("audio"))),
          m_inCutoffCv(bindInput(QStringLiteral("cutoffCV"))),
          m_inResCv(bindInput(QStringLiteral("resCV"))),
          m_outLpf(bindOutput(QStringLiteral("lpf"))),
          m_outBpf(bindOutput(QStringLiteral("bpf"))),
          m_outHpf(bindOutput(QStringLiteral("hpf"))),
          m_ledCutoff(bindLed(QStringLiteral("cutoff"))) {}

    void process() override {
        const double cutoffKnob = clampVal(*m_pCutoff, 0.0, 1.0);
        const double cutoffHz = 20.0 * fastExp2(cutoffKnob * 9.965784284662087);
        const double baseRes = clampVal(*m_pRes, 0.0, 1.0);

        const float *audioIn = m_inAudio;
        const float *cutoffCV = m_inCutoffCv;
        const float *resCV = m_inResCv;
        float *lpf = m_outLpf;
        float *bpf = m_outBpf;
        float *hpf = m_outHpf;
        const double invSr = 1.0 / static_cast<double>(m_sampleRate);

        for (int i = 0; i < m_blockSize; ++i) {
            const double cvMod = clampVal(finiteOr(cutoffCV[i]), 0.0, 5.0) * 0.2;
            const double modulatedHz = (cvMod > 0.0) ? (cutoffHz * fastExp2(2.0 * cvMod)) : cutoffHz;
            const double res = clampVal(baseRes + finiteOr(resCV[i]) * 0.1, 0.0, 1.1);
            const double k = res * 4.0;

            const double cutoffSmooth = m_cutoffSlew.process(modulatedHz);
            const double fc = clampVal(cutoffSmooth * invSr, 0.0001, 0.45);
            if (std::abs(fc - m_lastFc) > 1e-7) {
                const double g = fastTanPi(fc);
                m_cachedG = g / (1.0 + g);
                m_lastFc = fc;
            }
            const double G = m_cachedG;

            const double compensation = 1.0 + k * 0.5;
            double input = (finiteOr(audioIn[i]) * 0.2) * compensation;
            if (res >= 0.98 && !m_selfOscSeeded) {
                input += 1e-9;
                m_selfOscSeeded = true;
            } else if (res < 0.9) {
                m_selfOscSeeded = false;
            }

            const double feedback = std::isfinite(m_delay[3]) ? m_delay[3] : 0.0;
            const double u = input - fastTanh(feedback * k);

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

        *m_ledCutoff = cutoffKnob;
    }

    void reset() override {
        resetBaseBuffers();
        m_stage.fill(0.0);
        m_delay.fill(0.0);
        m_cutoffSlew.reset(0.0);
        m_selfOscSeeded = false;
        m_lastFc = -1.0;
    }

private:
    std::array<double, 4> m_stage{};
    std::array<double, 4> m_delay{};
    SlewFilter m_cutoffSlew;
    bool m_selfOscSeeded = false;
    double m_lastFc = -1.0;
    double m_cachedG = 0.0;
    const double *m_pCutoff = nullptr;
    const double *m_pRes = nullptr;
    const float *m_inAudio = nullptr;
    const float *m_inCutoffCv = nullptr;
    const float *m_inResCv = nullptr;
    float *m_outLpf = nullptr;
    float *m_outBpf = nullptr;
    float *m_outHpf = nullptr;
    double *m_ledCutoff = nullptr;
};

// ---------------------------------------------------------------------------
// ANALOG VCF - Stereo 4x Oversampled ZDF Newton Diode / Ladder / SEM Filter
// ---------------------------------------------------------------------------
class AnalogVcfModule : public CoreModuleBase {
public:
    static constexpr double kDiodeBias = 0.24;
    static constexpr double kDiodeZero = 0.23337295770778074;  // 0.24 / sqrt(1 + 0.24^2)
    static constexpr double kDiodeScale = 1.0876424476707958;  // (1 + 0.24^2)^1.5
    static constexpr double kLog2Of1000 = 9.965784284662087;
    static constexpr double kLn2OverLn1000 = 0.10034333188799373; // ln(2) / ln(1000)

    AnalogVcfModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("analog-vcf"), ui, false, sr, bs),
          m_factor(sr >= 88200 ? 2 : 4),
          m_wideband(sr >= 88200),
          m_dcTracking(1.0 - std::exp(-kTwoPi * 10.0 / sr)),
          m_inputTracking(1.0 - std::exp(-kTwoPi * 19000.0 / (sr * m_factor))),
          m_fadeStep(1.0 / std::max(1.0, std::round(0.002 * sr))),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))),
          m_slewCutoff(sr, 3.0),
          m_slewRes(sr, 3.0),
          m_slewDrive(sr, 3.0),
          m_slewCvAmt(sr, 3.0),
          m_slewResp(sr, 3.0),
          m_pCutoff(bindParam(QStringLiteral("cutoff"))),
          m_pRes(bindParam(QStringLiteral("resonance"))),
          m_pDrive(bindParam(QStringLiteral("drive"))),
          m_pCvAmt(bindParam(QStringLiteral("cvAmt"))),
          m_pResp(bindParam(QStringLiteral("response"))),
          m_pMode(bindParam(QStringLiteral("mode"))),
          m_inL(bindInput(QStringLiteral("inL"))),
          m_inR(bindInput(QStringLiteral("inR"))),
          m_inCutCv(bindInput(QStringLiteral("cutoffCV"))),
          m_inResCv(bindInput(QStringLiteral("resCV"))),
          m_inDrvCv(bindInput(QStringLiteral("driveCV"))),
          m_outL(bindOutput(QStringLiteral("outL"))),
          m_outR(bindOutput(QStringLiteral("outR"))),
          m_ledActive(bindLed(QStringLiteral("active"))) {
        const double k = std::tan(kPi * std::min(24000.0, 0.25 * sr) / sr);
        const double norm = 1.0 / (1.0 + std::sqrt(2.0) * k + k * k);
        m_wbB0 = k * k * norm;
        m_wbA1 = 2.0 * (k * k - 1.0) * norm;
        m_wbA2 = (1.0 - std::sqrt(2.0) * k + k * k) * norm;
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR")) {
            m_inRConnected = true;
            m_copyLeftToRight = true;
        }
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double cutoffKnob = clampVal(*m_pCutoff, 0.0, 1.0);
        const double resKnob = clampVal(*m_pRes, 0.0, 1.0);
        const double driveKnob = clampVal(*m_pDrive, 0.0, 1.0);
        const double cvAmtKnob = clampVal(*m_pCvAmt, -1.0, 1.0);
        const double respKnob = clampVal(*m_pResp, 0.0, 1.0);
        const int targetMode = static_cast<int>(clampVal(std::round(*m_pMode), 0.0, 2.0));

        if (m_first) {
            m_slewCutoff.reset(cutoffKnob);
            m_slewRes.reset(resKnob);
            m_slewDrive.reset(driveKnob);
            m_slewCvAmt.reset(cvAmtKnob);
            m_slewResp.reset(respKnob);
            m_currentMode = targetMode;
            m_fade = 1.0;
            m_first = false;
        }
        if (m_copyLeftToRight) {
            m_ch[1].copyFrom(m_ch[0]);
            m_copyLeftToRight = false;
        }

        const float *inL = m_inL;
        const float *inR = m_inRConnected ? m_inR : inL;
        const float *cutCv = m_inCutCv;
        const float *resCv = m_inResCv;
        const float *drvCv = m_inDrvCv;
        float *outL = m_outL;
        float *outR = m_outR;

        const double sr = static_cast<double>(m_sampleRate);
        const double invOsSr = 1.0 / (sr * static_cast<double>(m_factor));
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            if (targetMode != m_currentMode) {
                m_fade = std::max(0.0, m_fade - m_fadeStep);
                if (m_fade <= 0.0) {
                    m_currentMode = targetMode;
                    m_ch[0].resetFilter();
                    m_ch[1].resetFilter();
                    m_lastCutNorm = -1e9;
                }
            } else if (m_fade < 1.0) {
                m_fade = std::min(1.0, m_fade + m_fadeStep);
            }

            const double sCut = m_slewCutoff.process(cutoffKnob);
            const double sRes = m_slewRes.process(resKnob);
            const double sDrv = m_slewDrive.process(driveKnob);
            const double sCvAmt = m_slewCvAmt.process(cvAmtKnob);
            const double sResp = m_slewResp.process(respKnob);

            const double cutNorm = sCut + clampVal(finiteOr(cutCv[i]), -5.0, 5.0) * sCvAmt * kLn2OverLn1000;
            if (std::abs(cutNorm - m_lastCutNorm) > 1e-7) {
                const double hz = clampVal(20.0 * fastExp2(cutNorm * kLog2Of1000), 10.0, sr * 0.45);
                const double g = fastTanPi(clampVal(hz * invOsSr, 0.00005, 0.45));
                m_cachedG = g;
                m_cachedPole = g / (1.0 + g);
                m_cachedDiodePole = (2.0 * g) / (1.0 + 2.0 * g);
                m_lastCutNorm = cutNorm;
            }
            const double g = m_cachedG;
            const double pole = m_cachedPole;
            const double firstPole = (m_currentMode == 0) ? m_cachedDiodePole : pole;

            const double res = clampVal(sRes + finiteOr(resCv[i]) * 0.2, 0.0, 1.0);
            const double drv = 1.0 + 4.0 * clampVal(sDrv + finiteOr(drvCv[i]) * 0.2, 0.0, 1.0);
            const double fbOrDenom = (m_currentMode == 2)
                                         ? (1.0 + g * (g + (1.8 - 1.68 * res)))
                                         : ((m_currentMode == 0 ? 4.1 : 4.4) * res);
            const double gain = 1.25 * (m_currentMode == 2 ? 1.0 : (1.0 + res)) / std::sqrt(drv);

            const double yL = processChannel(m_ch[0], finiteOr(inL[i]), m_currentMode, g, pole, firstPole,
                                             fbOrDenom, drv, gain, sResp) * m_fade;
            const double yR = m_inRConnected
                                  ? processChannel(m_ch[1], finiteOr(inR[i]), m_currentMode, g, pole, firstPole,
                                                   fbOrDenom, drv, gain, sResp) * m_fade
                                  : yL;

            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peak = std::max(peak, std::max(std::abs(yL), std::abs(yR)));
        }

        *m_ledActive = clampVal(std::max(peak * 0.2, (*m_ledActive) * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_ch[0].resetAll();
        m_ch[1].resetAll();
        m_first = true;
        m_fade = 1.0;
        m_copyLeftToRight = false;
    }

private:
    struct Channel {
        Oversampler2x outer;
        Oversampler2x inner;
        std::array<double, 4> state{};
        double inputLow = 0.0;
        double lastLow = 0.0;
        double band = 0.0;
        double low = 0.0;
        double dc = 0.0;
        double out1 = 0.0;
        double out2 = 0.0;

        void resetFilter() {
            state.fill(0.0);
            inputLow = lastLow = band = low = 0.0;
        }
        void resetAll() {
            resetFilter();
            dc = out1 = out2 = 0.0;
            outer.reset();
            inner.reset();
        }
        void copyFrom(const Channel &o) {
            outer.copyFrom(o.outer);
            inner.copyFrom(o.inner);
            state = o.state;
            inputLow = o.inputLow;
            lastLow = o.lastLow;
            band = o.band;
            low = o.low;
            dc = o.dc;
            out1 = o.out1;
            out2 = o.out2;
        }
    };

    static double stepLadder(Channel &ch, double input, double pole, double firstPole,
                             double feedback, bool diode) {
        double lo = input - 9.0;
        double hi = input + 9.0;
        double u = clampVal(input - feedback * ch.lastLow, lo, hi);
        std::array<double, 4> stages{};
        for (int pass = 0; pass <= 3; ++pass) {
            double x = u;
            double deriv = 1.0;
            for (int j = 0; j < 4; ++j) {
                const double p = (j == 0) ? firstPole : pole;
                const double arg = diode ? (x + kDiodeBias) : x;
                const double g = 1.0 / std::sqrt(1.0 + arg * arg);
                const double curved = diode ? ((arg * g - kDiodeZero) * kDiodeScale) : (arg * g);
                deriv *= p * g * g * g * (diode ? kDiodeScale : 1.0);
                x = ch.state[static_cast<size_t>(j)] + p * (curved - ch.state[static_cast<size_t>(j)]);
                stages[static_cast<size_t>(j)] = x;
            }
            const double res = u + feedback * x - input;
            if (std::abs(res) < 1e-6 || pass == 3)
                break;
            if (res > 0.0)
                hi = u;
            else
                lo = u;
            const double cand = u - res / (1.0 + feedback * deriv);
            u = (cand >= lo && cand <= hi) ? cand : (0.5 * (lo + hi));
        }
        for (int j = 0; j < 4; ++j)
            ch.state[static_cast<size_t>(j)] = quietVal(2.0 * stages[static_cast<size_t>(j)] - ch.state[static_cast<size_t>(j)]);
        ch.lastLow = quietVal(stages[3]);
        return ch.lastLow;
    }

    static double stepSem(Channel &ch, double input, double g, double denom, double response) {
        const double rhs = ch.band + g * (input - ch.low);
        double band = rhs / denom;
        double linRes = 0.0;
        const double curve = 0.55 * g;
        for (int step = 0; step < 2; ++step) {
            const double sq = band * band;
            const double base = 1.0 + sq;
            const double corr = (linRes * base + curve * sq * band) * base
                                / (denom * base * base + curve * sq * (3.0 + sq));
            band -= corr;
            if (std::abs(corr) < 1e-8)
                break;
            linRes = denom * band - rhs;
        }
        const double low = ch.low + g * band;
        const double prevBand = ch.band;
        ch.band = quietVal(2.0 * band - prevBand);
        ch.low = quietVal(2.0 * low - ch.low);
        if (response == 0.0)
            return low;
        const double high = (band - prevBand) / std::max(1e-9, g);
        if (response <= 0.75)
            return low + (high - low) * (response / 0.75);
        return high + (band - high) * ((response - 0.75) * 4.0);
    }

    double nonlinearSample(Channel &ch, double x, int mode, double g, double pole, double firstPole,
                           double fbOrDenom, double gain, double response) const {
        ch.inputLow = quietVal(ch.inputLow + m_inputTracking * (x - ch.inputLow));
        if (mode == 2)
            return std::tanh(stepSem(ch, std::tanh(ch.inputLow), g, fbOrDenom, response) * gain);
        return std::tanh(stepLadder(ch, ch.inputLow, pole, firstPole, fbOrDenom, mode == 0) * gain);
    }

    double processHalf(Channel &ch, double x, int mode, double g, double pole, double firstPole,
                       double fbOrDenom, double gain, double response) const {
        if (m_factor < 4)
            return nonlinearSample(ch, x, mode, g, pole, firstPole, fbOrDenom, gain, response);
        const double even = ch.inner.up(x);
        const double a = nonlinearSample(ch, even, mode, g, pole, firstPole, fbOrDenom, gain, response);
        const double b = nonlinearSample(ch, ch.inner.odd, mode, g, pole, firstPole, fbOrDenom, gain, response);
        return ch.inner.down(a, b);
    }

    double processChannel(Channel &ch, double volts, int mode, double g, double pole, double firstPole,
                          double fbOrDenom, double drive, double gain, double response) const {
        const double even = ch.outer.up((volts / 5.0) * drive);
        const double a = processHalf(ch, even, mode, g, pole, firstPole, fbOrDenom, gain, response);
        const double b = processHalf(ch, ch.outer.odd, mode, g, pole, firstPole, fbOrDenom, gain, response);
        double shaped = quietVal(4.0 * ch.outer.down(a, b));
        if (m_wideband) {
            const double low = m_wbB0 * shaped + ch.out1;
            ch.out1 = quietVal(2.0 * m_wbB0 * shaped - m_wbA1 * low + ch.out2);
            ch.out2 = quietVal(m_wbB0 * shaped - m_wbA2 * low);
            shaped = quietVal(low);
        }
        ch.dc = quietVal(ch.dc + m_dcTracking * (shaped - ch.dc));
        return clampVal(quietVal(shaped - ch.dc), -5.0, 5.0);
    }

    int m_factor;
    bool m_wideband;
    double m_dcTracking;
    double m_inputTracking;
    double m_fadeStep;
    double m_ledDecay;
    double m_wbB0 = 0.0, m_wbA1 = 0.0, m_wbA2 = 0.0;
    SlewFilter m_slewCutoff, m_slewRes, m_slewDrive, m_slewCvAmt, m_slewResp;
    std::array<Channel, 2> m_ch{};
    int m_currentMode = 0;
    double m_fade = 1.0;
    bool m_first = true;
    bool m_inRConnected = false;
    bool m_copyLeftToRight = false;
    double m_lastCutNorm = -1e9;
    double m_cachedG = 0.0;
    double m_cachedPole = 0.0;
    double m_cachedDiodePole = 0.0;
    const double *m_pCutoff = nullptr;
    const double *m_pRes = nullptr;
    const double *m_pDrive = nullptr;
    const double *m_pCvAmt = nullptr;
    const double *m_pResp = nullptr;
    const double *m_pMode = nullptr;
    const float *m_inL = nullptr;
    const float *m_inR = nullptr;
    const float *m_inCutCv = nullptr;
    const float *m_inResCv = nullptr;
    const float *m_inDrvCv = nullptr;
    float *m_outL = nullptr;
    float *m_outR = nullptr;
    double *m_ledActive = nullptr;
};

// ---------------------------------------------------------------------------
// DJ FILTER - Stereo Bipolar LP/HP Performance Filter with Exact Center Bypass
// ---------------------------------------------------------------------------
class DjFilterModule : public CoreModuleBase {
public:
    DjFilterModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("dj-filter"), ui, false, sr, bs),
          m_overHoldSamples(std::max(1, static_cast<int>(std::lround(0.15 * sr)))),
          m_bypassStep(1.0 / std::max(1.0, std::round(0.003 * sr))),
          m_slewSweep(sr, 2.0),
          m_slewRes(sr, 2.0),
          m_slewTilt(sr, 2.0),
          m_slewLpAmt(sr, 2.0),
          m_slewHpAmt(sr, 2.0) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR")) m_inRConnected = true;
        else if (port == QStringLiteral("lpCV")) m_lpCvConnected = true;
        else if (port == QStringLiteral("hpCV")) m_hpCvConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR")) m_inRConnected = false;
        else if (port == QStringLiteral("lpCV")) m_lpCvConnected = false;
        else if (port == QStringLiteral("hpCV")) m_hpCvConnected = false;
    }

    void process() override {
        const double sweepKnob = clampVal(param(QStringLiteral("sweep")), -1.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const double tiltKnob = clampVal(param(QStringLiteral("tilt")), -1.0, 1.0);
        const double lpAmtKnob = clampVal(param(QStringLiteral("lpAmount")), -1.0, 1.0);
        const double hpAmtKnob = clampVal(param(QStringLiteral("hpAmount")), -1.0, 1.0);
        const bool limited = param(QStringLiteral("limit")) >= 0.5;
        const int tiltRoute = static_cast<int>(clampVal(std::round(param(QStringLiteral("tiltRoute"))), 0.0, 2.0));
        const double bias = param(QStringLiteral("offset")) >= 0.5 ? 5.0 : 0.0;
        const bool bypassed = param(QStringLiteral("bypass")) >= 0.5;

        if (m_first) {
            m_slewSweep.reset(sweepKnob);
            m_slewRes.reset(resKnob);
            m_slewTilt.reset(tiltKnob);
            m_slewLpAmt.reset(lpAmtKnob);
            m_slewHpAmt.reset(hpAmtKnob);
            m_bypassMix = bypassed ? 1.0 : 0.0;
            m_first = false;
        }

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
        const double ceiling = std::min(18000.0, sr * 0.45);
        const double lpFloor = limited ? 220.0 : 20.0;
        const double hpCeil = limited ? 2000.0 : ceiling;
        static const double kSqrt1_2 = std::sqrt(0.5);

        for (int i = 0; i < m_blockSize; ++i) {
            const double dryL = clampVal(finiteOr(inL[i]), -10.0, 10.0);
            const double dryR = clampVal(finiteOr(inR[i]), -10.0, 10.0);
            if (std::abs(dryL) > 5.0 || std::abs(dryR) > 5.0)
                m_overHold = m_overHoldSamples;
            else if (m_overHold > 0)
                --m_overHold;

            const double targetByp = bypassed ? 1.0 : 0.0;
            if (m_bypassMix < targetByp)
                m_bypassMix = std::min(1.0, m_bypassMix + m_bypassStep);
            else if (m_bypassMix > targetByp)
                m_bypassMix = std::max(0.0, m_bypassMix - m_bypassStep);

            const double sSweep = m_slewSweep.process(sweepKnob);
            const double sRes = m_slewRes.process(resKnob);
            const double sTilt = m_slewTilt.process(tiltKnob);
            const double sLpAmt = m_slewLpAmt.process(lpAmtKnob);
            const double sHpAmt = m_slewHpAmt.process(hpAmtKnob);

            const double master = clampVal(sSweep + finiteOr(masterCv[i]) / 5.0, -1.0, 1.0);
            const double lpMod = m_lpCvConnected ? finiteOr(lpCv[i]) : bias;
            const double hpMod = m_hpCvConnected ? finiteOr(hpCv[i]) : bias;
            const double lpDepth = clampVal(std::max(0.0, -master) - sLpAmt * (lpMod / 5.0), 0.0, 1.0);
            const double hpDepth = clampVal(std::max(0.0, master) + sHpAmt * (hpMod / 5.0), 0.0, 1.0);
            const double tilt = clampVal(sTilt + finiteOr(tiltCv[i]) / 5.0, -1.0, 1.0);
            const double res = clampVal(sRes + finiteOr(resCv[i]) / 5.0, 0.0, 1.0);
            const double k = 1.0 / (kSqrt1_2 + (3.5 - kSqrt1_2) * res);

            const double baseLpHz = expMap(1.0 - lpDepth, lpFloor, ceiling);
            const double baseHpHz = expMap(hpDepth, 20.0, hpCeil);
            const double tiltLpMultL = (tiltRoute != 2) ? std::pow(2.0, tilt) : 1.0;
            const double tiltLpMultR = (tiltRoute != 2) ? std::pow(2.0, -tilt) : 1.0;
            const double tiltHpMultL = (tiltRoute != 0) ? std::pow(2.0, tilt) : 1.0;
            const double tiltHpMultR = (tiltRoute != 0) ? std::pow(2.0, -tilt) : 1.0;

            const double lpHz[2] = {
                clampVal(baseLpHz * tiltLpMultL, 20.0, ceiling),
                clampVal(baseLpHz * tiltLpMultR, 20.0, ceiling)
            };
            const double hpHz[2] = {
                clampVal(baseHpHz * tiltHpMultL, 20.0, ceiling),
                clampVal(baseHpHz * tiltHpMultR, 20.0, ceiling)
            };

            const double dry[2] = {dryL, dryR};
            double wet[2] = {dryL, dryR};
            for (int ch = 0; ch < 2; ++ch) {
                // LP stage with exact center-detent transparency
                double s1 = dry[ch];
                if (lpDepth < 1e-6) {
                    m_lpIc1[ch] = 0.0;
                    m_lpIc2[ch] = dry[ch];
                } else {
                    const double g = std::tan(kPi * clampVal(lpHz[ch] / sr, 0.0002, 0.45));
                    const double a1 = 1.0 / (1.0 + g * (g + k));
                    const double v3 = dry[ch] - m_lpIc2[ch];
                    const double v1 = a1 * m_lpIc1[ch] + g * a1 * v3;
                    const double v2 = m_lpIc2[ch] + g * a1 * m_lpIc1[ch] + g * g * a1 * v3;
                    m_lpIc1[ch] = quietVal(2.0 * v1 - m_lpIc1[ch]);
                    m_lpIc2[ch] = quietVal(2.0 * v2 - m_lpIc2[ch]);
                    s1 = dry[ch] + std::min(1.0, lpDepth * 16.0) * (v2 - dry[ch]);
                }

                // HP stage with exact center-detent transparency
                double s2 = s1;
                if (hpDepth < 1e-6) {
                    m_hpIc1[ch] = 0.0;
                    m_hpIc2[ch] = 0.0;
                } else {
                    const double g = std::tan(kPi * clampVal(hpHz[ch] / sr, 0.0002, 0.45));
                    const double a1 = 1.0 / (1.0 + g * (g + k));
                    const double v3 = s1 - m_hpIc2[ch];
                    const double v1 = a1 * m_hpIc1[ch] + g * a1 * v3;
                    const double v2 = m_hpIc2[ch] + g * a1 * m_hpIc1[ch] + g * g * a1 * v3;
                    m_hpIc1[ch] = quietVal(2.0 * v1 - m_hpIc1[ch]);
                    m_hpIc2[ch] = quietVal(2.0 * v2 - m_hpIc2[ch]);
                    const double hp = s1 - k * v1 - v2;
                    s2 = s1 + std::min(1.0, hpDepth * 16.0) * (hp - s1);
                }
                wet[ch] = s2;
            }

            outL[i] = static_cast<float>(softLimitBusAudio(linearInterpolate(wet[0], dryL, m_bypassMix)));
            outR[i] = static_cast<float>(softLimitBusAudio(linearInterpolate(wet[1], dryR, m_bypassMix)));
        }

        m_leds[QStringLiteral("active")] = bypassed ? 0.0 : 1.0;
        m_leds[QStringLiteral("over")] = m_overHold > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_lpIc1.fill(0.0);
        m_lpIc2.fill(0.0);
        m_hpIc1.fill(0.0);
        m_hpIc2.fill(0.0);
        m_overHold = 0;
        m_first = true;
    }

private:
    std::array<double, 2> m_lpIc1{};
    std::array<double, 2> m_lpIc2{};
    std::array<double, 2> m_hpIc1{};
    std::array<double, 2> m_hpIc2{};
    int m_overHoldSamples;
    int m_overHold = 0;
    double m_bypassStep;
    double m_bypassMix = 0.0;
    SlewFilter m_slewSweep, m_slewRes, m_slewTilt, m_slewLpAmt, m_slewHpAmt;
    bool m_first = true;
    bool m_inRConnected = false;
    bool m_lpCvConnected = false;
    bool m_hpCvConnected = false;
};

// ---------------------------------------------------------------------------
// LPG - Vactrol Low Pass Gate (0=VCA, 1=Combo, 2=LP + Streams Memory & Strike)
// ---------------------------------------------------------------------------
class LpgModule : public CoreModuleBase {
public:
    LpgModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("lpg"), ui, false, sr, bs),
          m_slewDamp(sr, 4.0),
          m_slewTone(sr, 4.0),
          m_modeSmooth(1.0 - std::exp(-1.0 / (0.004 * sr))) {}

    void process() override {
        const double levelKnob = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double toneKnob = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        if (m_first) {
            m_slewDamp.reset(dampKnob);
            m_slewTone.reset(toneKnob);
            m_modeW = {mode == 0 ? 1.0 : 0.0, mode == 1 ? 1.0 : 0.0, mode == 2 ? 1.0 : 0.0};
            m_first = false;
        }

        const float *audio = m_inputs[QStringLiteral("audio")].data();
        const float *cv = m_inputs[QStringLiteral("cv")].data();
        const float *strike = m_inputs[QStringLiteral("strike")].data();
        const float *dampCv = m_inputs[QStringLiteral("dampCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);

        for (int i = 0; i < m_blockSize; ++i) {
            const double dampBase = m_slewDamp.process(dampKnob);
            const double toneState = m_slewTone.process(toneKnob);
            const double damp = clampVal(dampBase + clampVal(finiteOr(dampCv[i]), 0.0, 5.0) / 5.0, 0.0, 1.0);
            const double invDamp = 1.0 - damp;

            for (int m = 0; m < 3; ++m)
                m_modeW[static_cast<size_t>(m)] += m_modeSmooth * ((mode == m ? 1.0 : 0.0) - m_modeW[static_cast<size_t>(m)]);

            const bool sHigh = std::isfinite(strike[i]) && strike[i] >= 1.0f;
            if (sHigh && !m_lastStrike) {
                m_strikeEnv = 1.0;
                m_memory = clampVal(m_memory + 0.12 + invDamp * 0.08, 0.0, 1.0);
            }
            m_lastStrike = sHigh;

            const double strikeDecayMs = 45.0 + invDamp * invDamp * 850.0;
            const double memDecayMs = 1200.0 + invDamp * 1800.0;
            m_strikeEnv *= std::exp(-1000.0 / (strikeDecayMs * sr));
            m_memory *= std::exp(-1000.0 / (memDecayMs * sr));
            if (m_strikeEnv < 1e-6) m_strikeEnv = 0.0;
            if (m_memory < 1e-6) m_memory = 0.0;

            const double cvNorm = clampVal(finiteOr(cv[i]), 0.0, 5.0) / 5.0;
            const double openTarget = clampVal(levelKnob + cvNorm + m_strikeEnv * (1.0 - damp * 0.15)
                                                   + m_memory * 0.08 * invDamp,
                                               0.0, 1.0);

            const double attackMs = 2.0 + (1.0 - openTarget) * 10.0;
            const double decayMs = 80.0 + invDamp * invDamp * 1120.0;
            const double coeff = openTarget > m_vactrol
                                     ? (1.0 - std::exp(-1000.0 / (attackMs * sr)))
                                     : (1.0 - std::exp(-1000.0 / (decayMs * sr)));
            m_vactrol = quietVal(clampVal(m_vactrol + coeff * (openTarget - m_vactrol), 0.0, 1.0));

            const double x = finiteOr(audio[i]);
            const double gain = std::pow(m_vactrol, 1.35);
            const double cutoffOpen = std::pow(m_vactrol, 0.82);
            const double minHz = 45.0 + toneState * 55.0;
            const double maxHz = 600.0 + 19000.0 * std::pow(toneState, 1.35);
            const double cutoffHz = minHz * std::pow(maxHz / minHz, std::pow(cutoffOpen, 0.55));

            const double resAmt = resKnob * (m_modeW[2] * 0.85 + m_modeW[1] * 0.42);
            const double q = 0.55 + resAmt * 5.2;
            const double k = 1.0 / q;
            const double g = std::tan(kPi * clampVal(cutoffHz / sr, 0.0002, 0.45));
            const double a1 = 1.0 / (1.0 + g * (g + k));
            const double v3 = x - m_ic2;
            const double v1 = a1 * m_ic1 + g * a1 * v3;
            const double v2 = m_ic2 + g * a1 * m_ic1 + g * g * a1 * v3;
            m_ic1 = quietVal(2.0 * v1 - m_ic1);
            m_ic2 = quietVal(2.0 * v2 - m_ic2);

            const double filtered = v2 * (1.0 + resAmt * 0.08);
            // 0 = VCA, 1 = Combo (LP + VCA), 2 = LP only
            const double y = m_modeW[0] * (x * gain)
                             + m_modeW[1] * (filtered * gain)
                             + m_modeW[2] * filtered;
            out[i] = static_cast<float>(softLimitVoltage(y, 5.0));
        }

        m_leds[QStringLiteral("open")] = clampVal(m_vactrol, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_vactrol = 0.0;
        m_strikeEnv = 0.0;
        m_memory = 0.0;
        m_ic1 = 0.0;
        m_ic2 = 0.0;
        m_lastStrike = false;
        m_first = true;
    }

private:
    SlewFilter m_slewDamp, m_slewTone;
    double m_modeSmooth;
    std::array<double, 3> m_modeW{0.0, 1.0, 0.0};
    double m_vactrol = 0.0;
    double m_strikeEnv = 0.0;
    double m_memory = 0.0;
    double m_ic1 = 0.0;
    double m_ic2 = 0.0;
    bool m_lastStrike = false;
    bool m_first = true;
};

// ---------------------------------------------------------------------------
// FORMANT - Stereo 4-Band Pre-Scaled Cytomic ZDF Vowel Filter + Aligned 2x Drive
// ---------------------------------------------------------------------------
class FormantModule : public CoreModuleBase {
public:
    static constexpr int kBands = 4;

    FormantModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("formant"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))),
          m_studioSmooth(1.0 - std::exp(-1.0 / (0.008 * sr))),
          m_slewVowel(sr, 5.0),
          m_slewShift(sr, 5.0),
          m_slewRes(sr, 5.0),
          m_slewDrive(sr, 5.0),
          m_slewMix(sr, 5.0) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        // Exact eurorack-js 4-band A/E/I/O/U vowel frequencies & gains
        static const double kVowels[5][kBands] = {
            {1000.0, 1400.0, 2700.0, 3600.0}, // A
            { 500.0, 2300.0, 3000.0, 3800.0}, // E
            { 320.0, 3200.0, 3300.0, 4200.0}, // I
            { 500.0, 1000.0, 2600.0, 3600.0}, // O
            { 320.0,  800.0, 2400.0, 3500.0}, // U
        };
        static const double kGains[kBands] = {1.0, 0.8, 0.45, 0.25};

        const double vowelKnob = clampVal(param(QStringLiteral("vowel")), 0.0, 1.0);
        const double resKnob = clampVal(param(QStringLiteral("resonance")), 0.0, 1.0);
        const double shiftKnob = clampVal(param(QStringLiteral("shift")), 0.0, 1.0);
        const double driveKnob = clampVal(param(QStringLiteral("drive")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double studioTarget = param(QStringLiteral("quality")) >= 0.5 ? 1.0 : 0.0;

        if (m_first) {
            m_slewVowel.reset(vowelKnob);
            m_slewShift.reset(shiftKnob);
            m_slewRes.reset(resKnob);
            m_slewDrive.reset(driveKnob);
            m_slewMix.reset(mixKnob);
            m_studioMix = studioTarget;
            m_first = false;
        }

        const float *inL = m_inputs[QStringLiteral("audio")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *vowelCv = m_inputs[QStringLiteral("vowelCV")].data();
        const float *shiftCv = m_inputs[QStringLiteral("shiftCV")].data();
        const float *resCv = m_inputs[QStringLiteral("resCV")].data();
        float *outL = m_outputs[QStringLiteral("out")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double maxFreq = std::min(8000.0, sr * 0.45);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double sVowel = m_slewVowel.process(vowelKnob);
            const double sShift = m_slewShift.process(shiftKnob);
            const double sRes = m_slewRes.process(resKnob);
            const double sDrive = m_slewDrive.process(driveKnob);
            const double sMix = m_slewMix.process(mixKnob);
            m_studioMix += m_studioSmooth * (studioTarget - m_studioMix);

            const double vScaled = clampVal(sVowel + finiteOr(vowelCv[i]) / 5.0, 0.0, 1.0) * 4.0;
            const int v0 = std::min(3, static_cast<int>(std::floor(vScaled)));
            double vf = vScaled - v0;
            if (m_studioMix > 0.5)
                vf = vf * vf * (3.0 - 2.0 * vf);

            const double shiftSt = clampVal((sShift * 24.0 - 12.0) + (finiteOr(shiftCv[i]) / 5.0) * 12.0, -24.0, 24.0);
            const double shiftMult = std::pow(2.0, shiftSt / 12.0);
            const double res = clampVal(sRes + finiteOr(resCv[i]) / 5.0, 0.0, 1.0);
            const double q = 2.0 * std::pow(9.0, res);
            const double k = 1.0 / q;
            const double drv = 0.75 + sDrive * 2.25;
            const double wetGain = 0.72 * (1.0 - res * 0.12);

            double gBand[kBands];
            for (int b = 0; b < kBands; ++b) {
                const double f0 = kVowels[v0][b];
                const double f1 = kVowels[v0 + 1][b];
                const double f = clampVal(f0 * std::pow(f1 / f0, vf) * shiftMult, 80.0, maxFreq);
                gBand[b] = std::tan(kPi * (f / sr));
            }

            const double xCh[2] = {finiteOr(inL[i]), finiteOr(inR[i])};
            double yCh[2] = {0.0, 0.0};

            for (int ch = 0; ch < 2; ++ch) {
                // Latency-aligned dry delay for Studio 2x pre-filter drive (24 samples)
                const double delayedDry = m_dryDelay[ch][static_cast<size_t>(m_dryIdx)];
                m_dryDelay[ch][static_cast<size_t>(m_dryIdx)] = xCh[ch];

                const double driven1x = std::tanh((xCh[ch] / 5.0) * drv) * 5.0;
                const double even = m_os[ch].up(xCh[ch]);
                const double driven2x = m_os[ch].down(std::tanh((even / 5.0) * drv) * 5.0,
                                                      std::tanh((m_os[ch].odd / 5.0) * drv) * 5.0);
                const double driven = linearInterpolate(driven1x, driven2x, m_studioMix);
                const double alignedDry = linearInterpolate(xCh[ch], delayedDry, m_studioMix);

                // Pre-scaled passive Cytomic ZDF SVF bandpass (exact 0 dB peak regardless of Q!)
                const double scaledIn = driven * k;
                double sum = 0.0;
                for (int b = 0; b < kBands; ++b) {
                    const double g = gBand[b];
                    const double a1 = 1.0 / (1.0 + g * (g + k));
                    const double v3 = scaledIn - m_ic2[ch][b];
                    const double v1 = a1 * m_ic1[ch][b] + g * a1 * v3;
                    const double v2 = m_ic2[ch][b] + g * a1 * m_ic1[ch][b] + g * g * a1 * v3;
                    m_ic1[ch][b] = quietVal(2.0 * v1 - m_ic1[ch][b]);
                    m_ic2[ch][b] = quietVal(2.0 * v2 - m_ic2[ch][b]);
                    sum += v1 * kGains[b];
                }

                const double wet = sum * wetGain;
                yCh[ch] = softLimitVoltage(linearInterpolate(alignedDry, wet, sMix), 5.0);
            }
            m_dryIdx = (m_dryIdx + 1) % Oversampler2x::kLatency;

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
            m_dryDelay[c].fill(0.0);
            m_os[c].reset();
        }
        m_dryIdx = 0;
        m_first = true;
    }

private:
    std::array<std::array<double, kBands>, 2> m_ic1{};
    std::array<std::array<double, kBands>, 2> m_ic2{};
    std::array<std::array<double, Oversampler2x::kLatency>, 2> m_dryDelay{};
    std::array<Oversampler2x, 2> m_os{};
    int m_dryIdx = 0;
    double m_ledDecay;
    double m_studioSmooth;
    double m_studioMix = 0.0;
    SlewFilter m_slewVowel, m_slewShift, m_slewRes, m_slewDrive, m_slewMix;
    bool m_first = true;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// RESBANK - Polyphonic Modal (60/28/12) / Sympathetic (4-String) / Dispersive String
// ---------------------------------------------------------------------------
class ResbankModule : public CoreModuleBase {
public:
    static constexpr int kMaxVoices = 4;
    static constexpr int kMaxModes = 60;
    static constexpr int kSympStrings = 4;

    ResbankModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("resbank"), ui, false, sr, bs),
          m_rng(7711),
          m_burstLen(std::max(8, static_cast<int>(std::lround(0.004 * sr)))),
          m_dcAlpha(1.0 - std::exp(-kTwoPi * 7.0 / sr)),
          m_strBufLen(std::max(2048, static_cast<int>(std::ceil(sr / 15.0)) + 16)) {
        for (Voice &v : m_voices) {
            v.pitchHz = 110.0;
            for (int s = 0; s < kSympStrings; ++s)
                v.strBuf[static_cast<size_t>(s)].assign(static_cast<size_t>(m_strBufLen), 0.0f);
        }
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("audio")) m_audioConnected = true;
        else if (port == QStringLiteral("strum")) m_strumConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("audio")) m_audioConnected = false;
        else if (port == QStringLiteral("strum")) m_strumConnected = false;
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
        const int modalCount = (polySetting == 0) ? 60 : (polySetting == 1 ? 28 : 12);

        if (model != m_lastModel) {
            for (Voice &v : m_voices)
                v.clearState();
            m_lastModel = model;
        }
        if (polyVoices < m_lastPolyVoices) {
            for (int v = polyVoices; v < kMaxVoices; ++v)
                m_voices[static_cast<size_t>(v)].clearState();
        }
        m_lastPolyVoices = polyVoices;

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
        const double baseHz = expMap(freqKnob, 16.35, 523.25);
        const double structure = clampVal(structKnob + (finiteOr(structCv[0]) / 5.0) * structAmt, 0.0, 1.0);
        const double brightness = clampVal(brightKnob + (finiteOr(brightCv[0]) / 5.0) * brightAmt, 0.0, 1.0);
        const double damping = clampVal(dampKnob + (finiteOr(dampCv[0]) / 5.0) * dampAmt, 0.0, 1.0);
        const double position = clampVal(posKnob + (finiteOr(posCv[0]) / 5.0) * posAmt, 0.02, 0.98);
        const double decaySeconds = 0.08 * std::pow(125.0, damping);
        const double invSqrtRes = 1.0 / std::sqrt(static_cast<double>(modalCount));
        const double polyNorm = 1.0 / std::sqrt(static_cast<double>(polyVoices));

        if (model == 0) {
            for (int v = 0; v < polyVoices; ++v) {
                Voice &vc = m_voices[static_cast<size_t>(v)];
                if (polyVoices == 1) {
                    const double p = clampVal(finiteOr(vOct[0]) + finiteOr(freqCv[0]) * freqAmt, -8.0, 8.0);
                    vc.pitchHz = clampVal(baseHz * std::pow(2.0, p), 16.0, sr * 0.25);
                }
                for (int m = 0; m < modalCount; ++m) {
                    const double h = static_cast<double>(m + 1);
                    const double bend = (structure - 0.5) * h * h * 0.035;
                    const double ratio = std::max(0.5, h + bend);
                    const double modeHz = vc.pitchHz * ratio;
                    const size_t idx = static_cast<size_t>(m);
                    if (modeHz >= sr * 0.45) {
                        vc.activeMode[idx] = false;
                        continue;
                    }
                    vc.activeMode[idx] = true;
                    const double highLoss = 1.0 + static_cast<double>(m) * (1.0 - brightness) * 0.08;
                    const double r = clampVal(std::exp(-highLoss / std::max(1.0, decaySeconds * sr)), 0.0, 0.9999);
                    const double w = kTwoPi * modeHz / sr;
                    vc.a1[idx] = 2.0 * r * std::cos(w);
                    vc.a2[idx] = -(r * r);
                    const double weight = std::sin(kPi * h * position)
                                          * std::pow(0.15 + 0.85 * brightness, static_cast<double>(m) * 0.12)
                                          * invSqrtRes;
                    vc.driveGain[idx] = weight * (1.0 - r * r) * 0.5;
                    vc.strikeGain[idx] = weight * std::sin(w);
                }
            }
        } else {
            for (int v = 0; v < polyVoices; ++v) {
                if (polyVoices == 1) {
                    const double p = clampVal(finiteOr(vOct[0]) + finiteOr(freqCv[0]) * freqAmt, -8.0, 8.0);
                    m_voices[static_cast<size_t>(v)].pitchHz = clampVal(baseHz * std::pow(2.0, p), 16.0, sr * 0.25);
                }
            }
        }

        const double strLp = 0.03 + 0.45 * brightness;
        const double strFb = 0.86 + 0.135 * damping;
        const double dispCoeff = (structure - 0.5) * 0.75;
        const double sympRatios[kSympStrings] = {
            1.0, 1.5 + 0.5 * structure, 2.0 + structure, 3.0 + 2.0 * structure
        };

        for (int i = 0; i < m_blockSize; ++i) {
            const double rawIn = m_audioConnected ? finiteOr(audioIn[i]) : 0.0;
            m_extBias = quietVal(m_extBias + m_dcAlpha * (rawIn - m_extBias));
            const double extDcFree = rawIn - m_extBias;
            const double pNow = clampVal(finiteOr(vOct[i]) + finiteOr(freqCv[i]) * freqAmt, -8.0, 8.0);

            const bool sHigh = std::isfinite(strum[i]) && strum[i] >= 1.0f;
            const bool strumEdge = sHigh && !m_lastStrum;
            m_lastStrum = sHigh;

            bool triggerNow = strumEdge;
            if (!m_strumConnected) {
                const bool pitchStep = m_hasPitchRef && (std::abs(pNow - m_lastPitchV) >= (1.0 / 24.0));
                const bool audioEdge = m_audioConnected && (std::abs(rawIn) > 0.5) && (std::abs(m_prevRawIn) <= 0.5);
                triggerNow = triggerNow || pitchStep || audioEdge;
            }
            m_lastPitchV = pNow;
            m_hasPitchRef = true;
            m_prevRawIn = rawIn;

            if (triggerNow) {
                m_activeVoice = (m_activeVoice + 1) % polyVoices;
                Voice &vc = m_voices[static_cast<size_t>(m_activeVoice)];
                vc.pitchHz = clampVal(baseHz * std::pow(2.0, pNow), 16.0, sr * 0.25);
                vc.strikePending = true;
                if (!m_audioConnected)
                    vc.burstLeft = m_burstLen;
            }

            const double extDiff = (extDcFree - m_extX2) * 0.2;
            m_extX2 = m_extX1;
            m_extX1 = extDcFree;

            double sumOdd = 0.0;
            double sumEven = 0.0;

            for (int v = 0; v < polyVoices; ++v) {
                Voice &vc = m_voices[static_cast<size_t>(v)];
                const bool isTarget = (v == m_activeVoice);

                if (model == 0) {
                    const double extDrive = (isTarget && m_audioConnected) ? extDiff : 0.0;
                    const bool doStrike = vc.strikePending && !m_audioConnected;
                    vc.strikePending = false;
                    for (int m = 0; m < modalCount; ++m) {
                        const size_t idx = static_cast<size_t>(m);
                        if (!vc.activeMode[idx])
                            continue;
                        const double exc = extDrive * vc.driveGain[idx] + (doStrike ? vc.strikeGain[idx] : 0.0);
                        const double y = exc + vc.a1[idx] * vc.y1[idx] + vc.a2[idx] * vc.y2[idx];
                        vc.y2[idx] = vc.y1[idx];
                        vc.y1[idx] = quietVal(y);
                        if ((m & 1) == 0)
                            sumOdd += y;
                        else
                            sumEven += y;
                    }
                } else {
                    vc.strikePending = false;
                    double exc = (isTarget && m_audioConnected) ? (extDcFree * 0.2) : 0.0;
                    if (vc.burstLeft > 0) {
                        exc += m_rng.nextBipolar() * (static_cast<double>(vc.burstLeft) / static_cast<double>(m_burstLen)) * 1.2;
                        --vc.burstLeft;
                    }

                    const int numStr = (model == 1) ? kSympStrings : 1;
                    double mainDelayed = 0.0;
                    for (int s = 0; s < numStr; ++s) {
                        const size_t si = static_cast<size_t>(s);
                        const double ratio = (model == 1) ? sympRatios[s] : 1.0;
                        const double dSamples = clampVal(sr / std::max(16.0, vc.pitchHz * ratio), 2.5,
                                                         static_cast<double>(m_strBufLen - 4));
                        const double delayed = linearCircularRead(vc.strBuf[si].data(), m_strBufLen,
                                                                  static_cast<double>(vc.strWrite[si]) - dSamples);
                        const double pickup = linearCircularRead(vc.strBuf[si].data(), m_strBufLen,
                                                                 static_cast<double>(vc.strWrite[si]) - std::max(1.5, dSamples * position));
                        double loopSig = delayed;
                        if (model == 2) {
                            // 1st-order allpass dispersion for String model
                            const double ap = dispCoeff * (loopSig - vc.apOut) + vc.apIn;
                            vc.apIn = loopSig;
                            vc.apOut = quietVal(ap);
                            loopSig = ap;
                        }
                        vc.strLp[si] = quietVal(vc.strLp[si] + strLp * (loopSig - vc.strLp[si]));
                        double feed = (s == 0) ? exc : (mainDelayed * (0.01 + 0.025 * position));
                        const double nextVal = softLimitVoltage((feed + vc.strLp[si] * strFb) * 5.0, 5.0) / 5.0;
                        vc.strBuf[si][static_cast<size_t>(vc.strWrite[si])] = static_cast<float>(nextVal);
                        vc.strWrite[si] = (vc.strWrite[si] + 1) % m_strBufLen;

                        if (s == 0)
                            mainDelayed = delayed;
                        const double rightTap = delayed - pickup * 0.7;
                        const double scale = (model == 1) ? 0.45 : 1.0;
                        sumOdd += delayed * scale;
                        sumEven += rightTap * scale;
                    }
                }
            }

            sumOdd *= polyNorm;
            sumEven *= polyNorm;
            outOdd[i] = static_cast<float>(softLimitVoltage(sumOdd * 4.0, 5.0));
            outEven[i] = static_cast<float>(softLimitVoltage(sumEven * 4.0, 5.0));
            outMix[i] = static_cast<float>(softLimitVoltage((sumOdd + sumEven) * 3.0, 5.0));
        }

        m_leds[QStringLiteral("model")] = static_cast<double>(model) / 2.0;
        m_leds[QStringLiteral("voice")] = static_cast<double>(m_activeVoice + 1) / static_cast<double>(polyVoices);
    }

    void reset() override {
        resetBaseBuffers();
        for (Voice &v : m_voices)
            v.clearState();
        m_activeVoice = 0;
        m_lastStrum = false;
        m_hasPitchRef = false;
        m_lastPitchV = 0.0;
        m_prevRawIn = 0.0;
        m_extBias = 0.0;
        m_extX1 = m_extX2 = 0.0;
    }

private:
    struct Voice {
        double pitchHz = 110.0;
        bool strikePending = false;
        int burstLeft = 0;
        std::array<bool, kMaxModes> activeMode{};
        std::array<double, kMaxModes> a1{};
        std::array<double, kMaxModes> a2{};
        std::array<double, kMaxModes> driveGain{};
        std::array<double, kMaxModes> strikeGain{};
        std::array<double, kMaxModes> y1{};
        std::array<double, kMaxModes> y2{};
        std::array<std::vector<float>, kSympStrings> strBuf{};
        std::array<int, kSympStrings> strWrite{};
        std::array<double, kSympStrings> strLp{};
        double apIn = 0.0;
        double apOut = 0.0;

        void clearState() {
            strikePending = false;
            burstLeft = 0;
            y1.fill(0.0);
            y2.fill(0.0);
            for (auto &b : strBuf)
                std::fill(b.begin(), b.end(), 0.0f);
            strWrite.fill(0);
            strLp.fill(0.0);
            apIn = apOut = 0.0;
        }
    };

    std::array<Voice, kMaxVoices> m_voices{};
    Pcg32 m_rng;
    int m_burstLen;
    double m_dcAlpha;
    int m_strBufLen;
    int m_activeVoice = 0;
    int m_lastModel = -1;
    int m_lastPolyVoices = 1;
    bool m_lastStrum = false;
    bool m_hasPitchRef = false;
    double m_lastPitchV = 0.0;
    double m_prevRawIn = 0.0;
    double m_extBias = 0.0;
    double m_extX1 = 0.0;
    double m_extX2 = 0.0;
    bool m_audioConnected = false;
    bool m_strumConnected = false;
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
                           {QStringLiteral("VCA"), QStringLiteral("Combo"), QStringLiteral("LP")}),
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
                           {QStringLiteral("Modal"), QStringLiteral("Symp"), QStringLiteral("String")}),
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
