#include "core_modules.h"
#include "drum_synthesis.h"
#include "module_base.h"

#include <array>

namespace eurorack {

namespace {

inline double dbToLinear(double db) {
    return std::pow(10.0, db / 20.0);
}

inline double flushTiny(double v) {
    return std::abs(v) < 1e-24 ? 0.0 : v;
}

struct DynBiquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    void setCoeffs(double nb0, double nb1, double nb2, double na0, double na1, double na2) {
        b0 = nb0 / na0;
        b1 = nb1 / na0;
        b2 = nb2 / na0;
        a1 = na1 / na0;
        a2 = na2 / na0;
    }

    void setShelf(double gainDb, double cosW, double sinW, bool high) {
        const double a = std::pow(10.0, gainDb / 40.0);
        const double sum = a + 1.0;
        const double diff = a - 1.0;
        const double root = std::sqrt(2.0 * a) * sinW;
        const double sign = high ? 1.0 : -1.0;
        setCoeffs(
            a * (sum + sign * diff * cosW + root),
            -2.0 * a * (cosW * sum + sign * diff),
            a * (sum + sign * diff * cosW - root),
            sum - sign * diff * cosW + root,
            2.0 * (sign * diff - sum * cosW),
            sum - sign * diff * cosW - root);
    }

    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        if (std::abs(z1) < 1e-24 && std::abs(z2) < 1e-24)
            z1 = z2 = 0.0;
        return y;
    }

    void reset() { z1 = z2 = 0.0; }
};

// ---------------------------------------------------------------------------
// FOLD - Serge-Style 2x Oversampled ADAA1 Asymmetric Wavefolder
// ---------------------------------------------------------------------------
class FoldModule : public CoreModuleBase {
public:
    FoldModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("fold"), ui, false, sr, bs),
          m_dcTracking(-std::expm1(-2.0 * kPi * 18.0 / sr)),
          m_coupledScale(5.0 * (1.0 - m_dcTracking * 0.5)) {}

    double foldAdaa(double driven) {
        const double delta = driven - m_prevDriven;
        const double folded = (std::abs(delta) > 1e-8)
            ? ((std::cos(kPi * m_prevDriven) - std::cos(kPi * driven)) / (kPi * delta))
            : std::sin(kPi * 0.5 * (driven + m_prevDriven));
        m_prevDriven = driven;
        return folded;
    }

    void process() override {
        const double foldKnob = clampVal(param(QStringLiteral("fold")), 0.0, 1.0);
        const double symKnob = clampVal(param(QStringLiteral("sym")), -1.0, 1.0);
        const float *audio = m_inputs[QStringLiteral("audio")].data();
        const float *foldCv = m_inputs[QStringLiteral("foldCV")].data();
        const float *symCv = m_inputs[QStringLiteral("symCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double effectiveFold = clampVal(foldKnob + finiteOr(foldCv[i]) * 0.1, 0.0, 1.0);
            const double drive = 1.0 + effectiveFold * 9.0;
            const double offset = (symKnob + finiteOr(symCv[i]) * 0.2) * 2.0;
            const double drivenInput = drive * (finiteOr(audio[i]) + offset) / 5.0;

            if (!m_initialized) {
                const double resting = drive * offset / 5.0;
                m_prevDriven = std::isfinite(resting) ? resting : 0.0;
                m_outputBias = std::sin(kPi * m_prevDriven) * m_coupledScale;
                m_initialized = true;
            }

            const double even = m_os.up(drivenInput);
            const double odd = m_os.odd;
            const double f0 = foldAdaa(even);
            const double f1 = foldAdaa(odd);
            const double folded = m_os.down(f0, f1);

            const double sample = softLimitVoltage(folded * m_coupledScale - m_outputBias, 5.0, 0.99);
            out[i] = static_cast<float>(sample);
            m_outputBias += m_dcTracking * sample;
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_os.reset();
        m_initialized = false;
        m_prevDriven = 0.0;
        m_outputBias = 0.0;
    }

private:
    Oversampler2x m_os;
    double m_dcTracking;
    double m_coupledScale;
    double m_prevDriven = 0.0;
    double m_outputBias = 0.0;
    bool m_initialized = false;
};

// ---------------------------------------------------------------------------
// SAT - Stereo 4x Oversampled Tube / Tape / Overdrive Saturator
// ---------------------------------------------------------------------------
class SatModule : public CoreModuleBase {
public:
    static constexpr int kLatency = Oversampler2x::kLatency + Oversampler2x::kLatency / 2; // 36
    static constexpr int kGainSteps = 128;

    SatModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("sat"), ui, false, sr, bs),
          m_pDrive(bindParam(QStringLiteral("drive"))),
          m_pBias(bindParam(QStringLiteral("bias"))),
          m_pTone(bindParam(QStringLiteral("tone"))),
          m_pMode(bindParam(QStringLiteral("mode"))),
          m_pMix(bindParam(QStringLiteral("mix"))),
          m_pOutput(bindParam(QStringLiteral("output"))),
          m_inL(bindInput(QStringLiteral("inL"))),
          m_inR(bindInput(QStringLiteral("inR"))),
          m_outL(bindOutput(QStringLiteral("outL"))),
          m_outR(bindOutput(QStringLiteral("outR"))),
          m_ledPeak(bindLed(QStringLiteral("peak"))) {
        initGainTable();
        for (auto &ch : m_ch)
            ch.setup(sr);
        for (auto &s : m_slews)
            s.setup(sr, 5.0);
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
        const double drive = clampVal(*m_pDrive, 0.0, 1.0);
        const double bias = clampVal(*m_pBias, -1.0, 1.0);
        const double tone = clampVal(*m_pTone, -1.0, 1.0);
        const double high = fastExp2(tone);
        const double low = 1.0 / high;
        const int mode = static_cast<int>(clampVal(std::round(*m_pMode), 0.0, 2.0));
        const double tape = (mode == 1) ? 1.0 : 0.0;
        const double overdrive = (mode == 2) ? 1.0 : 0.0;
        const double mix = clampVal(*m_pMix, 0.0, 1.0);
        const double gain = dbToLinear(clampVal(*m_pOutput, -12.0, 6.0));

        if (m_copyLeftToRight) {
            m_ch[1] = m_ch[0];
            m_copyLeftToRight = false;
        }

        const float *inL = m_inL;
        const float *inR = m_inRConnected ? m_inR : inL;
        float *outL = m_outL;
        float *outR = m_outR;

        double peak = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double tapeW = m_slews[2].process(tape);
            const double odW = m_slews[3].process(overdrive);
            const double amount = m_slews[0].process(drive) * (0.72 - 0.16 * tapeW + 0.01 * odW);
            const double slope = 0.35 + 4.65 * amount;
            const double offset = m_slews[1].process(bias) * 0.9;
            const double zero = (offset == 0.0) ? 0.0 : fastTanh(offset);

            const double pos = amount * kGainSteps;
            const int lower = std::min(kGainSteps - 1, std::max(0, static_cast<int>(std::floor(pos))));
            const double gainComp = m_nominalGain[static_cast<size_t>(lower)]
                + (pos - lower) * (m_nominalGain[static_cast<size_t>(lower + 1)] - m_nominalGain[static_cast<size_t>(lower)]);

            const double h = m_slews[4].process(high);
            const double l = m_slews[5].process(low);
            const double wet = m_slews[6].process(mix);
            const double outGain = m_slews[7].process(gain);

            const double xL = finiteOr(inL[i]);
            const double yL = m_ch[0].process(xL, tapeW, odW, slope, offset, zero, gainComp, h, l, wet, outGain);
            const double yR = m_inRConnected
                                  ? m_ch[1].process(finiteOr(inR[i]), tapeW, odW, slope, offset, zero, gainComp, h, l, wet, outGain)
                                  : yL;
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peak = std::max(peak, std::max(std::abs(yL), std::abs(yR)));
        }

        *m_ledPeak = clampVal(peak * 0.2, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (auto &ch : m_ch)
            ch.reset();
        for (auto &s : m_slews)
            s.reset();
    }

private:
    struct Channel {
        Oversampler2x first;
        Oversampler2x second;
        std::array<double, kLatency> dry{};
        double bassCoeff = 0.0;
        double tiltCoeff = 0.0;
        double magneticCoeff = 0.0;
        double lossCoeff = 0.0;
        double dcCoeff = 0.0;
        int index = 0;
        double bass = 0.0;
        double magnet = 0.0;
        double loss = 0.0;
        double tilt = 0.0;
        double dc = 0.0;
        double railBias = 0.0;

        void setup(double sr) {
            auto coeff = [sr](double hz) { return 1.0 - std::exp(-kTwoPi * hz / sr); };
            bassCoeff = coeff(150.0);
            tiltCoeff = coeff(1050.0);
            magneticCoeff = 1.0 - std::exp(-kTwoPi * 1200.0 / (4.0 * sr));
            lossCoeff = coeff(7200.0);
            dcCoeff = coeff(10.0);
            reset();
        }

        double shape(double input, double tape, double slope, double bias, double zero) {
            const double val = fastTanh(slope * input + bias + tape * 0.17 * magnet) - zero;
            magnet += magneticCoeff * (val - magnet);
            return val;
        }

        double colorPair(double input, double tape, double slope, double bias, double zero) {
            const double even = second.up(input);
            const double sEven = shape(even, tape, slope, bias, zero);
            const double sOdd = shape(second.odd, tape, slope, bias, zero);
            return second.down(sEven, sOdd);
        }

        double process(double input, double tape, double overdrive, double slope, double bias, double zero,
                       double comp, double high, double low, double mix, double outGain) {
            const double delayedDry = dry[static_cast<size_t>(index)];
            dry[static_cast<size_t>(index)] = input;
            if (++index >= kLatency)
                index = 0;

            bass += bassCoeff * (input - bass);
            const double shapedInput = input + bass * (0.11 * tape - 0.67 * overdrive);
            const double even = first.up(shapedInput * 0.5);
            const double nlEven = colorPair(even, tape, slope, bias, zero);
            const double nlOdd = colorPair(first.odd, tape, slope, bias, zero);
            double wet = comp * first.down(nlEven, nlOdd);

            loss += lossCoeff * (wet - loss);
            wet += tape * 0.70 * (loss - wet);
            tilt += tiltCoeff * (wet - tilt);
            wet = low * tilt + high * (wet - tilt);
            dc += dcCoeff * (wet - dc);

            const double raw = outGain * ((1.0 - mix) * delayedDry + mix * (wet - dc));
            const double sample = clampVal(raw - mix * railBias, -5.0, 5.0);
            railBias = (mix > 0.0) ? clampVal(railBias + dcCoeff * mix * (sample - raw), -5.0, 5.0) : 0.0;
            return sample;
        }

        void reset() {
            first.reset();
            second.reset();
            dry.fill(0.0);
            index = 0;
            bass = magnet = loss = tilt = dc = railBias = 0.0;
        }
    };

    void initGainTable() {
        for (int i = 0; i <= kGainSteps; ++i) {
            const double slope = 0.35 + 4.65 * static_cast<double>(i) / static_cast<double>(kGainSteps);
            double power = 0.0;
            for (int j = 0; j < 64; ++j) {
                const double s = std::tanh(slope * std::sin(kTwoPi * static_cast<double>(j) / 64.0));
                power += s * s;
            }
            m_nominalGain[static_cast<size_t>(i)] = std::sqrt(128.0 / std::max(1e-12, power));
        }
    }

    std::array<Channel, 2> m_ch{};
    std::array<DrumSlew, 8> m_slews{};
    std::array<double, kGainSteps + 1> m_nominalGain{};
    bool m_inRConnected = false;
    bool m_copyLeftToRight = false;
    const double *m_pDrive = nullptr;
    const double *m_pBias = nullptr;
    const double *m_pTone = nullptr;
    const double *m_pMode = nullptr;
    const double *m_pMix = nullptr;
    const double *m_pOutput = nullptr;
    const float *m_inL = nullptr;
    const float *m_inR = nullptr;
    float *m_outL = nullptr;
    float *m_outR = nullptr;
    double *m_ledPeak = nullptr;
};

