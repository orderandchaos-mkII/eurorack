#include "core_modules.h"
#include "drum_synthesis.h"
#include "module_base.h"

#include <array>

namespace eurorack {

namespace {

inline double dbToLinear(double db) {
    return std::pow(10.0, db / 20.0);
}

// ---------------------------------------------------------------------------
// FOLD - West-Coast Oversampled Asymmetric Wavefolder
// ---------------------------------------------------------------------------
class FoldModule : public CoreModuleBase {
public:
    FoldModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("fold"), ui, false, sr, bs) {}

    void process() override {
        const double foldKnob = clampVal(param(QStringLiteral("fold")), 0.0, 1.0);
        const double symKnob = clampVal(param(QStringLiteral("sym")), -1.0, 1.0);
        const float *audio = m_inputs[QStringLiteral("audio")].data();
        const float *foldCv = m_inputs[QStringLiteral("foldCV")].data();
        const float *symCv = m_inputs[QStringLiteral("symCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double fold = clampVal(foldKnob + finiteOr(foldCv[i]) * 0.1, 0.0, 1.0);
            const double sym = clampVal(symKnob + finiteOr(symCv[i]) * 0.2, -1.0, 1.0);
            const double x = finiteOr(audio[i]) / 5.0;
            const double even = m_os.up(x);
            const double odd = m_os.odd;
            const double f0 = smoothWavefold(even + sym * 0.65, fold);
            const double f1 = smoothWavefold(odd + sym * 0.65, fold);
            const double y = m_os.down(f0, f1);
            // Gentle DC removal for asymmetric fold
            const double dc = y - m_dcIn + 0.996 * m_dcOut;
            m_dcIn = y;
            m_dcOut = quietVal(dc);
            out[i] = static_cast<float>(softLimitVoltage(m_dcOut * 5.0, 5.0));
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_os.reset();
        m_dcIn = 0.0;
        m_dcOut = 0.0;
    }

private:
    Oversampler2x m_os;
    double m_dcIn = 0.0;
    double m_dcOut = 0.0;
};

// ---------------------------------------------------------------------------
// SAT - Stereo Oversampled Tube / Tape / Overdrive Saturator
// ---------------------------------------------------------------------------
class SatModule : public CoreModuleBase {
public:
    SatModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("sat"), ui, false, sr, bs),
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
        const double drive = 1.0 + clampVal(param(QStringLiteral("drive")), 0.0, 1.0) * 10.0;
        const double bias = clampVal(param(QStringLiteral("bias")), -1.0, 1.0) * 0.45;
        const double tone = clampVal(param(QStringLiteral("tone")), -1.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double outGain = dbToLinear(clampVal(param(QStringLiteral("output")), -12.0, 6.0));
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double toneAlpha = 1.0 - std::exp(-kTwoPi * 900.0 / sr);
        double peak = 0.0;

        auto shape = [drive, bias, mode](double x) {
            const double d = x * drive + bias;
            if (mode == 0) // Tube asymmetric soft curve
                return d >= 0.0 ? std::tanh(d) : std::tanh(d * 0.85) * 1.08;
            if (mode == 1) // Tape smooth arctan compression
                return (2.0 / kPi) * std::atan(d * 1.35);
            // Overdrive harder symmetric clip
            return std::tanh(d * 1.8) * 0.85 + clampVal(d * 0.3, -0.25, 0.25);
        };

        for (int i = 0; i < m_blockSize; ++i) {
            const double ins[2] = {finiteOr(inL[i]) / 5.0, finiteOr(inR[i]) / 5.0};
            double outs[2] = {0.0, 0.0};
            for (int c = 0; c < 2; ++c) {
                const double even = m_os[c].up(ins[c]);
                const double odd = m_os[c].odd;
                const double wet = m_os[c].down(shape(even), shape(odd));
                const double dc = wet - m_dcIn[c] + 0.996 * m_dcOut[c];
                m_dcIn[c] = wet;
                m_dcOut[c] = quietVal(dc);
                // Tilt EQ around 900 Hz
                m_tiltLp[c] += toneAlpha * (m_dcOut[c] - m_tiltLp[c]);
                const double low = m_tiltLp[c];
                const double high = m_dcOut[c] - low;
                const double tilted = low * (1.0 - tone * 0.45) + high * (1.0 + tone * 0.45);
                const double blended = linearInterpolate(ins[c], tilted, mix) * outGain;
                outs[c] = softLimitVoltage(blended * 5.0, 5.0);
                peak = std::max(peak, std::abs(outs[c]));
            }
            outL[i] = static_cast<float>(outs[0]);
            outR[i] = static_cast<float>(outs[1]);
        }

        m_leds[QStringLiteral("peak")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("peak")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (int c = 0; c < 2; ++c) {
            m_os[c].reset();
            m_dcIn[c] = 0.0;
            m_dcOut[c] = 0.0;
            m_tiltLp[c] = 0.0;
        }
    }

private:
    std::array<Oversampler2x, 2> m_os{};
    std::array<double, 2> m_dcIn{};
    std::array<double, 2> m_dcOut{};
    std::array<double, 2> m_tiltLp{};
    double m_ledDecay;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// WARM - Stereo Multi-Color Drive + Sidechain Comp + Gate + Filters
// ---------------------------------------------------------------------------
class WarmModule : public CoreModuleBase {
public:
    WarmModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("warm"), ui, false, sr, bs) {}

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
        const double driveKnob = clampVal(param(QStringLiteral("drive")), 0.0, 1.0);
        const double compAmt = clampVal(param(QStringLiteral("comp")), 0.0, 1.0);
        const double hiCutKnob = clampVal(param(QStringLiteral("hiCut")), 0.0, 1.0);
        const double gateAmt = clampVal(param(QStringLiteral("gate")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double outLvl = clampVal(param(QStringLiteral("outLvl")), 0.0, 1.0);
        const int distType = static_cast<int>(clampVal(std::round(param(QStringLiteral("distType"))), 0.0, 3.0));
        const int loCutIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("loCut"))), 0.0, 4.0));

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *sc = m_inputs[QStringLiteral("sidechain")].data();
        const float *drvCv = m_inputs[QStringLiteral("driveCV")].data();
        const float *hiCv = m_inputs[QStringLiteral("hiCutCV")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double loHz = kLoCuts[static_cast<size_t>(loCutIdx)];
        const double atk = 1.0 - std::exp(-1.0 / (0.008 * sr));
        const double rel = 1.0 - std::exp(-1.0 / (0.140 * sr));
        double maxGr = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double xL = finiteOr(inL[i]) / 5.0;
            const double xR = finiteOr(inR[i]) / 5.0;
            const double det = m_scConnected ? std::abs(finiteOr(sc[i]) / 5.0)
                                             : std::max(std::abs(xL), std::abs(xR));
            m_env += (det - m_env) * (det > m_env ? atk : rel);

            // Gate attenuation
            const double gateThresh = gateAmt * 0.25;
            const double gateGain = (gateAmt > 0.001 && m_env < gateThresh)
                                        ? clampVal(m_env / std::max(1e-4, gateThresh), 0.0, 1.0)
                                        : 1.0;

            // One-knob compressor gain reduction
            double compGain = 1.0;
            if (compAmt > 0.001) {
                const double thresh = 0.7 - compAmt * 0.55;
                if (m_env > thresh) {
                    const double over = m_env - thresh;
                    const double target = thresh + over / (1.0 + compAmt * 7.0);
                    compGain = target / std::max(1e-6, m_env);
                }
                compGain *= (1.0 + compAmt * 0.65); // auto makeup
            }
            maxGr = std::max(maxGr, clampVal(1.0 - compGain / (1.0 + compAmt * 0.65), 0.0, 1.0));

            const double drv = 1.0 + clampVal(driveKnob + finiteOr(drvCv[i]) * 0.1, 0.0, 1.0) * 12.0;
            const double hiHz = expMap(clampVal(hiCutKnob + finiteOr(hiCv[i]) * 0.1, 0.0, 1.0), 400.0, 18000.0);
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) * 0.1, 0.0, 1.0);

