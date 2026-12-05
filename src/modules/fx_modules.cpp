#include "core_modules.h"
#include "drum_synthesis.h"
#include "module_base.h"

#include <array>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// DLY - Interpolated Feedback Audio Delay
// ---------------------------------------------------------------------------
class DlyModule : public CoreModuleBase {
public:
    DlyModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("dly"), ui, false, sr, bs),
          m_buf(static_cast<size_t>(std::max(4096, sr * 2)), 0.0f),
          m_timeSlew(sr, 25.0) {
        m_timeSlew.reset(0.5);
    }

    void process() override {
        const double timeKnob = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double fbKnob = clampVal(param(QStringLiteral("feedback")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *audio = m_inputs[QStringLiteral("audio")].data();
        const float *timeCv = m_inputs[QStringLiteral("timeCV")].data();
        const float *fbCv = m_inputs[QStringLiteral("feedbackCV")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const int bufLen = static_cast<int>(m_buf.size());
        const double sr = static_cast<double>(m_sampleRate);
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double tNorm = m_timeSlew.process(clampVal(timeKnob + finiteOr(timeCv[i]) / 5.0, 0.0, 1.0));
            const double delaySamples = clampVal(expMap(tNorm, 0.005, 1.5) * sr, 4.0, static_cast<double>(bufLen - 4));
            const double fb = clampVal(fbKnob + finiteOr(fbCv[i]) / 5.0, 0.0, 0.95);
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) / 5.0, 0.0, 1.0);

            const double dry = finiteOr(audio[i]);
            const double wet = linearCircularRead(m_buf.data(), bufLen, static_cast<double>(m_write) - delaySamples);
            m_buf[static_cast<size_t>(m_write)] = static_cast<float>(softLimitVoltage(dry + wet * fb, 8.0));
            m_write = (m_write + 1) % bufLen;

            const double y = softLimitVoltage(linearInterpolate(dry, wet, mix), 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(wet));
        }

        m_leds[QStringLiteral("active")] = clampVal(peak / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_buf.begin(), m_buf.end(), 0.0f);
        m_write = 0;
        m_timeSlew.reset(0.5);
    }

private:
    std::vector<float> m_buf;
    SlewFilter m_timeSlew;
    int m_write = 0;
};

// ---------------------------------------------------------------------------
// TAPE - Stereo Multi-Head Tape Echo with Wow, Crinkle, Age, Freeze & Tap
// ---------------------------------------------------------------------------
class TapeModule : public CoreModuleBase {
public:
    TapeModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("tape"), ui, false, sr, bs),
          m_bufL(static_cast<size_t>(std::max(8192, sr * 2)), 0.0f),
          m_bufR(static_cast<size_t>(std::max(8192, sr * 2)), 0.0f),
          m_rng(201),
          m_timeSlew(sr, 35.0),
          m_clockPulseWidth(std::max(4, static_cast<int>(sr * 0.01))) {
        m_timeSlew.reset(0.45);
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double timeKnob = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double fbKnob = clampVal(param(QStringLiteral("feedback")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double drive = 1.0 + clampVal(param(QStringLiteral("drive")), 0.0, 1.0) * 4.5;
        const double age = clampVal(param(QStringLiteral("age")), 0.0, 1.0);
        const double lowCut = clampVal(param(QStringLiteral("lowCut")), 0.0, 1.0);
        const double wow = clampVal(param(QStringLiteral("wow")), 0.0, 1.0);
        const double crinkle = clampVal(param(QStringLiteral("crinkle")), 0.0, 1.0);
        const double hiss = clampVal(param(QStringLiteral("hiss")), 0.0, 1.0);
        const bool freezeSw = param(QStringLiteral("freeze")) >= 0.5;
        const int transport = static_cast<int>(clampVal(std::round(param(QStringLiteral("transport"))), 0.0, 2.0));
        const int headMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("headMode"))), 0.0, 2.0));

        const float *inL = m_inputs[QStringLiteral("audio")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *timeCv = m_inputs[QStringLiteral("timeCV")].data();
        const float *speedCv = m_inputs[QStringLiteral("speedCV")].data();
        const float *fbCv = m_inputs[QStringLiteral("feedbackCV")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        const float *tap = m_inputs[QStringLiteral("tap")].data();
        const float *frzGate = m_inputs[QStringLiteral("freezeGate")].data();

        float *outL = m_outputs[QStringLiteral("out")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();
        float *clkOut = m_outputs[QStringLiteral("clock")].data();

        const int bufLen = static_cast<int>(m_bufL.size());
        const double sr = static_cast<double>(m_sampleRate);
        const double lpHz = expMap(1.0 - age, 1600.0, 14000.0);
        const double hpHz = expMap(lowCut, 25.0, 650.0);
        double peak = 0.0;
        bool frozen = false;
        bool dropout = false;

        for (int i = 0; i < m_blockSize; ++i) {
            ++m_sinceTap;
            const bool tHigh = std::isfinite(tap[i]) && tap[i] >= 1.0f;
            if (tHigh && !m_lastTap) {
                if (m_hasTap && m_sinceTap > 200 && m_sinceTap < bufLen - 64)
                    m_tapSamples = static_cast<double>(m_sinceTap);
                m_sinceTap = 0;
                m_hasTap = true;
            }
            m_lastTap = tHigh;

            frozen = freezeSw || (std::isfinite(frzGate[i]) && frzGate[i] >= 1.0f);
            const double tSmooth = m_timeSlew.process(clampVal(timeKnob + finiteOr(timeCv[i]) * 0.1, 0.0, 1.0));
            double baseDelay = m_hasTap ? m_tapSamples : (expMap(tSmooth, 0.025, 1.25) * sr);
            const double speedMod = std::pow(2.0, clampVal(finiteOr(speedCv[i]) * 0.2, -1.0, 1.0));
            if (transport == 1)
                baseDelay *= 2.0; // half speed doubles tape time
            baseDelay = clampVal(baseDelay / speedMod, 16.0, static_cast<double>(bufLen - 32));

            m_wowPhase = wrapPhase(m_wowPhase + 0.65 / sr);
            m_flutterPhase = wrapPhase(m_flutterPhase + 6.3 / sr);
            const double modOffset = (std::sin(kTwoPi * m_wowPhase) * wow * 0.004
                                      + std::sin(kTwoPi * m_flutterPhase) * crinkle * 0.0012) * sr;

            // Echo clock pulse at delay repeat period
            m_clockCounter += 1.0;
            if (m_clockCounter >= baseDelay) {
                m_clockCounter -= baseDelay;
                m_clockLeft = m_clockPulseWidth;
            }

            const double d1 = clampVal(baseDelay + modOffset, 8.0, static_cast<double>(bufLen - 8));
            const double d2 = clampVal(d1 * 0.666, 8.0, static_cast<double>(bufLen - 8));

            double wetL = linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - d1);
            double wetR = linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - d1 * 1.015);
            if (headMode == 1 || headMode == 2) {
                wetL = (wetL + linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - d2) * 0.65) * 0.72;
                wetR = (wetR + linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - d2 * 0.98) * 0.65) * 0.72;
            }

            // Crinkle micro-dropout simulation
            if (crinkle > 0.1 && m_rng.nextUnit() < crinkle * 0.0005)
                m_dropoutEnv = 0.25;
            m_dropoutEnv = std::min(1.0, m_dropoutEnv + 1.0 / (0.04 * sr));
            if (m_dropoutEnv < 0.85)
                dropout = true;

            wetL = m_lpL.process(m_hpL.process(wetL, hpHz, 0.71, sr).hp, lpHz, 0.71, sr).lp * m_dropoutEnv;
            wetR = m_lpR.process(m_hpR.process(wetR, hpHz, 0.71, sr).hp, lpHz, 0.71, sr).lp * m_dropoutEnv;

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            const double fb = frozen ? 0.995 : clampVal(fbKnob + finiteOr(fbCv[i]) * 0.1, 0.0, 0.96);
            const double noiseL = m_rng.nextBipolar() * hiss * 0.12;
            const double noiseR = m_rng.nextBipolar() * hiss * 0.12;

            if (transport != 2) {
                const double writeL = std::tanh(((frozen ? 0.0 : dryL) + wetL * fb + noiseL) / 5.0 * drive) * 5.0;
                const double writeR = std::tanh(((frozen ? 0.0 : dryR) + wetR * fb + noiseR) / 5.0 * drive) * 5.0;
                m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(writeL);
                m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(writeR);
                m_write = (m_write + 1) % bufLen;
            }

            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) * 0.1, 0.0, 1.0);
            const double yL = softLimitVoltage(linearInterpolate(dryL, wetL, mix), 5.0);
            const double yR = softLimitVoltage(linearInterpolate(dryR, wetR, mix), 5.0);
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            clkOut[i] = m_clockLeft > 0 ? 10.0f : 0.0f;
            if (m_clockLeft > 0)
                --m_clockLeft;
            peak = std::max(peak, std::max(std::abs(yL), std::abs(yR)));
        }

        m_leds[QStringLiteral("level")] = clampVal(peak / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("freeze")] = frozen ? 1.0 : 0.0;
        m_leds[QStringLiteral("clock")] = m_clockLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("dropout")] = dropout ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_bufL.begin(), m_bufL.end(), 0.0f);
        std::fill(m_bufR.begin(), m_bufR.end(), 0.0f);
        m_write = 0;
        m_hasTap = false;
        m_lastTap = false;
        m_clockLeft = 0;
        m_clockCounter = 0.0;
        m_dropoutEnv = 1.0;
        m_lpL.reset();
        m_lpR.reset();
        m_hpL.reset();
        m_hpR.reset();
    }