// ---------------------------------------------------------------------------
// WARM - Stereo 4x Oversampled Multi-Color Drive + RMS Comp + Gate + Filters
// ---------------------------------------------------------------------------
class WarmModule : public CoreModuleBase {
public:
    static constexpr int kLatency = Oversampler2x::kLatency + Oversampler2x::kLatency / 2; // 36
    static constexpr int kSteps = 96;

    WarmModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("warm"), ui, false, sr, bs),
          m_powerCoeff(1.0 - std::exp(-1000.0 / (8.0 * sr))),
          m_compAtk(1.0 - std::exp(-1000.0 / (7.0 * sr))),
          m_compRel(1.0 - std::exp(-1000.0 / (115.0 * sr))),
          m_gateEnvCoeff(1.0 - std::exp(-1000.0 / (8.0 * sr))),
          m_gateAtk(1.0 - std::exp(-1000.0 / (3.0 * sr))),
          m_gateRel(1.0 - std::exp(-1000.0 / (55.0 * sr))),
          m_modeStep(1.0 / (0.008 * sr)) {
        m_color.initTable();
        for (auto &ch : m_ch)
            ch.setup(sr);
        for (auto &s : m_slews)
            s.setup(sr, 8.0);
        m_lowPoleSlew.setup(sr, 8.0);
        m_lowAmtSlew.setup(sr, 8.0);
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
        else if (port == QStringLiteral("sidechain"))
            m_scConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
        else if (port == QStringLiteral("sidechain"))
            m_scConnected = false;
    }

    void process() override {
        static constexpr std::array<double, 5> kLoCuts = {0.0, 40.0, 80.0, 150.0, 300.0};
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("distType"))), 0.0, 3.0));
        const int loIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("loCut"))), 0.0, 4.0));
        const double lowHz = kLoCuts[static_cast<size_t>(loIdx)];
        const double sr = static_cast<double>(m_sampleRate);
        const double lowCoeff = 1.0 - std::exp((-kTwoPi * std::max(40.0, lowHz)) / sr);
        const double lowOn = (lowHz > 0.0) ? 1.0 : 0.0;

        const double driveTarget = clampVal(param(QStringLiteral("drive")), 0.0, 1.0);
        const double compTarget = clampVal(param(QStringLiteral("comp")), 0.0, 1.0);
        const double cutTarget = clampVal(param(QStringLiteral("hiCut")), 0.0, 1.0);
        const double gateTarget = clampVal(param(QStringLiteral("gate")), 0.0, 1.0);
        const double mixTarget = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double lvlTarget = clampVal(param(QStringLiteral("outLvl")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *sc = m_inputs[QStringLiteral("sidechain")].data();
        const float *drvCv = m_inputs[QStringLiteral("driveCV")].data();
        const float *hiCv = m_inputs[QStringLiteral("hiCutCV")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        double maxReduction = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double l = clampVal(finiteOr(inL[i]), -5.0, 5.0);
            const double r = clampVal(finiteOr(inR[i]), -5.0, 5.0);
            const double pole = m_lowPoleSlew.process(lowCoeff);
            const double hpMix = m_lowAmtSlew.process(lowOn);
            const double lowL = m_ch[0].lowCut(l, pole, hpMix);
            const double lowR = m_ch[1].lowCut(r, pole, hpMix);

            const double key = clampVal(finiteOr(sc[i]), -5.0, 5.0);
            const double keyPower = m_scConnected ? (key * key) : (0.5 * (lowL * lowL + lowR * lowR));
            m_rmsPower += m_powerCoeff * (keyPower - m_rmsPower);

            const double strength = m_slews[1].process(compTarget);
            double gain = 1.0;
            if (strength > 1e-6 || m_reduction > 1e-6) {
                if (strength != m_lastStrength) {
                    m_kneeFloorPower = 0.5 * 25.0 * std::pow(10.0, (-7.0 - 23.0 * strength) / 10.0);
                    m_compSlope = 1.0 - 1.0 / (1.0 + 9.0 * strength);
                    m_makeupGain = std::pow(10.0, (6.0 * strength) / 20.0);
                    m_lastStrength = strength;
                }
                double demand = 0.0;
                if (m_rmsPower > m_kneeFloorPower) {
                    const double over = 10.0 * std::log10(m_rmsPower / 25.0) + 4.0 + 23.0 * strength;
                    demand = m_compSlope * ((over <= -3.0) ? 0.0 : ((over >= 3.0) ? over : ((over + 3.0) * (over + 3.0) / 12.0)));
                }
                m_reduction += ((demand > m_reduction) ? m_compAtk : m_compRel) * (demand - m_reduction);
                static constexpr double kLog2Of10Div20 = 0.16609640474436812; // log2(10) / 20
                gain = (m_reduction == 0.0) ? m_makeupGain : fastExp2((6.0 * strength - m_reduction) * kLog2Of10Div20);
            }
            maxReduction = std::max(maxReduction, m_reduction);

            const double amount = clampVal(m_slews[0].process(driveTarget) + finiteOr(drvCv[i]) * 0.2, 0.0, 1.0);
            m_color.prepare(amount, mode, m_modeStep, m_first && i == 0);

            const double cutoff = clampVal(m_slews[2].process(cutTarget) + finiteOr(hiCv[i]) * 0.2, 0.0, 1.0);
            if (cutoff != m_lastCut) {
                const double hz = std::min(0.45 * sr, 70.0 * std::pow(20000.0 / 70.0, cutoff));
                const double g = std::tan((kPi * hz) / sr);
                m_a1 = 1.0 / (1.0 + g * (g + std::sqrt(2.0)));
                m_a2 = g * m_a1;
                m_a3 = g * m_a2;
                m_lastCut = cutoff;
            }

            const double wetL = m_ch[0].wet(gain * lowL, m_color, m_a1, m_a2, m_a3);
            const double wetR = m_ch[1].wet(gain * lowR, m_color, m_a1, m_a2, m_a3);

            m_gatePower += m_gateEnvCoeff * (0.5 * (wetL * wetL + wetR * wetR) - m_gatePower);
            const double gateSetting = m_slews[3].process(gateTarget);
            const double threshold = 0.75 * gateSetting * gateSetting;
            const double gTarget = (threshold == 0.0) ? 1.0 : clampVal(m_gatePower / (threshold * threshold), 0.0, 1.0);
            m_gateGain += ((gTarget > m_gateGain) ? m_gateAtk : m_gateRel) * (gTarget - m_gateGain);

            const double blend = clampVal(m_slews[4].process(mixTarget) + finiteOr(mixCv[i]) * 0.2, 0.0, 1.0);
            const double trim = m_slews[5].process(lvlTarget) / 0.8;
            outL[i] = static_cast<float>(m_ch[0].output(l, wetL * m_gateGain, blend, trim));
            outR[i] = static_cast<float>(m_ch[1].output(r, wetR * m_gateGain, blend, trim));
        }

        m_ch[0].clearQuiet();
        m_ch[1].clearQuiet();
        m_rmsPower = flushTiny(m_rmsPower);
        m_gatePower = flushTiny(m_gatePower);
        m_gateGain = flushTiny(m_gateGain);
        m_leds[QStringLiteral("gr")] = clampVal(maxReduction / 24.0, 0.0, 1.0);
        m_first = false;
    }

    void reset() override {
        resetBaseBuffers();
        for (auto &ch : m_ch)
            ch.reset();
        for (auto &s : m_slews)
            s.reset();
        m_lowPoleSlew.reset();
        m_lowAmtSlew.reset();
        m_rmsPower = m_reduction = m_gatePower = 0.0;
        m_gateGain = 1.0;
        m_lastCut = -1.0;
        m_lastStrength = -1.0;
        m_first = true;
    }

private:
    struct ColorStage {
        static constexpr std::array<double, 4> kSlopeMin = {0.1, 0.35, 0.65, 1.8};
        static constexpr std::array<double, 4> kSlopeMax = {0.95, 1.8, 2.1, 5.5};
        static constexpr double kBias = 0.72;

        std::array<std::array<double, kSteps + 1>, 4> gains{};
        std::array<double, 4> weights{};
        std::array<double, 4> slopes{};
        std::array<double, 4> levels{};
        double tubeIdle = 0.0;
        double brightnessLoss = 0.0;
        int settled = 0;
        double lastDrive = -1.0;

        double transfer(double x, int mode) const {
            if (mode == 1) return fastTanh(x + kBias) - tubeIdle;
            if (mode == 2) {
                const double sq = x * x;
                return x / std::sqrt(std::sqrt(1.0 + sq * sq));
            }
            return fastTanh(x);
        }

        void initTable() {
            tubeIdle = std::tanh(kBias);
            for (int m = 0; m < 4; ++m) {
                const double lo = kSlopeMin[static_cast<size_t>(m)];
                const double hi = kSlopeMax[static_cast<size_t>(m)];
                for (int d = 0; d <= kSteps; ++d) {
                    const double slope = lo + ((hi - lo) * static_cast<double>(d)) / static_cast<double>(kSteps);
                    double power = 0.0;
                    double mean = 0.0;
                    for (int i = 0; i < 128; ++i) {
                        const double y = transfer(slope * std::sin(kTwoPi * static_cast<double>(i) / 128.0), m);
                        power += (y * y) / 128.0;
                        mean += y / 128.0;
                    }
                    gains[static_cast<size_t>(m)][static_cast<size_t>(d)] =
                        std::sqrt(2.0) / std::sqrt(std::max(1e-12, power - mean * mean));
                }
            }
        }

        void prepare(double drive, int mode, double step, bool first) {
            if (!first && settled == mode && drive == lastDrive)
                return;
            lastDrive = drive;
            const double pos = drive * kSteps;
            const int idx = std::min(kSteps - 1, std::max(0, static_cast<int>(std::floor(pos))));
            const double rem = 1.0 - weights[static_cast<size_t>(mode)];
            const double frac = (rem > step) ? (step / rem) : 1.0;
            for (int m = 0; m < 4; ++m) {
                const size_t mu = static_cast<size_t>(m);
                const double target = (m == mode) ? 1.0 : 0.0;
                weights[mu] = (first || frac == 1.0) ? target : (weights[mu] + frac * (target - weights[mu]));
                slopes[mu] = 0.5 * (kSlopeMin[mu] + drive * (kSlopeMax[mu] - kSlopeMin[mu]));
                const double g0 = gains[mu][static_cast<size_t>(idx)];
                const double g1 = gains[mu][static_cast<size_t>(idx + 1)];
                levels[mu] = weights[mu] * (g0 + (pos - idx) * (g1 - g0));
            }
            settled = (weights[static_cast<size_t>(mode)] == 1.0) ? mode : -1;
            brightnessLoss = 0.1 * weights[1] + 0.58 * weights[2] + 0.86 * weights[3];
        }

        double process(double x) const {
            if (settled >= 0) {
                const size_t s = static_cast<size_t>(settled);
                return levels[s] * transfer(slopes[s] * x, settled);
            }
            double val = 0.0;
            for (int m = 0; m < 4; ++m) {
                const size_t mu = static_cast<size_t>(m);
                if (weights[mu] > 0.0)
                    val += levels[mu] * transfer(slopes[mu] * x, m);
            }
            return val;
        }
    };

    struct Channel {
        Oversampler2x host;
        Oversampler2x inner;
        std::array<double, kLatency> dry{};
        double driveBand = 0.0;
        double dcRate = 0.0;
        int cursor = 0;
        double bass = 0.0;
        double emphasis = 0.0;
        double s1 = 0.0;
        double s2 = 0.0;
        double dc = 0.0;
        double railBias = 0.0;

        void setup(double sr) {
            const double pole = std::tan((kPi * 1900.0) / sr);
            driveBand = pole / (1.0 + pole);
            dcRate = 1.0 - std::exp((-kTwoPi * 10.0) / sr);
            reset();
        }

        double lowCut(double x, double coeff, double amount) {
            bass += coeff * (x - bass);
            return x - amount * bass;
        }

        double colorPair(double x, const ColorStage &color) {
            const double even = inner.up(x);
            return inner.down(color.process(even), color.process(inner.odd));
        }

        double wet(double x, const ColorStage &color, double a1, double a2, double a3) {
            const double inc = driveBand * (x - emphasis);
            const double lowBand = emphasis + inc;
            emphasis = lowBand + inc;
            const double pre = x + color.brightnessLoss * (lowBand - x);
            const double even = host.up(pre);
            const double y = host.down(colorPair(even, color), colorPair(host.odd, color));
            const double delta = y - s2;
            const double band = a1 * s1 + a2 * delta;
            const double low = s2 + a2 * s1 + a3 * delta;
            s1 = 2.0 * band - s1;
            s2 = 2.0 * low - s2;
            return low;
        }

        double output(double input, double wetSig, double mix, double level) {
            const double aligned = dry[static_cast<size_t>(cursor)];
            dry[static_cast<size_t>(cursor)] = input;
            cursor = (cursor + 1) % kLatency;
            dc += dcRate * (wetSig - dc);
            const double dryVolts = level * (1.0 - mix) * aligned;
            const double wetVolts = level * mix * (wetSig - dc);
            const double attainable = clampVal(dryVolts, -5.0, 5.0) + wetVolts;
            const double corrLim = 5.0 * mix;
            const double corr = clampVal(railBias, -corrLim, corrLim);
            const double out = clampVal(dryVolts + wetVolts - corr, -5.0, 5.0);
            railBias = clampVal(corr + dcRate * (out - attainable), -corrLim, corrLim);
            return std::abs(out) < 1e-30 ? 0.0 : out;
        }

        void clearQuiet() {
            bass = flushTiny(bass);
            emphasis = flushTiny(emphasis);
            if (std::abs(s1) < 1e-24 && std::abs(s2) < 1e-24)
                s1 = s2 = 0.0;
            dc = flushTiny(dc);
            railBias = flushTiny(railBias);
        }

        void reset() {
            dry.fill(0.0);
            host.reset();
            inner.reset();
            cursor = 0;
            bass = emphasis = s1 = s2 = dc = railBias = 0.0;
        }
    };

    ColorStage m_color;
    std::array<Channel, 2> m_ch{};
    std::array<DrumSlew, 6> m_slews{};
    DrumSlew m_lowPoleSlew;
    DrumSlew m_lowAmtSlew;
    double m_powerCoeff, m_compAtk, m_compRel, m_gateEnvCoeff, m_gateAtk, m_gateRel, m_modeStep;
    double m_rmsPower = 0.0;
    double m_reduction = 0.0;
    double m_gatePower = 0.0;
    double m_gateGain = 1.0;
    double m_lastStrength = -1.0;
    double m_kneeFloorPower = 0.0;
    double m_compSlope = 0.0;
    double m_makeupGain = 1.0;
    double m_lastCut = -1.0;
    double m_a1 = 0.0, m_a2 = 0.0, m_a3 = 0.0;
    bool m_inRConnected = false;
    bool m_scConnected = false;
    bool m_first = true;
};