            const double ins[2] = {xL, xR};
            double outs[2] = {0.0, 0.0};
            for (int c = 0; c < 2; ++c) {
                double s = ins[c] * gateGain * compGain;
                if (loHz > 1.0)
                    s = m_hp[c].process(s, loHz, 0.71, sr).hp;
                const double d = s * drv;
                if (distType == 0)
                    s = std::tanh(d * 0.85);
                else if (distType == 1)
                    s = std::tanh(d + 0.15 * d * d);
                else if (distType == 2)
                    s = std::tanh(d * 2.5) * 0.7 + std::sin(clampVal(d, -1.5, 1.5)) * 0.3;
                else
                    s = clampVal(d * 3.0, -0.9, 0.9);
                s = m_lp[c].process(s, hiHz, 0.75, sr).lp;
                outs[c] = softLimitVoltage(linearInterpolate(ins[c], s, mix) * outLvl * 5.0, 5.0);
            }
            outL[i] = static_cast<float>(outs[0]);
            outR[i] = static_cast<float>(outs[1]);
        }

        m_leds[QStringLiteral("gr")] = maxGr;
    }

    void reset() override {
        resetBaseBuffers();
        m_env = 0.0;
        for (int c = 0; c < 2; ++c) {
            m_hp[c].reset();
            m_lp[c].reset();
        }
    }