private:
    std::vector<float> m_bufL;
    std::vector<float> m_bufR;
    Pcg32 m_rng;
    SlewFilter m_timeSlew;
    DrumSvf m_lpL, m_lpR, m_hpL, m_hpR;
    int m_clockPulseWidth;
    int m_write = 0;
    int m_sinceTap = 0;
    int m_clockLeft = 0;
    double m_tapSamples = 18000.0;
    double m_clockCounter = 0.0;
    double m_wowPhase = 0.0;
    double m_flutterPhase = 0.0;
    double m_dropoutEnv = 1.0;
    bool m_hasTap = false;
    bool m_lastTap = false;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// CHORUS - Stereo Quadrature Modulated BBD Chorus
// ---------------------------------------------------------------------------
class ChorusModule : public CoreModuleBase {
public:
    ChorusModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("chorus"), ui, false, sr, bs),
          m_bufL(static_cast<size_t>(std::max(2048, sr / 10)), 0.0f),
          m_bufR(static_cast<size_t>(std::max(2048, sr / 10)), 0.0f) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double rateHz = expMap(clampVal(param(QStringLiteral("rate")), 0.0, 1.0), 0.1, 6.0);
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const int bufLen = static_cast<int>(m_bufL.size());
        const double sr = static_cast<double>(m_sampleRate);

        for (int i = 0; i < m_blockSize; ++i) {
            m_phase = wrapPhase(m_phase + rateHz / sr);
            const double lfoL = std::sin(kTwoPi * m_phase);
            const double lfoR = std::cos(kTwoPi * m_phase);

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(dryL);
            m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(dryR);

            const double dL = clampVal((0.012 + lfoL * depth * 0.008) * sr, 2.0, bufLen - 4.0);
            const double dR = clampVal((0.014 + lfoR * depth * 0.008) * sr, 2.0, bufLen - 4.0);
            const double wetL = linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - dL);
            const double wetR = linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - dR);
            m_write = (m_write + 1) % bufLen;

            outL[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryL, wetL, mix), 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryR, wetR, mix), 5.0));
        }

        m_leds[QStringLiteral("lfo")] = std::sin(kTwoPi * m_phase) * 0.5 + 0.5;
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_bufL.begin(), m_bufL.end(), 0.0f);
        std::fill(m_bufR.begin(), m_bufR.end(), 0.0f);
        m_write = 0;
        m_phase = 0.0;
    }

private:
    std::vector<float> m_bufL;
    std::vector<float> m_bufR;
    int m_write = 0;
    double m_phase = 0.0;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// PHASER - Stereo 6-Stage Allpass Phaser
// ---------------------------------------------------------------------------
class PhaserModule : public CoreModuleBase {
public:
    PhaserModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("phaser"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double rateHz = expMap(clampVal(param(QStringLiteral("rate")), 0.0, 1.0), 0.05, 8.0);
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double fb = clampVal(param(QStringLiteral("feedback")), 0.0, 1.0) * 0.85;
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        for (int i = 0; i < m_blockSize; ++i) {
            m_phase = wrapPhase(m_phase + rateHz / sr);
            const double sweepL = 0.5 + 0.5 * std::sin(kTwoPi * m_phase);
            const double sweepR = 0.5 + 0.5 * std::cos(kTwoPi * m_phase);
            const double fL = expMap(sweepL * depth, 180.0, 4200.0);
            const double fR = expMap(sweepR * depth, 180.0, 4200.0);

            const double ins[2] = {finiteOr(inL[i]), finiteOr(inR[i])};
            const double fs[2] = {fL, fR};
            double outs[2] = {0.0, 0.0};

            for (int c = 0; c < 2; ++c) {
                const double w = std::tan(kPi * clampVal(fs[c] / sr, 0.001, 0.42));
                const double a = (1.0 - w) / (1.0 + w);
                double s = ins[c] + m_fbState[c] * fb;
                for (int st = 0; st < 6; ++st) {
                    const double y = a * s + m_ap[c][static_cast<size_t>(st)];
                    m_ap[c][static_cast<size_t>(st)] = quietVal(s - a * y);
                    s = y;
                }
                m_fbState[c] = softLimitVoltage(s, 6.0);
                outs[c] = softLimitVoltage(linearInterpolate(ins[c], (ins[c] + s) * 0.5, mix), 5.0);
            }
            outL[i] = static_cast<float>(outs[0]);
            outR[i] = static_cast<float>(outs[1]);
        }

        m_leds[QStringLiteral("lfo")] = std::sin(kTwoPi * m_phase) * 0.5 + 0.5;
    }