// ---------------------------------------------------------------------------
// CRUSH - Stereo Bitcrusher & Sample-Rate Decimator (Exact eurorack-js DSP)
// ---------------------------------------------------------------------------
class CrushModule : public CoreModuleBase {
public:
    CrushModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("crush"), ui, false, sr, bs),
          m_smoothing(-std::expm1(-1.0 / (0.008 * sr))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    static double quantize(double volts, double halfLevels) {
        const double mag = std::round((std::abs(volts) / 5.0) * halfLevels);
        const double sgn = (volts > 0.0) ? 1.0 : ((volts < 0.0) ? -1.0 : 0.0);
        return sgn * (mag / halfLevels) * 5.0;
    }

    void process() override {
        const double bits = clampVal(param(QStringLiteral("bits")), 0.0, 1.0);
        const double rate = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double targetMix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double tone = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double bitDepth = 2.0 + bits * 14.0; // 0 = 2-bit crushed, 1 = 16-bit clean
        const double targetLevels = std::pow(2.0, bitDepth) * 0.5;
        const double targetReduction = 1.0 + rate * 63.0;
        const double cutoff = std::min(sr * 0.45, 150.0 * std::pow(120.0, tone));
        const double targetPole = (tone >= 1.0) ? 0.0 : std::exp(-kTwoPi * cutoff / sr);

        if (!m_initialized) {
            m_pole = targetPole;
            m_halfLevels = targetLevels;
            m_rateReduction = targetReduction;
            m_mix = targetMix;
            m_initialized = true;
        }

        double peakLevel = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double xL = finiteOr(inL[i]);
            const double xR = finiteOr(inR[i]);

            m_halfLevels += m_smoothing * (targetLevels - m_halfLevels);
            m_rateReduction += m_smoothing * (targetReduction - m_rateReduction);
            if (std::abs(targetReduction - m_rateReduction) < 1e-7)
                m_rateReduction = targetReduction;
            m_mix += m_smoothing * (targetMix - m_mix);

            m_sampleCounter += 1.0;
            if (m_sampleCounter >= m_rateReduction) {
                m_holdL = xL;
                m_holdR = xR;
                m_sampleCounter -= m_rateReduction;
            }

            const double crushedL = quantize(m_holdL, m_halfLevels);
            const double crushedR = quantize(m_holdR, m_halfLevels);

            m_pole += m_smoothing * (targetPole - m_pole);
            if (std::abs(targetPole - m_pole) < 1e-8)
                m_pole = targetPole;
            m_l1 = crushedL + m_pole * (m_l1 - crushedL);
            m_l2 = m_l1 + m_pole * (m_l2 - m_l1);
            m_r1 = crushedR + m_pole * (m_r1 - crushedR);
            m_r2 = m_r1 + m_pole * (m_r2 - m_r1);

            const double yL = softLimitVoltage(xL * (1.0 - m_mix) + m_l2 * m_mix, 5.0);
            const double yR = softLimitVoltage(xR * (1.0 - m_mix) + m_r2 * m_mix, 5.0);
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peakLevel = std::max(peakLevel, std::max(std::abs(yL), std::abs(yR)));
        }

        m_leds[QStringLiteral("active")] = std::min(1.0, peakLevel / 5.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_holdL = m_holdR = m_sampleCounter = 0.0;
        m_l1 = m_l2 = m_r1 = m_r2 = 0.0;
        m_initialized = false;
    }

private:
    double m_smoothing;
    double m_pole = 0.0;
    double m_halfLevels = 128.0;
    double m_rateReduction = 1.0;
    double m_mix = 0.5;
    double m_holdL = 0.0;
    double m_holdR = 0.0;
    double m_sampleCounter = 0.0;
    double m_l1 = 0.0, m_l2 = 0.0, m_r1 = 0.0, m_r2 = 0.0;
    bool m_initialized = false;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// STRIP - Console Channel Strip (2x Quintic Valve Preamp + Series 3-Band EQ)
// ---------------------------------------------------------------------------
class StripModule : public CoreModuleBase {
public:
    StripModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("strip"), ui, false, sr, bs),
          m_midSpan(std::log(4000.0 / 150.0)),
          m_hzToRad(kTwoPi / sr),
          m_lowCos(std::cos(80.0 * m_hzToRad)),
          m_lowSin(std::sin(80.0 * m_hzToRad)),
          m_highCos(std::cos(std::min(8000.0, 0.45 * sr) * m_hzToRad)),
          m_highSin(std::sin(std::min(8000.0, 0.45 * sr) * m_hzToRad)),
          m_dcRate(1.0 - std::exp(-10.0 * m_hzToRad)) {
        const double preWarp = std::tan((kPi * 2300.0) / sr);
        m_prePole = preWarp / (1.0 + preWarp);
        initValveCalibration();
        for (auto &s : m_slews)
            s.setup(sr, 8.0);
    }

    static double valve(double x) {
        const double u = clampVal(x, -1.0, 1.0);
        return u * (1.0 + u * u * (-2.0 / 3.0 + (u * u) / 5.0));
    }

    double preamp(double x, double color) const {
        return x + color * (m_colorGain * (valve(0.43 * x + 0.12) - m_idle) - x);
    }

    void process() override {
        const double gainTarget = clampVal(param(QStringLiteral("gain")), 0.0, 1.0);
        const double hpTarget = clampVal(param(QStringLiteral("hpf")), 20.0, 300.0);
        const double lowTarget = clampVal(param(QStringLiteral("low")), -12.0, 12.0);
        const double freqTarget = clampVal(param(QStringLiteral("midFreq")), 0.0, 1.0);
        const double midTarget = clampVal(param(QStringLiteral("midGain")), -12.0, 12.0);
        const double highTarget = clampVal(param(QStringLiteral("high")), -12.0, 12.0);

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *gainCv = m_inputs[QStringLiteral("gainCV")].data();
        const float *midCv = m_inputs[QStringLiteral("midFreqCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double level = clampVal(m_slews[0].process(gainTarget) + finiteOr(gainCv[i]) / 5.0, 0.0, 1.0);
            const double cleanGain = 0.25 + 0.75 * std::min(1.0, level / 0.45);
            const double color = std::max(0.0, (level - 0.45) / 0.55);
            const double x = clampVal(finiteOr(in[i]), -5.0, 5.0) * cleanGain;

            const double inc = m_prePole * (x - m_preBass);
            const double lowBand = m_preBass + inc;
            m_preBass = flushTiny(lowBand + inc);
            const double bright = 0.75 * color * (x - lowBand);
            const double aligned = m_brightness[static_cast<size_t>(m_brightIdx)];
            m_brightness[static_cast<size_t>(m_brightIdx)] = bright * (1.0 - 0.4 * color);
            m_brightIdx = (m_brightIdx + 1) % Oversampler2x::kLatency;

            const double even = m_fir.up(x - bright);
            double value = aligned + m_fir.down(preamp(even, color), preamp(m_fir.odd, color));

            const double cutoff = m_slews[1].process(hpTarget);
            if (cutoff != m_prevHp) {
                const double w = m_hzToRad * cutoff;
                const double c = std::cos(w);
                const double alpha = std::sin(w) * (1.0 / std::sqrt(2.0));
                m_hp.setCoeffs((1.0 + c) * 0.5, -1.0 - c, (1.0 + c) * 0.5, 1.0 + alpha, -2.0 * c, 1.0 - alpha);
                m_prevHp = cutoff;
            }
            const double lg = m_slews[2].process(lowTarget);
            const double hg = m_slews[5].process(highTarget);
            if (lg != m_prevLow) {
                m_low.setShelf(lg, m_lowCos, m_lowSin, false);
                m_prevLow = lg;
            }
            if (hg != m_prevHigh) {
                m_high.setShelf(hg, m_highCos, m_highSin, true);
                m_prevHigh = hg;
            }

            const double center = clampVal(
                m_slews[3].process(freqTarget) + (finiteOr(midCv[i]) * std::log(2.0)) / m_midSpan, 0.0, 1.0);
            const double mg = m_slews[4].process(midTarget);
            if (center != m_prevMid || mg != m_prevMidGain) {
                if (center != m_prevMid) {
                    const double hz = std::min(0.45 * sr, 150.0 * std::exp(m_midSpan * center));
                    m_midG = std::tan((kPi * hz) / sr);
                    m_prevMid = center;
                }
                if (mg != m_prevMidGain) {
                    const double amp = std::pow(10.0, mg / 40.0);
                    const double q = 0.65 + (1.7 * std::abs(mg)) / 12.0;
                    m_midDamping = 1.0 / (amp * q);
                    m_midBandGain = (amp * amp - 1.0) * m_midDamping;
                    m_prevMidGain = mg;
                }
                m_midA1 = 1.0 / (1.0 + m_midG * (m_midG + m_midDamping));
                m_midA2 = m_midG * m_midA1;
                m_midA3 = m_midG * m_midA2;
            }

            const double midIn = m_low.process(m_hp.process(value));
            const double diff = midIn - m_midInt2;
            const double band = m_midA1 * m_midInt1 + m_midA2 * diff;
            const double lowMid = m_midInt2 + m_midA2 * m_midInt1 + m_midA3 * diff;
            m_midInt1 = 2.0 * band - m_midInt1;
            m_midInt2 = 2.0 * lowMid - m_midInt2;
            if (std::abs(m_midInt1) < 1e-24 && std::abs(m_midInt2) < 1e-24)
                m_midInt1 = m_midInt2 = 0.0;

            value = m_high.process(midIn + m_midBandGain * band);
            m_dc = flushTiny(m_dc + m_dcRate * (value - m_dc));
            const double raw = value - m_dc;
            const double y = flushTiny(clampVal(raw - m_railBias, -5.0, 5.0));
            m_railBias = flushTiny(m_railBias + m_dcRate * (y - raw));
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(y));
        }

        m_leds[QStringLiteral("peak")] = clampVal(peak / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_fir.reset();
        m_brightness.fill(0.0);
        m_preBass = 0.0;
        m_brightIdx = 0;
        m_hp.reset();
        m_low.reset();
        m_high.reset();
        m_midInt1 = m_midInt2 = 0.0;
        m_dc = m_railBias = 0.0;
        m_prevHp = m_prevLow = m_prevMid = m_prevMidGain = m_prevHigh = -1e9;
        for (auto &s : m_slews)
            s.reset();
    }

private:
    void initValveCalibration() {
        m_idle = valve(0.12);
        double power = 0.0;
        double mean = 0.0;
        for (int i = 0; i < 128; ++i) {
            const double y = valve(0.86 * std::sin(kTwoPi * static_cast<double>(i) / 128.0) + 0.12) - m_idle;
            mean += y / 128.0;
            power += (y * y) / 128.0;
        }
        m_colorGain = std::sqrt(2.0) / std::sqrt(std::max(1e-12, power - mean * mean));
    }

    Oversampler2x m_fir;
    std::array<double, Oversampler2x::kLatency> m_brightness{};
    std::array<DrumSlew, 6> m_slews{};
    DynBiquad m_hp, m_low, m_high;
    double m_midSpan, m_hzToRad, m_lowCos, m_lowSin, m_highCos, m_highSin, m_dcRate;
    double m_prePole = 0.0;
    double m_idle = 0.0;
    double m_colorGain = 1.0;
    double m_preBass = 0.0;
    int m_brightIdx = 0;
    double m_dc = 0.0, m_railBias = 0.0;
    double m_prevHp = -1e9, m_prevLow = -1e9, m_prevMid = -1e9, m_prevMidGain = -1e9, m_prevHigh = -1e9;
    double m_midInt1 = 0.0, m_midInt2 = 0.0;
    double m_midG = 0.0, m_midDamping = 1.0, m_midBandGain = 0.0;
    double m_midA1 = 1.0, m_midA2 = 0.0, m_midA3 = 0.0;
};

// ---------------------------------------------------------------------------
// TRANSIENT GATE - Dual-Follower Gate + Transient Punch + 8x ADAA1 Limiter
// ---------------------------------------------------------------------------
class TgateModule : public CoreModuleBase {
public:
    static constexpr double kKnee = 2.5;
    static constexpr double kWidth = 5.0;
    static constexpr double kTiny = 1e-14;

    TgateModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("tgate"), ui, false, sr, bs),
          m_useThird(sr < 88200),
          m_alignedLen(m_useThird ? (Oversampler2x::kLatency * 7 / 4) : (Oversampler2x::kLatency * 3 / 2)),
          m_aligned(static_cast<size_t>(m_alignedLen), 0.0),
          m_headroomHist(static_cast<size_t>(m_alignedLen), 1.0),
          m_slew(-std::expm1(-1.0 / (0.008 * sr))),
          m_opening(-std::expm1(-1.0 / (0.00036 * sr))),
          m_peakFall(std::exp(-1.0 / (0.0018 * sr))),
          m_slowCoeff(-std::expm1(-1.0 / (0.011 * sr))),
          m_dcCoeff(-std::expm1((-kTwoPi * 10.0) / sr)) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("key"))
            m_keyConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("key"))
            m_keyConnected = false;
    }

    static double kneeResidual(double x) {
        const double mag = std::abs(x);
        if (mag <= kKnee) return 0.0;
        const double sgn = (x > 0.0) ? 1.0 : ((x < 0.0) ? -1.0 : 0.0);
        if (mag >= kKnee + kWidth) return sgn * 5.0 - x;
        const double ex = mag - kKnee;
        return (-sgn * ex * ex) / (2.0 * kWidth);
    }

    static double integral(double x) {
        const double ex = std::abs(x) - kKnee;
        if (ex <= 0.0) return 0.0;
        if (ex < kWidth) return -(ex * ex * ex) / (6.0 * kWidth);
        const double beyond = ex - kWidth;
        return (-kWidth * kWidth) / 6.0 - 0.5 * beyond * (kWidth + beyond);
    }

    double adaa(double x) {
        const double next = integral(x);
        const double delta = x - m_last;
        const double out = (std::abs(delta) < 1e-5)
            ? kneeResidual(0.5 * (m_last + x))
            : ((next - m_lastIntegral) / delta);
        m_last = x;
        m_lastIntegral = next;
        return out;
    }

    double residualPair(double x) {
        if (!m_useThird) return adaa(x);
        const double even = m_third.up(x);
        return m_third.down(adaa(even), adaa(m_third.odd));
    }

    double residualFour(double x) {
        const double even = m_second.up(x);
        return m_second.down(residualPair(even), residualPair(m_second.odd));
    }

    void process() override {
        const double sr = static_cast<double>(m_sampleRate);
        const double thrDb = clampVal(param(QStringLiteral("threshold")), -60.0, 0.0);
        const double holdMs = clampVal(param(QStringLiteral("hold")), 1.0, 120.0);
        const double relMs = clampVal(param(QStringLiteral("release")), 10.0, 500.0);
        const double punchVal = clampVal(param(QStringLiteral("punch")), 0.0, 1.0);
        const double rangeDb = clampVal(param(QStringLiteral("range")), -60.0, 0.0);

        const double targets[5] = {
            5.0 * dbToLinear(thrDb),
            holdMs * 0.001 * sr,
            -std::expm1(-6.907755 / (sr * 0.001 * relMs)),
            punchVal,
            dbToLinear(rangeDb),
        };
        if (!m_initialized) {
            for (int j = 0; j < 5; ++j)
                m_state[static_cast<size_t>(j)] = targets[j];
            m_gain = m_state[4];
            m_initialized = true;
        }

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *key = m_inputs[QStringLiteral("key")].data();
        float *out = m_outputs[QStringLiteral("out")].data();
        float *gateOut = m_outputs[QStringLiteral("gateOut")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            for (int j = 0; j < 5; ++j)
                m_state[static_cast<size_t>(j)] += m_slew * (targets[j] - m_state[static_cast<size_t>(j)]);

            const double sample = clampVal(finiteOr(in[i]), -20.0, 20.0);
            const double mag = std::abs(m_keyConnected ? clampVal(finiteOr(key[i]), -10.0, 10.0) : sample);
            m_fast = std::max(mag, m_fast * m_peakFall);
            m_slow += m_slowCoeff * (mag - m_slow);
            if (m_fast < kTiny) m_fast = 0.0;
            if (m_slow < kTiny) m_slow = 0.0;

            if (!m_open && m_fast >= m_state[0]) {
                m_open = true;
                m_punchSamples = std::max(1, static_cast<int>(std::llround(sr * 0.001 * (2.0 + 13.0 * m_state[3]))));
                m_punchLeft = m_punchSamples;
                const double trans = clampVal((m_fast - m_slow) / std::max(m_fast, 0.001), 0.0, 1.0);
                m_accent = (dbToLinear(12.0 * m_state[3]) - 1.0) * trans;
            }
            if (m_open) {
                if (m_fast >= m_state[0] * 0.75)
                    m_holdLeft = static_cast<int>(std::llround(m_state[1]));
                else if (m_holdLeft > 0)
                    --m_holdLeft;
                else
                    m_open = false;
            }

            const double floorG = m_state[4];
            m_gain += (m_open ? m_opening : m_state[2]) * ((m_open ? 1.0 : floorG) - m_gain);
            double boost = 1.0;
            if (m_punchLeft > 0) {
                const double amt = static_cast<double>(m_punchLeft--) / static_cast<double>(m_punchSamples);
                boost += m_accent * amt * amt;
            }

            const double driven = sample * m_gain * boost;
            const double headroom = 1.0 - 0.38 * (1.0 - 1.0 / (1.0 + 5.0 * (boost - 1.0)));
            const double even = m_first.up(driven / headroom);
            const double residual = m_first.down(residualFour(even), residualFour(m_first.odd));
            const double shaped = m_aligned[static_cast<size_t>(m_write)]
                                  + m_headroomHist[static_cast<size_t>(m_write)] * residual;
            m_headroomHist[static_cast<size_t>(m_write)] = headroom;
            m_aligned[static_cast<size_t>(m_write)] = driven;
            m_write = (m_write + 1) % m_alignedLen;

            const double centered = clampVal(shaped - m_dc, -5.0, 5.0);
            const double delivered = (std::abs(centered) < kTiny) ? 0.0 : centered;
            out[i] = static_cast<float>(delivered);
            m_dc += m_dcCoeff * delivered;
            if (std::abs(m_dc) < kTiny) m_dc = 0.0;
            gateOut[i] = m_open ? 10.0f : 0.0f;
        }

        m_leds[QStringLiteral("open")] = m_open ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_initialized = m_open = false;
        m_fast = m_slow = m_accent = m_gain = m_dc = m_last = m_lastIntegral = 0.0;
        m_holdLeft = m_punchLeft = m_punchSamples = m_write = 0;
        std::fill(m_aligned.begin(), m_aligned.end(), 0.0);
        std::fill(m_headroomHist.begin(), m_headroomHist.end(), 1.0);
        m_first.reset();
        m_second.reset();
        m_third.reset();
    }