private:
    std::array<DrumSvf, 2> m_hp{};
    std::array<DrumSvf, 2> m_lp{};
    double m_env = 0.0;
    bool m_inRConnected = false;
    bool m_scConnected = false;
};

// ---------------------------------------------------------------------------
// CRUSH - Stereo Bitcrusher & Sample-Rate Decimator
// ---------------------------------------------------------------------------
class CrushModule : public CoreModuleBase {
public:
    CrushModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("crush"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double bitsNorm = clampVal(param(QStringLiteral("bits")), 0.0, 1.0);
        const double rateNorm = clampVal(param(QStringLiteral("rate")), 0.0, 1.0);
        const double toneNorm = clampVal(param(QStringLiteral("tone")), 0.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double bits = 16.0 - bitsNorm * 14.0; // 16 -> 2 bits
        const double levels = std::pow(2.0, bits);
        const double decimateHz = expMap(1.0 - rateNorm, 350.0, sr);
        const double phaseInc = clampVal(decimateHz / sr, 0.002, 1.0);
        const double toneHz = expMap(toneNorm, 300.0, 19000.0);

        for (int i = 0; i < m_blockSize; ++i) {
            const double xL = finiteOr(inL[i]);
            const double xR = finiteOr(inR[i]);
            m_phase += phaseInc;
            if (m_phase >= 1.0) {
                m_phase -= std::floor(m_phase);
                m_holdL = std::round((xL / 5.0) * levels) / levels * 5.0;
                m_holdR = std::round((xR / 5.0) * levels) / levels * 5.0;
            }
            const double wL = m_lp[0].process(m_holdL, toneHz, 0.72, sr).lp;
            const double wR = m_lp[1].process(m_holdR, toneHz, 0.72, sr).lp;
            outL[i] = static_cast<float>(softLimitVoltage(linearInterpolate(xL, wL, mix), 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(linearInterpolate(xR, wR, mix), 5.0));
        }

        m_leds[QStringLiteral("active")] = mix > 0.02 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_phase = 0.0;
        m_holdL = 0.0;
        m_holdR = 0.0;
        m_lp[0].reset();
        m_lp[1].reset();
    }

private:
    std::array<DrumSvf, 2> m_lp{};
    double m_phase = 0.0;
    double m_holdL = 0.0;
    double m_holdR = 0.0;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// STRIP - Console Channel Strip (Preamp, HPF, 3-Band Musical EQ)
// ---------------------------------------------------------------------------
class StripModule : public CoreModuleBase {
public:
    StripModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("strip"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        const double gainKnob = clampVal(param(QStringLiteral("gain")), 0.0, 1.0);
        const double hpfHz = clampVal(param(QStringLiteral("hpf")), 20.0, 300.0);
        const double lowGain = dbToLinear(clampVal(param(QStringLiteral("low")), -12.0, 12.0)) - 1.0;
        const double midFreqKnob = clampVal(param(QStringLiteral("midFreq")), 0.0, 1.0);
        const double midGain = dbToLinear(clampVal(param(QStringLiteral("midGain")), -12.0, 12.0)) - 1.0;
        const double highGain = dbToLinear(clampVal(param(QStringLiteral("high")), -12.0, 12.0)) - 1.0;

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *gainCv = m_inputs[QStringLiteral("gainCV")].data();
        const float *midCv = m_inputs[QStringLiteral("midFreqCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double gNorm = clampVal(gainKnob + finiteOr(gainCv[i]) * 0.1, 0.0, 1.0);
            const double preamp = expMap(gNorm, 0.25, 4.0);
            double s = std::tanh((finiteOr(in[i]) / 5.0) * preamp) * 5.0;

            s = m_hpf.process(s, hpfHz, 0.707, sr).hp;
            const double lowBand = m_low.process(s, 120.0, 0.707, sr).lp;
            const double midHz = expMap(clampVal(midFreqKnob + finiteOr(midCv[i]) * 0.1, 0.0, 1.0), 250.0, 5000.0);
            const double midBand = m_mid.process(s, midHz, 1.1, sr).bp;
            const double highBand = m_high.process(s, 4500.0, 0.707, sr).hp;

            const double eqd = softLimitVoltage(s + lowBand * lowGain + midBand * midGain + highBand * highGain, 5.0);
            out[i] = static_cast<float>(eqd);
            peak = std::max(peak, std::abs(eqd));
        }

        m_leds[QStringLiteral("peak")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("peak")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_hpf.reset();
        m_low.reset();
        m_mid.reset();
        m_high.reset();
    }

private:
    DrumSvf m_hpf;
    DrumSvf m_low;
    DrumSvf m_mid;
    DrumSvf m_high;
    double m_ledDecay;
};

// ---------------------------------------------------------------------------
// TRANSIENT GATE - Sidechain Noise/Transient Gate with Punch & Gate Out
// ---------------------------------------------------------------------------
class TgateModule : public CoreModuleBase {
public:
    TgateModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("tgate"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("key"))
            m_keyConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("key"))
            m_keyConnected = false;
    }

    void process() override {
        const double threshLin = dbToLinear(clampVal(param(QStringLiteral("threshold")), -60.0, 0.0)) * 5.0;
        const int holdSamples = std::max(1, static_cast<int>(clampVal(param(QStringLiteral("hold")), 1.0, 120.0) * 0.001 * m_sampleRate));
        const double relSec = clampVal(param(QStringLiteral("release")), 10.0, 500.0) * 0.001;
        const double punch = clampVal(param(QStringLiteral("punch")), 0.0, 1.0);
        const double floorGain = dbToLinear(clampVal(param(QStringLiteral("range")), -60.0, 0.0));

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *key = m_inputs[QStringLiteral("key")].data();
        float *out = m_outputs[QStringLiteral("out")].data();
        float *gateOut = m_outputs[QStringLiteral("gateOut")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double atk = 1.0 - std::exp(-1.0 / (0.0015 * sr));
        const double rel = 1.0 - std::exp(-1.0 / (relSec * sr));
        const double punchDecay = std::exp(-1.0 / (0.018 * sr));

        for (int i = 0; i < m_blockSize; ++i) {
            const double x = finiteOr(in[i]);
            const double det = std::abs(m_keyConnected ? finiteOr(key[i]) : x);
            const bool above = det >= threshLin;
            if (above) {
                if (!m_open)
                    m_punchEnv = 1.0;
                m_open = true;
                m_holdLeft = holdSamples;
            } else if (m_holdLeft > 0) {
                --m_holdLeft;
            } else {
                m_open = false;
            }

            const double target = m_open ? 1.0 : floorGain;
            m_gain += (target - m_gain) * (target > m_gain ? atk : rel);
            m_punchEnv *= punchDecay;

            const double boost = 1.0 + punch * m_punchEnv * 0.85;
            out[i] = static_cast<float>(softLimitVoltage(x * m_gain * boost, 5.0));
            gateOut[i] = m_open ? 10.0f : 0.0f;
        }

        m_leds[QStringLiteral("open")] = m_open ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_open = false;
        m_holdLeft = 0;
        m_gain = 0.0;
        m_punchEnv = 0.0;
    }

private:
    bool m_keyConnected = false;
    bool m_open = false;
    int m_holdLeft = 0;
    double m_gain = 0.0;
    double m_punchEnv = 0.0;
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