    void reset() override {
        resetBaseBuffers();
        m_ap[0].fill(0.0);
        m_ap[1].fill(0.0);
        m_fbState.fill(0.0);
        m_phase = 0.0;
    }

private:
    std::array<std::array<double, 6>, 2> m_ap{};
    std::array<double, 2> m_fbState{};
    double m_phase = 0.0;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// FLANGER - Stereo Short-Delay Modulated Comb Flanger
// ---------------------------------------------------------------------------
class FlangerModule : public CoreModuleBase {
public:
    FlangerModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("flanger"), ui, false, sr, bs),
          m_bufL(static_cast<size_t>(std::max(1024, sr / 25)), 0.0f),
          m_bufR(static_cast<size_t>(std::max(1024, sr / 25)), 0.0f) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double rateHz = expMap(clampVal(param(QStringLiteral("rate")), 0.0, 1.0), 0.05, 5.0);
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double fb = clampVal(param(QStringLiteral("feedback")), 0.0, 1.0) * 0.88;
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const int bufLen = static_cast<int>(m_bufL.size());
        const double sr = static_cast<double>(m_sampleRate);

        for (int i = 0; i < m_blockSize; ++i) {
            m_phase = wrapPhase(m_phase + rateHz / sr);
            const double lfoL = 0.5 + 0.5 * std::sin(kTwoPi * m_phase);
            const double lfoR = 0.5 + 0.5 * std::cos(kTwoPi * m_phase);

            const double dL = clampVal((0.0005 + lfoL * depth * 0.009) * sr, 1.0, bufLen - 4.0);
            const double dR = clampVal((0.0005 + lfoR * depth * 0.009) * sr, 1.0, bufLen - 4.0);
            const double wetL = linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - dL);
            const double wetR = linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - dR);

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(softLimitVoltage(dryL + wetL * fb, 7.0));
            m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(softLimitVoltage(dryR + wetR * fb, 7.0));
            m_write = (m_write + 1) % bufLen;

            outL[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryL, (dryL + wetL) * 0.65, mix), 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryR, (dryR + wetR) * 0.65, mix), 5.0));
        }

        m_leds[QStringLiteral("lfo")] = std::sin(kTwoPi * m_phase) * 0.5 + 0.5;
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_bufL.begin(), m_bufL.end(), 0.0f);
        std::fill(m_bufR.begin(), m_bufR.end(), 0.0f);
        m_write = 0;
        m_phase = 0.0;
    }

private:
    std::vector<float> m_bufL;
    std::vector<float> m_bufR;
    int m_write = 0;
    double m_phase = 0.0;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// VERB - Stereo 4-Channel Hadamard FDN Algorithmic Reverb (Hall/Small/Dirty)