private:
    Oversampler2x m_first, m_second, m_third;
    bool m_useThird;
    int m_alignedLen;
    std::vector<double> m_aligned;
    std::vector<double> m_headroomHist;
    std::array<double, 5> m_state{};
    double m_slew, m_opening, m_peakFall, m_slowCoeff, m_dcCoeff;
    bool m_initialized = false;
    bool m_keyConnected = false;
    bool m_open = false;
    double m_fast = 0.0, m_slow = 0.0, m_accent = 0.0, m_gain = 0.0, m_dc = 0.0;
    double m_last = 0.0, m_lastIntegral = 0.0;
    int m_holdLeft = 0, m_punchLeft = 0, m_punchSamples = 0, m_write = 0;
};

// ---------------------------------------------------------------------------
// COMP - Studio Stereo Bus Compressor / Limiter / Vari-Mu
// ---------------------------------------------------------------------------
class CompModule : public CoreModuleBase {
public:
    CompModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("comp"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.08))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
        else if (port == QStringLiteral("sidechain"))
            m_scConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
        else if (port == QStringLiteral("sidechain"))
            m_scConnected = false;
    }

    void process() override {
        const double threshKnob = clampVal(param(QStringLiteral("threshold")), 0.0, 1.0);
        const double ratioKnob = clampVal(param(QStringLiteral("ratio")), 0.0, 1.0);
        const double atkKnob = clampVal(param(QStringLiteral("attack")), 0.0, 1.0);
        const double relKnob = clampVal(param(QStringLiteral("release")), 0.0, 1.0);
        const double makeupKnob = clampVal(param(QStringLiteral("makeup")), 0.0, 1.0);
        const double detTrimGain = dbToLinear(clampVal(param(QStringLiteral("detectorTrim")), -18.0, 18.0));
        const double scfKnob = clampVal(param(QStringLiteral("sideFilter")), 0.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));
        const int color = static_cast<int>(clampVal(std::round(param(QStringLiteral("color"))), 0.0, 3.0));
        const bool peakDet = param(QStringLiteral("detector")) >= 0.5;
        const int filtMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("filterMode"))), 0.0, 2.0));
        const bool bypass = param(QStringLiteral("bypass")) >= 0.5;

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *sc = m_inputs[QStringLiteral("sidechain")].data();
        const float *thrCv = m_inputs[QStringLiteral("thresholdCV")].data();
        const float *atkCv = m_inputs[QStringLiteral("attackCV")].data();
        const float *relCv = m_inputs[QStringLiteral("releaseCV")].data();
        const float *makCv = m_inputs[QStringLiteral("makeupCV")].data();
        const float *fltCv = m_inputs[QStringLiteral("filterCV")].data();

        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();
        float *envOut = m_outputs[QStringLiteral("env")].data();
        float *grOut = m_outputs[QStringLiteral("gr")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const bool isLimitMode = (mode == 1);
        const bool isVariMu = (mode == 2);
        const double ratio = isLimitMode ? 20.0 : expMap(ratioKnob, 1.0, 20.0);
        const double kneeDb = isLimitMode ? 0.0 : 6.0;
        const double rmsCoef = std::exp(-1.0 / (sr * 0.01));
        double peakOut = 0.0;
        double peakGr = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double xL = finiteOr(inL[i]);
            const double xR = finiteOr(inR[i]);

            double scSig = m_scConnected ? finiteOr(sc[i]) : (0.5 * (xL + xR));
            const double scHz = expMap(clampVal(scfKnob + finiteOr(fltCv[i]) * 0.1, 0.0, 1.0), 30.0, 4000.0);
            if (filtMode == 1)
                scSig = m_scSvf.process(scSig, scHz, 0.707, sr).hp;
            else if (filtMode == 2)
                scSig = m_scSvf.process(scSig, scHz, 0.707, sr).lp;

            const double detMag = std::abs(scSig * detTrimGain);
            double detLevel = detMag;
            if (!peakDet) {
                m_env = rmsCoef * m_env + (1.0 - rmsCoef) * (detMag * detMag);
                detLevel = std::sqrt(std::max(0.0, m_env));
            }
            const double levelDb = 20.0 * std::log10(std::max(detLevel, 1e-5) / 5.0);
            const double thrDb = clampVal((-36.0 + threshKnob * 36.0) + finiteOr(thrCv[i]) * 6.0, -48.0, 6.0);

            double targetGrDb = 0.0;
            const double ratioFactor = 1.0 - 1.0 / std::max(1.0, ratio);
            if (ratioFactor > 0.0) {
                const double over = levelDb - thrDb;
                if (isVariMu) {
                    const double posOver = std::max(0.0, over);
                    targetGrDb = ratioFactor * (posOver + 9.0 * std::expm1(-posOver / 9.0));
                } else if (kneeDb <= 0.0) {
                    targetGrDb = over > 0.0 ? over * ratioFactor : 0.0;
                } else if (over > -kneeDb * 0.5) {
                    if (over >= kneeDb * 0.5) {
                        targetGrDb = over * ratioFactor;
                    } else {
                        const double kp = over + kneeDb * 0.5;
                        targetGrDb = (kp * kp / (2.0 * kneeDb)) * ratioFactor;
                    }
                }
            }

            double atkMs = expMap(clampVal(atkKnob + finiteOr(atkCv[i]) / 10.0, 0.0, 1.0), 0.1, 100.0);
            if (isLimitMode)
                atkMs = std::min(atkMs, 1.0);
            const double relMs = expMap(clampVal(relKnob + finiteOr(relCv[i]) / 10.0, 0.0, 1.0), 10.0, 4000.0);
            const double aCoeff = std::exp(-1.0 / (std::max(0.0001, atkMs * 0.001) * sr));
            const double rCoeff = std::exp(-1.0 / (std::max(0.001, relMs * 0.001) * sr));
            const double grCoeff = targetGrDb > m_grDb ? aCoeff : rCoeff;
            m_grDb = grCoeff * m_grDb + (1.0 - grCoeff) * targetGrDb;

            const double makeupDb = clampVal((-12.0 + makeupKnob * 30.0) + finiteOr(makCv[i]) * 6.0, -24.0, 24.0);
            const double totalGain = dbToLinear(makeupDb - m_grDb);

            double yL = xL;
            double yR = xR;
            if (!bypass) {
                double wetL = xL * totalGain;
                double wetR = xR * totalGain;
                if (color == 2 || color == 3 || isVariMu) {
                    const double sat = (color == 3 || isVariMu) ? 0.35 : 0.2;
                    wetL = std::tanh((wetL / 5.0) * (1.0 + sat)) * 5.0 / (1.0 + sat * 0.6);
                    wetR = std::tanh((wetR / 5.0) * (1.0 + sat)) * 5.0 / (1.0 + sat * 0.6);
                }
                yL = softLimitVoltage(linearInterpolate(xL, wetL, mix), 5.0);
                yR = softLimitVoltage(linearInterpolate(xR, wetR, mix), 5.0);
            }

            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            envOut[i] = static_cast<float>(clampVal(detLevel / 5.0, 0.0, 1.0) * 10.0);
            grOut[i] = static_cast<float>(clampVal(m_grDb / 24.0, 0.0, 1.0) * 10.0);
            peakOut = std::max(peakOut, std::max(std::abs(yL), std::abs(yR)));
            peakGr = std::max(peakGr, m_grDb);
        }

        m_leds[QStringLiteral("level")] =
            clampVal(std::max(peakOut / 5.0, m_leds[QStringLiteral("level")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("gainReduction")] = bypass ? 0.0 : clampVal(peakGr / 24.0, 0.0, 1.0);
        m_leds[QStringLiteral("limit")] = peakGr > 10.0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_env = 0.0;
        m_grDb = 0.0;
        m_scSvf.reset();
    }

private:
    DrumSvf m_scSvf;
    double m_ledDecay;
    double m_env = 0.0;
    double m_grDb = 0.0;
    bool m_inRConnected = false;
    bool m_scConnected = false;
};

} // namespace