// ---------------------------------------------------------------------------
class VerbModule : public CoreModuleBase {
public:
    VerbModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("verb"), ui, false, sr, bs),
          m_preL(static_cast<size_t>(std::max(1024, sr / 5)), 0.0f),
          m_preR(static_cast<size_t>(std::max(1024, sr / 5)), 0.0f),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {
        static constexpr int kPrimeMs[4] = {37, 43, 53, 67};
        for (int k = 0; k < 4; ++k) {
            const int len = std::max(256, static_cast<int>(sr * (kPrimeMs[k] * 0.001)));
            m_lines[static_cast<size_t>(k)].assign(static_cast<size_t>(len), 0.0f);
        }
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("audioR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("audioR"))
            m_inRConnected = false;
    }

    void process() override {
        const double time = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double damp = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double lowCut = clampVal(param(QStringLiteral("lowCut")), 0.0, 400.0);
        const double preMs = clampVal(param(QStringLiteral("preDelay")), 0.0, 120.0);
        const double modDepth = clampVal(param(QStringLiteral("modDepth")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const float *inL = m_inputs[QStringLiteral("audioL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("audioR")].data() : inL;
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const int preLen = static_cast<int>(m_preL.size());
        const double preSamples = clampVal(preMs * 0.001 * sr, 1.0, static_cast<double>(preLen - 4));
        const double fb = (mode == 1 ? 0.55 : 0.65) + time * (mode == 1 ? 0.30 : 0.32);
        const double lpAlpha = 0.08 + (1.0 - damp) * 0.85;
        double peak = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);

            m_preL[static_cast<size_t>(m_preWrite)] = static_cast<float>(dryL);
            m_preR[static_cast<size_t>(m_preWrite)] = static_cast<float>(dryR);
            double pL = linearCircularRead(m_preL.data(), preLen, static_cast<double>(m_preWrite) - preSamples);
            double pR = linearCircularRead(m_preR.data(), preLen, static_cast<double>(m_preWrite) - preSamples);
            m_preWrite = (m_preWrite + 1) % preLen;

            if (lowCut > 2.0) {
                pL = m_hpL.process(pL, lowCut, 0.71, sr).hp;
                pR = m_hpR.process(pR, lowCut, 0.71, sr).hp;
            }

            m_modPhase = wrapPhase(m_modPhase + 0.7 / sr);
            const double modOffset = std::sin(kTwoPi * m_modPhase) * modDepth * 14.0;

            double tap[4];
            for (int k = 0; k < 4; ++k) {
                auto &line = m_lines[static_cast<size_t>(k)];
                const int len = static_cast<int>(line.size());
                const double scale = (mode == 1) ? 0.55 : 1.0;
                const double d = clampVal(len * 0.85 * scale + ((k & 1) ? modOffset : -modOffset), 8.0, len - 4.0);
                const double raw = linearCircularRead(line.data(), len, static_cast<double>(m_idx[k]) - d);
                m_lp[k] += lpAlpha * (raw - m_lp[k]);
                tap[k] = quietVal(m_lp[k]);
            }

            // Orthonormal 4x4 Hadamard feedback matrix
            const double h0 = 0.5 * (tap[0] + tap[1] + tap[2] + tap[3]);
            const double h1 = 0.5 * (tap[0] - tap[1] + tap[2] - tap[3]);
            const double h2 = 0.5 * (tap[0] + tap[1] - tap[2] - tap[3]);
            const double h3 = 0.5 * (tap[0] - tap[1] - tap[2] + tap[3]);
            const double feed[4] = {h0 * fb + pL * 0.5, h1 * fb + pR * 0.5, h2 * fb + pL * 0.5, h3 * fb + pR * 0.5};

            for (int k = 0; k < 4; ++k) {
                auto &line = m_lines[static_cast<size_t>(k)];
                double w = feed[k];
                if (mode == 2)
                    w = std::tanh(w * 0.35) * 4.5;
                line[static_cast<size_t>(m_idx[k])] = static_cast<float>(softLimitVoltage(w, 8.0));
                m_idx[k] = (m_idx[k] + 1) % static_cast<int>(line.size());
            }

            const double wetL = (tap[0] + tap[2]) * 0.7;
            const double wetR = (tap[1] + tap[3]) * 0.7;
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) * 0.1, 0.0, 1.0);
            const double yL = softLimitVoltage(linearInterpolate(dryL, wetL, mix), 5.0);
            const double yR = softLimitVoltage(linearInterpolate(dryR, wetR, mix), 5.0);
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peak = std::max(peak, std::max(std::abs(wetL), std::abs(wetR)));
        }

        m_leds[QStringLiteral("active")] =
            clampVal(std::max(peak / 5.0, m_leds[QStringLiteral("active")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_preL.begin(), m_preL.end(), 0.0f);
        std::fill(m_preR.begin(), m_preR.end(), 0.0f);
        for (auto &l : m_lines)
            std::fill(l.begin(), l.end(), 0.0f);
        m_idx.fill(0);
        m_lp.fill(0.0);
        m_preWrite = 0;
        m_hpL.reset();
        m_hpR.reset();
    }

private:
    std::vector<float> m_preL, m_preR;
    std::array<std::vector<float>, 4> m_lines;
    std::array<int, 4> m_idx{};
    std::array<double, 4> m_lp{};
    DrumSvf m_hpL, m_hpR;
    double m_ledDecay;
    int m_preWrite = 0;
    double m_modPhase = 0.0;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// SHIMMER - Stereo Pitch-Shifted Shimmer Reverb with Freeze & Clear
// ---------------------------------------------------------------------------
class ShimmerModule : public CoreModuleBase {
public:
    ShimmerModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("shimmer"), ui, false, sr, bs),
          m_grainBuf(static_cast<size_t>(std::max(4096, sr / 6)), 0.0f),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {
        static constexpr int kPrimeMs[4] = {47, 59, 73, 89};
        for (int k = 0; k < 4; ++k) {
            const int len = std::max(512, static_cast<int>(sr * (kPrimeMs[k] * 0.001)));
            m_lines[static_cast<size_t>(k)].assign(static_cast<size_t>(len), 0.0f);
        }
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double sizeKnob = clampVal(param(QStringLiteral("size")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double lowCut = clampVal(param(QStringLiteral("lowCut")), 40.0, 400.0);
        const double modDepth = clampVal(param(QStringLiteral("modDepth")), 0.0, 1.0);
        const double intKnob = clampVal(param(QStringLiteral("interval")), -12.0, 12.0);
        const double shimKnob = clampVal(param(QStringLiteral("shimmer")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const bool regenRoute = param(QStringLiteral("route")) >= 0.5;
        const bool frzBtn = param(QStringLiteral("freeze")) >= 0.5;
        const bool clrBtn = param(QStringLiteral("clear")) >= 0.5;

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *dcyCv = m_inputs[QStringLiteral("decayCV")].data();
        const float *dmpCv = m_inputs[QStringLiteral("dampCV")].data();
        const float *shmCv = m_inputs[QStringLiteral("shimmerCV")].data();
        const float *intCv = m_inputs[QStringLiteral("intervalCV")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCV")].data();
        const float *frzGate = m_inputs[QStringLiteral("freezeGate")].data();
        const float *clrTrig = m_inputs[QStringLiteral("clearTrig")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        if (clrBtn && !m_lastClearBtn)
            clearTails();
        m_lastClearBtn = clrBtn;

        const double sr = static_cast<double>(m_sampleRate);
        const int gLen = static_cast<int>(m_grainBuf.size());
        const double gWindow = std::min(static_cast<double>(gLen - 16), sr * 0.065);
        double inPk = 0.0, tailPk = 0.0, pitchPk = 0.0;
        bool frozen = false;

        for (int i = 0; i < m_blockSize; ++i) {
            const bool cHigh = std::isfinite(clrTrig[i]) && clrTrig[i] >= 1.0f;
            if (cHigh && !m_lastClearTrig)
                clearTails();
            m_lastClearTrig = cHigh;

            frozen = frzBtn || (std::isfinite(frzGate[i]) && frzGate[i] >= 1.0f);
            const double dcy = clampVal(decayKnob + finiteOr(dcyCv[i]) * 0.1, 0.0, 1.0);
            const double dmp = clampVal(dampKnob + finiteOr(dmpCv[i]) * 0.1, 0.0, 1.0);
            const double shim = clampVal(shimKnob + finiteOr(shmCv[i]) * 0.1, 0.0, 1.0);
            const double semi = clampVal(std::round(intKnob + finiteOr(intCv[i]) * 2.4), -12.0, 12.0);
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) * 0.1, 0.0, 1.0);

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            inPk = std::max(inPk, std::max(std::abs(dryL), std::abs(dryR)));

            const double fb = frozen ? 0.996 : (0.62 + dcy * 0.35);
            const double lpAlpha = 0.08 + (1.0 - dmp) * 0.85;
            m_modPhase = wrapPhase(m_modPhase + 0.55 / sr);
            const double modS = std::sin(kTwoPi * m_modPhase) * modDepth * 18.0;

            double tap[4];
            for (int k = 0; k < 4; ++k) {
                auto &line = m_lines[static_cast<size_t>(k)];
                const int len = static_cast<int>(line.size());
                const double d = clampVal(len * (0.45 + sizeKnob * 0.5) + ((k & 1) ? modS : -modS), 8.0, len - 4.0);
                const double raw = linearCircularRead(line.data(), len, static_cast<double>(m_idx[k]) - d);
                m_lp[k] += lpAlpha * (raw - m_lp[k]);
                tap[k] = quietVal(m_lp[k]);
            }

            // Dual-head Hann-windowed granular pitch shifter for silky shimmer octaves/fifths
            const double shiftRatio = std::pow(2.0, semi / 12.0);
            const double grainIn = regenRoute ? (0.5 * (tap[0] + tap[1])) : (0.5 * (dryL + dryR));
            m_grainBuf[static_cast<size_t>(m_grainWrite)] = static_cast<float>(grainIn);
            m_grainPhase = wrapPhase(m_grainPhase + (1.0 - shiftRatio) / gWindow);
            const double phA = m_grainPhase;
            const double phB = wrapPhase(m_grainPhase + 0.5);
            const double winA = 0.5 * (1.0 - std::cos(kTwoPi * phA));
            const double winB = 0.5 * (1.0 - std::cos(kTwoPi * phB));
            const double sA = linearCircularRead(m_grainBuf.data(), gLen, static_cast<double>(m_grainWrite) - phA * gWindow);
            const double sB = linearCircularRead(m_grainBuf.data(), gLen, static_cast<double>(m_grainWrite) - phB * gWindow);
            const double pitched = (sA * winA + sB * winB);
            m_grainWrite = (m_grainWrite + 1) % gLen;
            pitchPk = std::max(pitchPk, std::abs(pitched) * shim);

            const double injL = frozen ? 0.0 : m_hpL.process(dryL, lowCut, 0.71, sr).hp;
            const double injR = frozen ? 0.0 : m_hpR.process(dryR, lowCut, 0.71, sr).hp;
            const double shimFeed = pitched * shim * 0.55;

            const double h0 = 0.5 * (tap[0] + tap[1] + tap[2] + tap[3]);
            const double h1 = 0.5 * (tap[0] - tap[1] + tap[2] - tap[3]);
            const double h2 = 0.5 * (tap[0] + tap[1] - tap[2] - tap[3]);
            const double h3 = 0.5 * (tap[0] - tap[1] - tap[2] + tap[3]);
            const double feed[4] = {
                h0 * fb + injL * 0.45 + shimFeed,
                h1 * fb + injR * 0.45 - shimFeed,
                h2 * fb + injL * 0.45 + shimFeed,
                h3 * fb + injR * 0.45 - shimFeed
            };

            for (int k = 0; k < 4; ++k) {
                auto &line = m_lines[static_cast<size_t>(k)];
                line[static_cast<size_t>(m_idx[k])] = static_cast<float>(softLimitVoltage(feed[k], 7.0));
                m_idx[k] = (m_idx[k] + 1) % static_cast<int>(line.size());
            }

            const double wetL = (tap[0] + tap[2]) * 0.65;
            const double wetR = (tap[1] + tap[3]) * 0.65;
            tailPk = std::max(tailPk, std::max(std::abs(wetL), std::abs(wetR)));
            outL[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryL, wetL, mix), 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryR, wetR, mix), 5.0));
        }

        m_leds[QStringLiteral("input")] = clampVal(inPk / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("tail")] =
            clampVal(std::max(tailPk / 5.0, m_leds[QStringLiteral("tail")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("pitched")] = clampVal(pitchPk / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("frozen")] = frozen ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        clearTails();
        m_lastClearBtn = false;
        m_lastClearTrig = false;
        m_hpL.reset();
        m_hpR.reset();
    }

private:
    void clearTails() {
        for (auto &l : m_lines)
            std::fill(l.begin(), l.end(), 0.0f);
        std::fill(m_grainBuf.begin(), m_grainBuf.end(), 0.0f);
        m_lp.fill(0.0);
    }

    std::array<std::vector<float>, 4> m_lines;
    std::vector<float> m_grainBuf;
    std::array<int, 4> m_idx{};
    std::array<double, 4> m_lp{};
    DrumSvf m_hpL, m_hpR;
    double m_ledDecay;
    double m_modPhase = 0.0;
    double m_grainPhase = 0.0;
    int m_grainWrite = 0;
    bool m_inRConnected = false;
    bool m_lastClearBtn = false;
    bool m_lastClearTrig = false;
};

// ---------------------------------------------------------------------------
// LOOP - Live 8-Second Audio Looper (Record / Overdub / Reverse / Half-Speed)
// ---------------------------------------------------------------------------
class LoopModule : public CoreModuleBase {
public:
    LoopModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("loop"), ui, false, sr, bs),
          m_buf(static_cast<size_t>(std::max(8192, sr * 8)), 0.0f) {}

    void process() override {
        const double lengthKnob = clampVal(param(QStringLiteral("length")), 0.05, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double level = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const bool revSw = param(QStringLiteral("reverse")) >= 0.5;
        const bool halfSpeed = param(QStringLiteral("halfSpeed")) >= 0.5;
        const bool recBtn = param(QStringLiteral("record")) >= 0.5;
        const bool clrBtn = param(QStringLiteral("clear")) >= 0.5;

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *recTrig = m_inputs[QStringLiteral("recTrig")].data();
        const float *revTrig = m_inputs[QStringLiteral("reverseTrig")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        if (clrBtn && !m_lastClrBtn) {
            std::fill(m_buf.begin(), m_buf.end(), 0.0f);
            m_loopLen = 0;
            m_recording = false;
            m_playPos = 0.0;
        }
        m_lastClrBtn = clrBtn;

        if (recBtn != m_lastRecBtn) {
            m_lastRecBtn = recBtn;
            toggleRecord();
        }

        const int maxLen = static_cast<int>(m_buf.size());
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(recTrig[i]) && recTrig[i] >= 1.0f;
            if (rHigh && !m_lastRecTrig)
                toggleRecord();
            m_lastRecTrig = rHigh;

            const bool vHigh = std::isfinite(revTrig[i]) && revTrig[i] >= 1.0f;
            if (vHigh && !m_lastRevTrig)
                m_revToggle = !m_revToggle;
            m_lastRevTrig = vHigh;

            const double dry = finiteOr(in[i]);
            double loopSample = 0.0;

            if (m_recording) {
                if (m_recIdx < maxLen) {
                    m_buf[static_cast<size_t>(m_recIdx)] = static_cast<float>(dry);
                    ++m_recIdx;
                    m_loopLen = m_recIdx;
                } else {
                    m_recording = false;
                }
                loopSample = dry;
            } else if (m_loopLen > 16) {
                const int effLen = std::max(16, static_cast<int>(m_loopLen * lengthKnob));
                const bool rev = revSw ^ m_revToggle;
                const double speed = halfSpeed ? 0.5 : 1.0;
                loopSample = linearCircularRead(m_buf.data(), effLen, m_playPos);
                m_playPos += rev ? -speed : speed;
                while (m_playPos >= effLen)
                    m_playPos -= effLen;
                while (m_playPos < 0.0)
                    m_playPos += effLen;
            }

            out[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dry, loopSample * level, mix), 5.0));
        }

        m_leds[QStringLiteral("recording")] = m_recording ? 1.0 : 0.0;
        m_leds[QStringLiteral("playing")] = (!m_recording && m_loopLen > 16) ? 1.0 : 0.0;
        m_leds[QStringLiteral("hasLoop")] = m_loopLen > 16 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_playPos = 0.0;
        m_recording = false;
        m_revToggle = false;
    }

private:
    void toggleRecord() {
        m_recording = !m_recording;
        if (m_recording) {
            m_recIdx = 0;
            m_loopLen = 0;
            m_playPos = 0.0;
        }
    }

    std::vector<float> m_buf;
    int m_loopLen = 0;
    int m_recIdx = 0;
    double m_playPos = 0.0;
    bool m_recording = false;
    bool m_revToggle = false;
    bool m_lastRecBtn = false;
    bool m_lastClrBtn = false;
    bool m_lastRecTrig = false;
    bool m_lastRevTrig = false;
};

// ---------------------------------------------------------------------------
// GRANULITA - Stereo 8-Grain Pitch/Chord Granular Cloud + Reverb
// ---------------------------------------------------------------------------
class GranulitaModule : public CoreModuleBase {
public:
    static constexpr int kMaxGrains = 8;

    GranulitaModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("granulita"), ui, false, sr, bs),
          m_bufL(static_cast<size_t>(std::max(8192, sr * 2)), 0.0f),
          m_bufR(static_cast<size_t>(std::max(8192, sr * 2)), 0.0f),
          m_rng(31415) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    void process() override {
        const double blendKnob = clampVal(param(QStringLiteral("blend")), 0.0, 1.0);
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double chordKnob = clampVal(param(QStringLiteral("chord")), 0.0, 1.0);
        const double countKnob = clampVal(param(QStringLiteral("count")), 0.0, 1.0);
        const double lenKnob = clampVal(param(QStringLiteral("length")), 0.0, 1.0);
        const double verbAmt = clampVal(param(QStringLiteral("verb")), 0.0, 1.0);
        const int dirMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("direction"))), 0.0, 2.0));
        const int hitMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("hitMode"))), 0.0, 2.0));

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *hit = m_inputs[QStringLiteral("hit")].data();
        const float *blendCv = m_inputs[QStringLiteral("blendCV")].data();
        const float *pitchCv = m_inputs[QStringLiteral("pitchCV")].data();
        const float *chordCv = m_inputs[QStringLiteral("chordCV")].data();
        const float *countCv = m_inputs[QStringLiteral("countCV")].data();
        const float *lenCv = m_inputs[QStringLiteral("lengthCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const int bufLen = static_cast<int>(m_bufL.size());
        const double sr = static_cast<double>(m_sampleRate);
        static const double kChordRatios[4][4] = {
            {1.0, 1.0, 1.0, 1.0},
            {1.0, 1.5, 2.0, 0.5},
            {1.0, 1.25, 1.5, 2.0},
            {1.0, 1.1892, 1.4983, 2.0},
        };

        int activeGrains = 0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool hHigh = std::isfinite(hit[i]) && hit[i] >= 1.0f;
            const bool hRise = hHigh && !m_lastHit;
            m_lastHit = hHigh;

            const bool frozen = (hitMode == 0 && hHigh);
            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            if (!frozen) {
                m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(dryL);
                m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(dryR);
                m_write = (m_write + 1) % bufLen;
            }

            const double grainLen = clampVal(expMap(clampVal(lenKnob + finiteOr(lenCv[i]) * 0.2, 0.0, 1.0), 0.015, 0.35) * sr,
                                             64.0, bufLen * 0.4);
            const int targetCount = std::clamp(static_cast<int>(std::round(1.0 + clampVal(countKnob + finiteOr(countCv[i]) * 0.2, 0.0, 1.0) * 7.0)),
                                               1, kMaxGrains);
            const double spawnInterval = std::max(64.0, grainLen / static_cast<double>(targetCount));

            bool shouldSpawn = false;
            if (hitMode == 2) {
                shouldSpawn = hRise;
            } else {
                m_spawnTimer -= 1.0;
                if (m_spawnTimer <= 0.0 || (hitMode == 1 && hRise)) {
                    shouldSpawn = true;
                    m_spawnTimer = spawnInterval;
                }
            }

            if (shouldSpawn) {
                for (int g = 0; g < kMaxGrains; ++g) {
                    if (!m_grains[static_cast<size_t>(g)].active) {
                        const double pNorm = clampVal(pitchKnob + finiteOr(pitchCv[i]) * 0.2, 0.0, 1.0);
                        const double baseRate = std::pow(2.0, (pNorm - 0.5) * 2.0);
                        const int chIdx = std::clamp(static_cast<int>(std::round(clampVal(chordKnob + finiteOr(chordCv[i]) * 0.2, 0.0, 1.0) * 3.0)), 0, 3);
                        const double chordMul = kChordRatios[chIdx][g & 3];
                        const bool rev = (dirMode == 0) || (dirMode == 1 && (g & 1));
                        const double jitter = m_rng.nextUnit() * 0.15 * sr;
                        m_grains[static_cast<size_t>(g)] = {
                            true,
                            static_cast<double>(m_write) - grainLen - jitter,
                            (rev ? -1.0 : 1.0) * baseRate * chordMul,
                            0.0,
                            1.0 / grainLen,
                            m_rng.nextUnit()
                        };
                        break;
                    }
                }
            }

            double wetL = 0.0;
            double wetR = 0.0;
            activeGrains = 0;
            for (auto &gr : m_grains) {
                if (!gr.active)
                    continue;
                ++activeGrains;
                const double win = 0.5 * (1.0 - std::cos(kTwoPi * gr.phase));
                const double sL = linearCircularRead(m_bufL.data(), bufLen, gr.pos) * win;
                const double sR = linearCircularRead(m_bufR.data(), bufLen, gr.pos) * win;
                wetL += sL * (1.0 - gr.pan * 0.45);
                wetR += sR * (0.55 + gr.pan * 0.45);
                gr.pos += gr.rate;
                gr.phase += gr.phaseInc;
                if (gr.phase >= 1.0)
                    gr.active = false;
            }
            const double norm = 1.0 / std::sqrt(static_cast<double>(std::max(1, activeGrains)));
            wetL *= norm;
            wetR *= norm;

            // Gentle integrated diffusion smear via `verb`
            m_verbL += 0.12 * (wetL - m_verbL);
            m_verbR += 0.12 * (wetR - m_verbR);
            wetL = linearInterpolate(wetL, m_verbL, verbAmt * 0.55);
            wetR = linearInterpolate(wetR, m_verbR, verbAmt * 0.55);

            const double blend = clampVal(blendKnob + finiteOr(blendCv[i]) * 0.2, 0.0, 1.0);
            outL[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryL, wetL, blend), 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(linearInterpolate(dryR, wetR, blend), 5.0));
        }

        m_leds[QStringLiteral("active")] = activeGrains > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_bufL.begin(), m_bufL.end(), 0.0f);
        std::fill(m_bufR.begin(), m_bufR.end(), 0.0f);
        for (auto &g : m_grains)
            g.active = false;
        m_write = 0;
        m_spawnTimer = 0.0;
        m_verbL = 0.0;
        m_verbR = 0.0;
    }

private:
    struct Grain {
        bool active = false;
        double pos = 0.0;
        double rate = 1.0;
        double phase = 0.0;
        double phaseInc = 0.001;
        double pan = 0.5;
    };

    std::vector<float> m_bufL, m_bufR;
    std::array<Grain, kMaxGrains> m_grains{};
    Pcg32 m_rng;
    int m_write = 0;
    double m_spawnTimer = 0.0;
    double m_verbL = 0.0;
    double m_verbR = 0.0;
    bool m_lastHit = false;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// VOCODER - 12-Band Analog Channel Vocoder with Formant Shift & Sibilance
// ---------------------------------------------------------------------------
class VocoderModule : public CoreModuleBase {
public:
    static constexpr int kBands = 12;

    VocoderModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vocoder"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        const double anaGain = clampVal(param(QStringLiteral("analysisGain")), 0.0, 2.0);
        const double carGain = clampVal(param(QStringLiteral("carrierGain")), 0.0, 2.0);
        const double atkSec = clampVal(param(QStringLiteral("attackMs")), 1.0, 50.0) * 0.001;
        const double relSec = clampVal(param(QStringLiteral("releaseMs")), 20.0, 500.0) * 0.001;
        const double shiftKnob = clampVal(param(QStringLiteral("shift")), -1.0, 1.0);
        const double sibilance = clampVal(param(QStringLiteral("sibilance")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *mod = m_inputs[QStringLiteral("modulator")].data();
        const float *car = m_inputs[QStringLiteral("carrier")].data();
        const float *shiftCv = m_inputs[QStringLiteral("shiftCv")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCv")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double atk = 1.0 - std::exp(-1.0 / (atkSec * sr));
        const double rel = 1.0 - std::exp(-1.0 / (relSec * sr));

        double modPk = 0.0, carPk = 0.0, outPk = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double mSig = finiteOr(mod[i]) * anaGain;
            const double cSig = finiteOr(car[i]) * carGain;
            modPk = std::max(modPk, std::abs(mSig));
            carPk = std::max(carPk, std::abs(cSig));

            const double shiftMul = std::pow(2.0, clampVal(shiftKnob + finiteOr(shiftCv[i]) * 0.2, -1.0, 1.0));
            double sum = 0.0;
            for (int b = 0; b < kBands; ++b) {
                const double t = static_cast<double>(b) / (kBands - 1);
                const double anaHz = expMap(t, 120.0, 5200.0);
                const double synHz = clampVal(anaHz * shiftMul, 80.0, sr * 0.42);
                const double mBand = m_ana[static_cast<size_t>(b)].process(mSig, anaHz, 4.5, sr).bp;
                const double envIn = std::abs(mBand);
                double &env = m_env[static_cast<size_t>(b)];
                env += (envIn - env) * (envIn > env ? atk : rel);

                const double cBand = m_syn[static_cast<size_t>(b)].process(cSig, synHz, 4.5, sr).bp;
                sum += cBand * env;
            }
            const double sib = m_sibHp.process(mSig, 5500.0, 0.8, sr).hp * sibilance * 0.5;
            const double wet = softLimitVoltage(sum * 0.9 + sib, 5.0);
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) * 0.1, 0.0, 1.0);
            const double y = softLimitVoltage(linearInterpolate(cSig, wet, mix), 5.0);
            out[i] = static_cast<float>(y);
            outPk = std::max(outPk, std::abs(y));
        }