void appendDynamicsModules(QList<ModuleDefinition> &out) {
    // FOLD
    {
        UiContract ui;
        ui.knobs = {
            makeKnob(QStringLiteral("fold"), QStringLiteral("Fold"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("sym"), QStringLiteral("Sym"), -1.0, 1.0, 0.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("foldCV"), QStringLiteral("Fold"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("symCV"), QStringLiteral("Sym"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("fold");
        def.name = QStringLiteral("FOLD");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<FoldModule>(ui, sr, bs); };
        out.append(def);
    }

    // SAT
    {
        UiContract ui;
        ui.leds = {QStringLiteral("peak")};
        ui.knobs = {
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("bias"), QStringLiteral("Bias"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("output"), QStringLiteral("Out"), -12.0, 6.0, 0.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Tube"), QStringLiteral("Tape"), QStringLiteral("OD")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("In L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("Out L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("sat");
        def.name = QStringLiteral("SAT");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SatModule>(ui, sr, bs); };
        out.append(def);
    }

    // WARM
    {
        UiContract ui;
        ui.leds = {QStringLiteral("gr")};
        ui.knobs = {
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drive"), 0.0, 1.0, 0.25, 0.0, true),
            makeKnob(QStringLiteral("comp"), QStringLiteral("Comp"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("hiCut"), QStringLiteral("HiCut"), 0.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("gate"), QStringLiteral("Gate"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("outLvl"), QStringLiteral("Lvl"), 0.0, 1.0, 0.8, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("distType"), QStringLiteral("Color"), 0.0, {0.0, 1.0, 2.0, 3.0},
                       {QStringLiteral("Boost"), QStringLiteral("Tube"), QStringLiteral("Fuzz"), QStringLiteral("Sqr")}),
            makeSwitch(QStringLiteral("loCut"), QStringLiteral("LoCut"), 0.0, {0.0, 1.0, 2.0, 3.0, 4.0},
                       {QStringLiteral("Off"), QStringLiteral("40"), QStringLiteral("80"), QStringLiteral("150"), QStringLiteral("300")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("sidechain"), QStringLiteral("Key"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("driveCV"), QStringLiteral("Drv"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("hiCutCV"), QStringLiteral("HiC"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("mixCV"), QStringLiteral("Mix"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("warm");
        def.name = QStringLiteral("WARM");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<WarmModule>(ui, sr, bs); };
        out.append(def);
    }

    // CRUSH
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("bits"), QStringLiteral("Bits"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.0),
            makeKnob(QStringLiteral("tone"), QStringLiteral("Tone"), 0.0, 1.0, 1.0),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 0.5),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("In L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("Out L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("crush");
        def.name = QStringLiteral("CRUSH");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<CrushModule>(ui, sr, bs); };
        out.append(def);
    }

    // STRIP
    {
        UiContract ui;
        ui.leds = {QStringLiteral("peak")};
        ui.knobs = {
            makeKnob(QStringLiteral("gain"), QStringLiteral("Gain"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("hpf"), QStringLiteral("HP"), 20.0, 300.0, 20.0, 0.0, true),
            makeKnob(QStringLiteral("low"), QStringLiteral("Low"), -12.0, 12.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("midFreq"), QStringLiteral("MidF"), 0.0, 1.0, 0.2580539, 0.0, true),
            makeKnob(QStringLiteral("midGain"), QStringLiteral("Mid"), -12.0, 12.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("high"), QStringLiteral("High"), -12.0, 12.0, 0.0, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("in"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("gainCV"), QStringLiteral("Gain"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("midFreqCV"), QStringLiteral("MidF"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("strip");
        def.name = QStringLiteral("STRIP");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<StripModule>(ui, sr, bs); };
        out.append(def);
    }

    // TRANSIENT GATE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("open")};
        ui.knobs = {
            makeKnob(QStringLiteral("threshold"), QStringLiteral("Thrs"), -60.0, 0.0, -24.0, 0.0, true),
            makeKnob(QStringLiteral("hold"), QStringLiteral("Hold"), 1.0, 120.0, 20.0, 0.0, true),
            makeKnob(QStringLiteral("release"), QStringLiteral("Rel"), 10.0, 500.0, 80.0, 0.0, true),
            makeKnob(QStringLiteral("punch"), QStringLiteral("Pnch"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("range"), QStringLiteral("Rng"), -60.0, 0.0, -60.0, 0.0, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("in"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("key"), QStringLiteral("Key"), SignalType::Any, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("gateOut"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("tgate");
        def.name = QStringLiteral("TRANSIENT GATE");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<TgateModule>(ui, sr, bs); };
        out.append(def);
    }

    // COMP
    {
        UiContract ui;
        ui.leds = {QStringLiteral("level"), QStringLiteral("gainReduction"), QStringLiteral("limit")};
        ui.knobs = {
            makeKnob(QStringLiteral("threshold"), QStringLiteral("Thrs"), 0.0, 1.0, 2.0 / 3.0, 0.0, true),
            makeKnob(QStringLiteral("ratio"), QStringLiteral("Rat"), 0.0, 1.0, 0.4627564, 0.0, true),
            makeKnob(QStringLiteral("attack"), QStringLiteral("Atk"), 0.0, 1.0, 2.0 / 3.0, 0.0, true),
            makeKnob(QStringLiteral("release"), QStringLiteral("Rel"), 0.0, 1.0, 0.5372436, 0.0, true),
            makeKnob(QStringLiteral("makeup"), QStringLiteral("Make"), 0.0, 1.0, 0.4, 0.0, true),
            makeKnob(QStringLiteral("detectorTrim"), QStringLiteral("Det"), -18.0, 18.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("sideFilter"), QStringLiteral("SCF"), 0.0, 1.0, 0.299052, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("color"), QStringLiteral("Clr"), 0.0, {0.0, 1.0, 2.0, 3.0},
                       {QStringLiteral("Flw"), QStringLiteral("Cln"), QStringLiteral("DBX"), QStringLiteral("Mu")}),
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Cmp"), QStringLiteral("Lim"), QStringLiteral("Mu")}),
            makeSwitch(QStringLiteral("detector"), QStringLiteral("Det"), 0.0, {0.0, 1.0},
                       {QStringLiteral("RMS"), QStringLiteral("Pk")}),
            makeSwitch(QStringLiteral("filterMode"), QStringLiteral("Flt"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Off"), QStringLiteral("HP"), QStringLiteral("LP")}),
            makeSwitch(QStringLiteral("bypass"), QStringLiteral("Byp"), 0.0, {0.0, 1.0},
                       {QStringLiteral("On"), QStringLiteral("Byp")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("L"), SignalType::Audio, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("R"), SignalType::Audio, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("sidechain"), QStringLiteral("SC"), SignalType::Audio, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("thresholdCV"), QStringLiteral("Thr"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("attackCV"), QStringLiteral("Atk"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("releaseCV"), QStringLiteral("Rel"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("makeupCV"), QStringLiteral("Mak"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("filterCV"), QStringLiteral("Flt"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -10.0, 10.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -10.0, 10.0),
            makePort(QStringLiteral("env"), QStringLiteral("Env"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("gr"), QStringLiteral("GR"), SignalType::Cv, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("comp");
        def.name = QStringLiteral("COMP");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<CompModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