        m_leds[QStringLiteral("analysis")] =
            clampVal(std::max(modPk / 5.0, m_leds[QStringLiteral("analysis")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("carrier")] =
            clampVal(std::max(carPk / 5.0, m_leds[QStringLiteral("carrier")] * m_ledDecay), 0.0, 1.0);
        m_leds[QStringLiteral("output")] =
            clampVal(std::max(outPk / 5.0, m_leds[QStringLiteral("output")] * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (int b = 0; b < kBands; ++b) {
            m_ana[static_cast<size_t>(b)].reset();
            m_syn[static_cast<size_t>(b)].reset();
        }
        m_env.fill(0.0);
        m_sibHp.reset();
    }

private:
    std::array<DrumSvf, kBands> m_ana{};
    std::array<DrumSvf, kBands> m_syn{};
    std::array<double, kBands> m_env{};
    DrumSvf m_sibHp;
    double m_ledDecay;
};

} // namespace

void appendFxModules(QList<ModuleDefinition> &out) {
    // DLY
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("feedback"), QStringLiteral("Fdbk"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 0.5),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("timeCV"), QStringLiteral("Time"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("feedbackCV"), QStringLiteral("Fdbk"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("mixCV"), QStringLiteral("Mix"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("dly");
        def.name = QStringLiteral("DLY");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<DlyModule>(ui, sr, bs); };
        out.append(def);
    }

    // TAPE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("level"), QStringLiteral("freeze"), QStringLiteral("clock"), QStringLiteral("dropout")};
        ui.knobs = {
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("feedback"), QStringLiteral("Fdbk"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 0.45, 0.0, true),
            makeKnob(QStringLiteral("drive"), QStringLiteral("Drv"), 0.0, 1.0, 0.25, 0.0, true),
            makeKnob(QStringLiteral("age"), QStringLiteral("Age"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("lowCut"), QStringLiteral("LoC"), 0.0, 1.0, 0.2, 0.0, true),
            makeKnob(QStringLiteral("wow"), QStringLiteral("Wow"), 0.0, 1.0, 0.15, 0.0, true),
            makeKnob(QStringLiteral("crinkle"), QStringLiteral("Crnk"), 0.0, 1.0, 0.05, 0.0, true),
            makeKnob(QStringLiteral("hiss"), QStringLiteral("Hiss"), 0.0, 1.0, 0.0, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("freeze"), QStringLiteral("Frz"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("recordMode"), QStringLiteral("Rec"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Clsc"), QStringLiteral("Stdo")}),
            makeSwitch(QStringLiteral("transport"), QStringLiteral("Trns"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Live"), QStringLiteral("Half"), QStringLiteral("Stop")}),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("headMode"), QStringLiteral("Head"), 1.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("H1"), QStringLiteral("H1+2"), QStringLiteral("H123")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("timeCV"), QStringLiteral("Time"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("speedCV"), QStringLiteral("Spd"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("feedbackCV"), QStringLiteral("Fdbk"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("mixCV"), QStringLiteral("Mix"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("tap"), QStringLiteral("Tap"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("freezeGate"), QStringLiteral("Frz"), SignalType::Gate, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("tape");
        def.name = QStringLiteral("TAPE");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<TapeModule>(ui, sr, bs); };
        out.append(def);
    }

    // CHORUS
    {
        UiContract ui;
        ui.leds = {QStringLiteral("lfo")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("depth"), QStringLiteral("Depth"), 0.0, 1.0, 0.5),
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
        def.id = QStringLiteral("chorus");
        def.name = QStringLiteral("CHORUS");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ChorusModule>(ui, sr, bs); };
        out.append(def);
    }

    // PHASER
    {
        UiContract ui;
        ui.leds = {QStringLiteral("lfo")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("depth"), QStringLiteral("Depth"), 0.0, 1.0, 0.7),
            makeKnob(QStringLiteral("feedback"), QStringLiteral("Fdbk"), 0.0, 1.0, 0.5),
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
        def.id = QStringLiteral("phaser");
        def.name = QStringLiteral("PHASER");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<PhaserModule>(ui, sr, bs); };
        out.append(def);
    }

    // FLANGER
    {
        UiContract ui;
        ui.leds = {QStringLiteral("lfo")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate"), QStringLiteral("Rate"), 0.0, 1.0, 0.3),
            makeKnob(QStringLiteral("depth"), QStringLiteral("Depth"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("feedback"), QStringLiteral("Fdbk"), 0.0, 1.0, 0.5),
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
        def.id = QStringLiteral("flanger");
        def.name = QStringLiteral("FLANGER");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-seven");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<FlangerModule>(ui, sr, bs); };
        out.append(def);
    }

    // VERB
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("damp"), QStringLiteral("Damp"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("lowCut"), QStringLiteral("Low"), 0.0, 400.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("preDelay"), QStringLiteral("Pre"), 0.0, 120.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("modDepth"), QStringLiteral("Mod"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 0.5, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("Hall"), QStringLiteral("Smll"), QStringLiteral("Drty")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audioL"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("audioR"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("mixCV"), QStringLiteral("Mix"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("verb");
        def.name = QStringLiteral("VERB");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<VerbModule>(ui, sr, bs); };
        out.append(def);
    }

    // SHIMMER
    {
        UiContract ui;
        ui.leds = {QStringLiteral("input"), QStringLiteral("tail"), QStringLiteral("pitched"), QStringLiteral("frozen")};
        ui.knobs = {
            makeKnob(QStringLiteral("decay"), QStringLiteral("Dcy"), 0.0, 1.0, 0.55, 0.0, true),
            makeKnob(QStringLiteral("size"), QStringLiteral("Size"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("diffusion"), QStringLiteral("Diff"), 0.0, 1.0, 0.75, 0.0, true),
            makeKnob(QStringLiteral("preDelay"), QStringLiteral("Pre"), 0.0, 1.0, 0.15, 0.0, true),
            makeKnob(QStringLiteral("damp"), QStringLiteral("Damp"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("lowCut"), QStringLiteral("LowC"), 40.0, 400.0, 80.0, 0.0, true),
            makeKnob(QStringLiteral("modDepth"), QStringLiteral("Mod"), 0.0, 1.0, 0.25, 0.0, true),
            makeKnob(QStringLiteral("interval"), QStringLiteral("Int"), -12.0, 12.0, 12.0, 1.0, true),
            makeKnob(QStringLiteral("shimmer"), QStringLiteral("Shim"), 0.0, 1.0, 0.35, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 0.35, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("route"), QStringLiteral("Rte"), 1.0, {0.0, 1.0},
                       {QStringLiteral("In"), QStringLiteral("Rgn")}),
        };
        ui.buttons = {
            makeButton(QStringLiteral("freeze"), QStringLiteral("Frz"), 0.0, true, false),
            makeButton(QStringLiteral("clear"), QStringLiteral("Clr"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("In L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("decayCV"), QStringLiteral("Dcy"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("dampCV"), QStringLiteral("Dmp"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("shimmerCV"), QStringLiteral("Shm"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("intervalCV"), QStringLiteral("Int"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("mixCV"), QStringLiteral("Mix"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("freezeGate"), QStringLiteral("Frz"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("clearTrig"), QStringLiteral("Clr"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("Out L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("shimmer");
        def.name = QStringLiteral("SHIMMER");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ShimmerModule>(ui, sr, bs); };
        out.append(def);
    }

    // LOOP
    {
        UiContract ui;
        ui.leds = {QStringLiteral("recording"), QStringLiteral("playing"), QStringLiteral("hasLoop")};
        ui.knobs = {
            makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 0.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0, 0.0, true),
            makeKnob(QStringLiteral("level"), QStringLiteral("Lvl"), 0.0, 1.0, 0.8, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("reverse"), QStringLiteral("Rev"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("halfSpeed"), QStringLiteral("1/2"), 0.0, {0.0, 1.0}),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0, 3.0}),
            makeButton(QStringLiteral("record"), QStringLiteral("Rec"), 0.0, true, false),
            makeButton(QStringLiteral("clear"), QStringLiteral("Clr"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("in"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("recTrig"), QStringLiteral("Rec"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reverseTrig"), QStringLiteral("Rev"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("loop");
        def.name = QStringLiteral("LOOP");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<LoopModule>(ui, sr, bs); };
        out.append(def);
    }

    // GRANULITA
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("blend"), QStringLiteral("Blnd"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("pitch"), QStringLiteral("Ptch"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("chord"), QStringLiteral("Chrd"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("voice"), QStringLiteral("Voic"), 0.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("verb"), QStringLiteral("Verb"), 0.0, 1.0, 0.3, 0.0, true),
            makeKnob(QStringLiteral("count"), QStringLiteral("Cnt"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("length"), QStringLiteral("Len"), 0.0, 1.0, 0.3, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("direction"), QStringLiteral("Dir"), 1.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("REV"), QStringLiteral("BTH"), QStringLiteral("FWD")}),
            makeSwitch(QStringLiteral("hitMode"), QStringLiteral("Hit"), 1.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("FRZ"), QStringLiteral("SNC"), QStringLiteral("TRG")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("inL"), QStringLiteral("In L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("inR"), QStringLiteral("In R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("hit"), QStringLiteral("Hit"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("blendCV"), QStringLiteral("Blnd"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("pitchCV"), QStringLiteral("Ptch"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("chordCV"), QStringLiteral("Chrd"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("voiceCV"), QStringLiteral("Voic"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("verbCV"), QStringLiteral("Verb"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("countCV"), QStringLiteral("Cnt"), SignalType::Cv, true, 0.0, 5.0, 0.0),
            makePort(QStringLiteral("lengthCV"), QStringLiteral("Len"), SignalType::Cv, true, 0.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("Out L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("Out R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("granulita");
        def.name = QStringLiteral("GRANULITA");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<GranulitaModule>(ui, sr, bs); };
        out.append(def);
    }

    // VOCODER
    {
        UiContract ui;
        ui.leds = {QStringLiteral("analysis"), QStringLiteral("carrier"), QStringLiteral("output")};
        ui.knobs = {
            makeKnob(QStringLiteral("analysisGain"), QStringLiteral("Ana"), 0.0, 2.0, 1.0, 0.01, true),
            makeKnob(QStringLiteral("carrierGain"), QStringLiteral("Car"), 0.0, 2.0, 1.0, 0.01, true),
            makeKnob(QStringLiteral("attackMs"), QStringLiteral("Atk"), 1.0, 50.0, 5.0, 1.0, true),
            makeKnob(QStringLiteral("releaseMs"), QStringLiteral("Rel"), 20.0, 500.0, 120.0, 1.0, true),
            makeKnob(QStringLiteral("shift"), QStringLiteral("Shft"), -1.0, 1.0, 0.0, 0.01, true),
            makeKnob(QStringLiteral("sibilance"), QStringLiteral("Sib"), 0.0, 1.0, 0.25, 0.01, true),
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0, 0.01, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("modulator"), QStringLiteral("Mod"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("carrier"), QStringLiteral("Car"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("shiftCv"), QStringLiteral("Shft"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("mixCv"), QStringLiteral("Mix"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("vocoder");
        def.name = QStringLiteral("VOCODER");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<VocoderModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
