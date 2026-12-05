#include "core_modules.h"
#include "drum_synthesis.h"
#include "module_base.h"

#include <array>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// DLY - Interpolated Feedback Audio Delay (Exact 0-1000ms + 8kHz Feedback LPF)
// ---------------------------------------------------------------------------
class DlyModule : public CoreModuleBase {
public:
    DlyModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("dly"), ui, false, sr, bs),
          m_buf(static_cast<size_t>(std::max(4096, sr + 4)), 0.0f),
          m_lpCoeff(1.0 - std::exp(-kTwoPi * 8000.0 / sr)) {}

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
            const double tNorm = clampVal(timeKnob + finiteOr(timeCv[i]) / 5.0, 0.0, 1.0);
            const double delaySamples = clampVal(tNorm * sr, 1.0, static_cast<double>(bufLen - 2));
            const double fb = clampVal(fbKnob + finiteOr(fbCv[i]) / 5.0, 0.0, 0.99);
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) / 5.0, 0.0, 1.0);

            const double dry = finiteOr(audio[i]);
            const double wet = linearCircularRead(m_buf.data(), bufLen, static_cast<double>(m_write) - delaySamples);
            m_lpState = quietVal(m_lpState + m_lpCoeff * (wet - m_lpState));
            m_buf[static_cast<size_t>(m_write)] = static_cast<float>(softLimitVoltage(dry + m_lpState * fb, 5.0));
            m_write = (m_write + 1) % bufLen;

            const double y = softLimitVoltage(dry * (1.0 - mix) + wet * mix, 5.0);
            out[i] = static_cast<float>(y);
            peak = std::max(peak, std::abs(wet));
        }

        m_leds[QStringLiteral("active")] = clampVal(peak / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_buf.begin(), m_buf.end(), 0.0f);
        m_write = 0;
        m_lpState = 0.0;
    }

private:
    std::vector<float> m_buf;
    double m_lpCoeff;
    double m_lpState = 0.0;
    int m_write = 0;
};

// ---------------------------------------------------------------------------
// TAPE - Stereo Multi-Head Tape Echo with Wow, Crinkle, Age, Freeze & Tap
// ---------------------------------------------------------------------------
class TapeModule : public CoreModuleBase {
public:
    static constexpr double kMinDelayMs = 50.0;
    static constexpr double kMaxDelayMs = 2500.0;
    static constexpr double kOutputLimit = 5.0;

    TapeModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("tape"), ui, false, sr, bs),
          m_bufL(static_cast<size_t>(std::max(16384, sr * 4)), 0.0f),
          m_bufR(static_cast<size_t>(std::max(16384, sr * 4)), 0.0f),
          m_rng(201),
          m_timeSlew(sr, 40.0),
          m_clockPulseWidth(std::max(4, static_cast<int>(sr * 0.01))) {
        m_timeSlew.reset(expMap(0.45, kMinDelayMs, kMaxDelayMs));
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    static double softSaturateVolts(double input, double drive) {
        const double gain = 1.0 + clampVal(drive, 0.0, 1.0) * 8.0;
        const double driven = std::tanh((input / kOutputLimit) * gain) / std::tanh(gain) * kOutputLimit;
        return input * (1.0 - drive * 0.35) + driven * drive * 0.35;
    }

    static double feedbackSaturate(double value) {
        static const double kNorm = std::tanh(1.5);
        return std::tanh((value / kOutputLimit) * 1.5) / kNorm * kOutputLimit;
    }

    void process() override {
        const double timeKnob = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double fbKnob = clampVal(param(QStringLiteral("feedback")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double drive = clampVal(param(QStringLiteral("drive")), 0.0, 1.0);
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
        const double hpCut = clampVal(20.0 * std::pow(50.0, lowCut), 1.0, sr * 0.45);
        const double lpCut = clampVal(18000.0 * std::pow(1200.0 / 18000.0, age), 1.0, sr * 0.45);
        const double hpAlpha = clampVal(std::exp(-kTwoPi * hpCut / sr), 0.0, 1.0);
        const double lpCoeff = clampVal(1.0 - std::exp(-kTwoPi * lpCut / sr), 0.0, 1.0);
        const double recordHiss = std::max(0.0, age - 0.5) * std::max(0.0, crinkle - 0.2) * 0.015;
        const double playbackHiss = hiss * 5.0 * std::sqrt(3.0) * std::pow(10.0, -55.0 / 20.0);

        // Exact eurorack-js HEAD_CONFIGS
        static constexpr double kMultiRatios[4] = {0.25, 0.5, 0.75, 1.0};
        static constexpr double kMultiGains[4] = {0.35 / 2.45, 0.45 / 2.45, 0.65 / 2.45, 1.0 / 2.45};
        static constexpr double kTripRatios[4] = {1.0 / 6.0, 1.0 / 3.0, 2.0 / 3.0, 1.0};
        static constexpr double kTripGains[4] = {0.35 / 2.60, 0.50 / 2.60, 0.75 / 2.60, 1.0 / 2.60};

        double peak = 0.0;
        bool frozen = false;
        bool dropout = false;

        for (int i = 0; i < m_blockSize; ++i) {
            ++m_sinceTap;
            const bool tHigh = std::isfinite(tap[i]) && tap[i] >= 2.5f;
            if (tHigh && !m_lastTap) {
                if (m_hasTap && m_sinceTap > 200 && m_sinceTap < bufLen - 64)
                    m_tapDelayMs = clampVal(static_cast<double>(m_sinceTap) * 1000.0 / sr, kMinDelayMs, kMaxDelayMs);
                m_sinceTap = 0;
                m_hasTap = true;
            }
            m_lastTap = tHigh;

            frozen = freezeSw || (std::isfinite(frzGate[i]) && frzGate[i] >= 1.0f);
            const double targetMs = m_hasTap
                                        ? m_tapDelayMs
                                        : expMap(clampVal(timeKnob + finiteOr(timeCv[i]) / 10.0, 0.0, 1.0),
                                                 kMinDelayMs, kMaxDelayMs);
            if (!m_delayInitialized) {
                m_timeSlew.reset(targetMs);
                m_delayInitialized = true;
            }
            double baseDelay = (m_timeSlew.process(targetMs) * 0.001) * sr;
            const double speedMod = std::pow(2.0, clampVal(finiteOr(speedCv[i]) * 0.2, -1.0, 1.0));
            if (transport == 1)
                baseDelay *= 2.0;
            baseDelay = clampVal(baseDelay / speedMod, 16.0, static_cast<double>(bufLen - 32));

            m_wowPhase = wrapPhase(m_wowPhase + 0.55 / sr);
            m_flutterPhase = wrapPhase(m_flutterPhase + 5.8 / sr);
            const double modOffset = (std::sin(kTwoPi * m_wowPhase) * wow * 0.0035
                                      + std::sin(kTwoPi * m_flutterPhase) * crinkle * 0.001) * sr;

            m_clockCounter += 1.0;
            if (m_clockCounter >= baseDelay) {
                m_clockCounter -= baseDelay;
                m_clockLeft = m_clockPulseWidth;
            }

            double headL = 0.0;
            double headR = 0.0;
            if (headMode == 0) {
                const double d = clampVal(baseDelay + modOffset, 8.0, static_cast<double>(bufLen - 8));
                headL = linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - d);
                headR = linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - d);
            } else {
                const double *ratios = (headMode == 1) ? kMultiRatios : kTripRatios;
                const double *gains = (headMode == 1) ? kMultiGains : kTripGains;
                for (int h = 0; h < 4; ++h) {
                    const double d = clampVal(baseDelay * ratios[h] + modOffset * ratios[h], 8.0,
                                              static_cast<double>(bufLen - 8));
                    headL += linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - d) * gains[h];
                    headR += linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - d) * gains[h];
                }
            }

            if (crinkle > 0.15 && m_rng.nextUnit() < crinkle * 0.0003)
                m_dropoutEnv = 0.35;
            m_dropoutEnv = std::min(1.0, m_dropoutEnv + 1.0 / (0.04 * sr));
            if (m_dropoutEnv < 0.85)
                dropout = true;
            headL *= m_dropoutEnv;
            headR *= m_dropoutEnv;

            // Exact eurorack-js 1-pole HPF -> 1-pole LPF
            m_hpOutL = quietVal(hpAlpha * (m_hpOutL + headL - m_hpInL));
            m_hpInL = headL;
            m_lpStateL = quietVal(m_lpStateL + lpCoeff * (m_hpOutL - m_lpStateL));

            m_hpOutR = quietVal(hpAlpha * (m_hpOutR + headR - m_hpInR));
            m_hpInR = headR;
            m_lpStateR = quietVal(m_lpStateR + lpCoeff * (m_hpOutR - m_lpStateR));

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            const double fb = clampVal(fbKnob + finiteOr(fbCv[i]) / 10.0, 0.0, 0.99);
            const double recNoiseL = m_rng.nextBipolar() * recordHiss;
            const double recNoiseR = m_rng.nextBipolar() * recordHiss;
            const double pbNoiseL = m_rng.nextBipolar() * playbackHiss;
            const double pbNoiseR = m_rng.nextBipolar() * playbackHiss;

            if (transport != 2) {
                if (!frozen) {
                    const double recL = clampVal(softSaturateVolts(dryL, drive) + feedbackSaturate(m_lpStateL) * fb + recNoiseL,
                                                 -kOutputLimit, kOutputLimit);
                    const double recR = clampVal(softSaturateVolts(dryR, drive) + feedbackSaturate(m_lpStateR) * fb + recNoiseR,
                                                 -kOutputLimit, kOutputLimit);
                    m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(recL);
                    m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(recR);
                }
                m_write = (m_write + 1) % bufLen;
            }

            const double headroom = 1.0 - std::max(0.0, fb - 0.68);
            const double audibleL = clampVal(m_lpStateL * headroom + pbNoiseL, -kOutputLimit, kOutputLimit);
            const double audibleR = clampVal(m_lpStateR * headroom + pbNoiseR, -kOutputLimit, kOutputLimit);
            const double mix = clampVal(mixKnob + finiteOr(mixCv[i]) / 10.0, 0.0, 1.0);
            const double yL = clampVal(dryL * (1.0 - mix) + audibleL * mix, -kOutputLimit, kOutputLimit);
            const double yR = clampVal(dryR * (1.0 - mix) + audibleR * mix, -kOutputLimit, kOutputLimit);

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
        m_delayInitialized = false;
        m_clockLeft = 0;
        m_clockCounter = 0.0;
        m_dropoutEnv = 1.0;
        m_hpInL = m_hpOutL = m_lpStateL = 0.0;
        m_hpInR = m_hpOutR = m_lpStateR = 0.0;
    }

private:
    std::vector<float> m_bufL;
    std::vector<float> m_bufR;
    Pcg32 m_rng;
    SlewFilter m_timeSlew;
    int m_clockPulseWidth;
    int m_write = 0;
    int m_sinceTap = 0;
    int m_clockLeft = 0;
    double m_tapDelayMs = 400.0;
    double m_clockCounter = 0.0;
    double m_wowPhase = 0.0;
    double m_flutterPhase = 0.0;
    double m_dropoutEnv = 1.0;
    double m_hpInL = 0.0, m_hpOutL = 0.0, m_lpStateL = 0.0;
    double m_hpInR = 0.0, m_hpOutR = 0.0, m_lpStateR = 0.0;
    bool m_hasTap = false;
    bool m_lastTap = false;
    bool m_delayInitialized = false;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// CHORUS - Stereo Quadrature Modulated BBD Chorus (20ms +/- 10ms, 0.1-5Hz)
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
        const double rateHz = 0.1 + clampVal(param(QStringLiteral("rate")), 0.0, 1.0) * 4.9;
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const int bufLen = static_cast<int>(m_bufL.size());
        const double sr = static_cast<double>(m_sampleRate);
        const double baseSamples = 0.020 * sr;
        const double modSamples = 0.010 * sr * depth;

        for (int i = 0; i < m_blockSize; ++i) {
            const double lfoL = std::sin(kTwoPi * m_phase);
            const double lfoR = std::cos(kTwoPi * m_phase);
            m_phase = wrapPhase(m_phase + rateHz / sr);

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(dryL);
            m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(dryR);

            const double dL = clampVal(baseSamples + lfoL * modSamples, 1.0, bufLen - 2.0);
            const double dR = clampVal(baseSamples + lfoR * modSamples, 1.0, bufLen - 2.0);
            const double wetL = linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - dL);
            const double wetR = linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - dR);
            m_write = (m_write + 1) % bufLen;

            outL[i] = static_cast<float>(softLimitVoltage(dryL * (1.0 - mix) + wetL * mix, 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(dryR * (1.0 - mix) + wetR * mix, 5.0));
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
// PHASER - Stereo 6-Stage Allpass Phaser (Exact eurorack-js DSP)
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
        const double rateHz = 0.1 + clampVal(param(QStringLiteral("rate")), 0.0, 1.0) * 4.9;
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double fb = clampVal(param(QStringLiteral("feedback")), 0.0, 1.0) * 0.9;
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        for (int i = 0; i < m_blockSize; ++i) {
            const double lfo = (std::sin(kTwoPi * m_phase) + 1.0) * 0.5;
            m_phase = wrapPhase(m_phase + rateHz / sr);
            const double freq = 200.0 + lfo * depth * 3800.0;
            const double tanVal = std::tan(kPi * clampVal(freq / sr, 0.001, 0.42));
            const double coef = (tanVal - 1.0) / (tanVal + 1.0);

            const double ins[2] = {finiteOr(inL[i]), finiteOr(inR[i])};
            double outs[2] = {0.0, 0.0};

            for (int c = 0; c < 2; ++c) {
                double s = ins[c] + m_fbState[c] * fb;
                for (int st = 0; st < 6; ++st) {
                    const double y = coef * s + m_ap[c][static_cast<size_t>(st)];
                    m_ap[c][static_cast<size_t>(st)] = quietVal(s - coef * y);
                    s = y;
                }
                m_fbState[c] = softLimitVoltage(s, 5.0);
                outs[c] = softLimitVoltage(ins[c] * (1.0 - mix) + s * mix, 5.0);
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
// FLANGER - Stereo Short-Delay Comb Flanger (Bipolar Feedback + 180° Stereo)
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
        const double rateHz = 0.05 + clampVal(param(QStringLiteral("rate")), 0.0, 1.0) * 1.95;
        const double depth = clampVal(param(QStringLiteral("depth")), 0.0, 1.0);
        const double fb = (clampVal(param(QStringLiteral("feedback")), 0.0, 1.0) * 2.0 - 1.0) * 0.9;
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const int bufLen = static_cast<int>(m_bufL.size());
        const double sr = static_cast<double>(m_sampleRate);

        for (int i = 0; i < m_blockSize; ++i) {
            const double sVal = std::sin(kTwoPi * m_phase);
            m_phase = wrapPhase(m_phase + rateHz / sr);
            const double lfoL = (sVal + 1.0) * 0.5;
            const double lfoR = (-sVal + 1.0) * 0.5;

            const double dL = clampVal((0.002 + lfoL * depth * 0.005) * sr, 1.0, bufLen - 2.0);
            const double dR = clampVal((0.002 + lfoR * depth * 0.005) * sr, 1.0, bufLen - 2.0);
            const double wetL = linearCircularRead(m_bufL.data(), bufLen, static_cast<double>(m_write) - dL);
            const double wetR = linearCircularRead(m_bufR.data(), bufLen, static_cast<double>(m_write) - dR);

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(softLimitVoltage(dryL + wetL * fb, 5.0));
            m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(softLimitVoltage(dryR + wetR * fb, 5.0));
            m_write = (m_write + 1) % bufLen;

            outL[i] = static_cast<float>(softLimitVoltage(dryL * (1.0 - mix) + wetL * mix, 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(dryR * (1.0 - mix) + wetR * mix, 5.0));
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
// VERB - Stereo Freeverb (8 Parallel Combs + 4 Series Allpass + 6-Tap Early Reflections)
// ---------------------------------------------------------------------------
class VerbModule : public CoreModuleBase {
public:
    static constexpr int kCombCount = 8;
    static constexpr int kAllpassCount = 4;
    static constexpr int kEarlyCount = 6;
    static constexpr int kStereoSpread = 23;

    struct Comb {
        std::vector<float> buffer;
        int index = 0;
        double filterStore = 0.0;
    };

    struct Allpass {
        std::vector<float> buffer;
        int index = 0;
    };

    VerbModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("verb"), ui, false, sr, bs),
          m_preL(static_cast<size_t>(static_cast<int>(std::ceil(sr * 0.12)) + 2), 0.0f),
          m_preR(static_cast<size_t>(static_cast<int>(std::ceil(sr * 0.12)) + 2), 0.0f),
          m_smooth(1.0 - std::exp(-1.0 / (0.015 * sr))),
          m_phaseStep(kTwoPi * 0.31 / sr) {
        static constexpr int kCombDelays[kCombCount] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
        static constexpr int kAllpassDelays[kAllpassCount] = {556, 441, 341, 225};
        static constexpr double kEarlyL[kEarlyCount] = {0.011, 0.017, 0.023, 0.031, 0.041, 0.053};
        static constexpr double kEarlyR[kEarlyCount] = {0.013, 0.019, 0.029, 0.037, 0.047, 0.059};

        const double rateScale = static_cast<double>(sr) / 44100.0;
        for (int c = 0; c < kCombCount; ++c) {
            m_combsL[static_cast<size_t>(c)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor(kCombDelays[c] * rateScale)) + 1), 0.0f);
            m_combsR[static_cast<size_t>(c)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor((kCombDelays[c] + kStereoSpread) * rateScale)) + 1), 0.0f);
        }
        for (int a = 0; a < kAllpassCount; ++a) {
            m_allpassL[static_cast<size_t>(a)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor(kAllpassDelays[a] * rateScale)) + 1), 0.0f);
            m_allpassR[static_cast<size_t>(a)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor((kAllpassDelays[a] + kStereoSpread) * rateScale)) + 1), 0.0f);
        }
        const int earlyBufLen = static_cast<int>(std::floor(0.059 * sr)) + 2;
        m_earlyL.assign(static_cast<size_t>(earlyBufLen), 0.0f);
        m_earlyR.assign(static_cast<size_t>(earlyBufLen), 0.0f);
        for (int t = 0; t < kEarlyCount; ++t) {
            m_earlyTapL[static_cast<size_t>(t)] = static_cast<int>(std::floor(kEarlyL[t] * sr));
            m_earlyTapR[static_cast<size_t>(t)] = static_cast<int>(std::floor(kEarlyR[t] * sr));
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
        static constexpr double kEarlyGains[kEarlyCount] = {0.35, 0.30, 0.25, 0.20, 0.15, 0.10};

        const double timeKnob = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double lowCut = std::max(8.0, clampVal(param(QStringLiteral("lowCut")), 0.0, 400.0));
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
        const double targetLowCoeff = 1.0 - std::exp(-kTwoPi * lowCut / sr);
        const double targetPre = preMs * sr / 1000.0;
        const double targetDepth = modDepth * sr * 0.0006;
        if (m_firstBlock) {
            m_lowCoeff = targetLowCoeff;
            m_preSamples = targetPre;
            m_depth = targetDepth;
            m_timeSmooth = timeKnob;
            m_dampSmooth = dampKnob;
            m_mixSmooth = mixKnob;
            m_firstBlock = false;
        }

        const int preLen = static_cast<int>(m_preL.size());
        const int earlyLen = static_cast<int>(m_earlyL.size());
        double peakLevel = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double inputL = finiteOr(inL[i]);
            const double inputR = finiteOr(inR[i]);

            m_timeSmooth += m_smooth * (timeKnob - m_timeSmooth);
            m_dampSmooth += m_smooth * (dampKnob - m_dampSmooth);
            m_mixSmooth += m_smooth * (mixKnob - m_mixSmooth);
            m_lowCoeff += m_smooth * (targetLowCoeff - m_lowCoeff);
            m_preSamples += m_smooth * (targetPre - m_preSamples);
            m_depth += m_smooth * (targetDepth - m_depth);

            const double feedbackScale = (mode == 1) ? 0.22 : 0.28;
            const double feedbackBase = (mode == 1) ? 0.62 : 0.70;
            const double feedback = feedbackBase + m_timeSmooth * feedbackScale;
            const double damp1 = m_dampSmooth * 0.4;
            const double damp2 = 1.0 - damp1;
            const double modulatedMix = clampVal(m_mixSmooth + finiteOr(mixCv[i]) / 10.0, 0.0, 1.0);

            m_dcL = quietVal(m_dcL + m_lowCoeff * (inputL - m_dcL));
            m_dcR = quietVal(m_dcR + m_lowCoeff * (inputR - m_dcR));
            m_preL[static_cast<size_t>(m_preIndex)] = static_cast<float>(quietVal(inputL - m_dcL));
            m_preR[static_cast<size_t>(m_preIndex)] = static_cast<float>(quietVal(inputR - m_dcR));
            const double sendL = linearCircularRead(m_preL.data(), preLen, static_cast<double>(m_preIndex) - m_preSamples);
            const double sendR = linearCircularRead(m_preR.data(), preLen, static_cast<double>(m_preIndex) - m_preSamples);
            m_preIndex = (m_preIndex + 1) % preLen;

            m_earlyL[static_cast<size_t>(m_earlyWrite)] = static_cast<float>(sendL);
            m_earlyR[static_cast<size_t>(m_earlyWrite)] = static_cast<float>(sendR);
            double earlyL = 0.0;
            double earlyR = 0.0;
            for (int t = 0; t < kEarlyCount; ++t) {
                const int idxL = (m_earlyWrite - m_earlyTapL[static_cast<size_t>(t)] + earlyLen) % earlyLen;
                const int idxR = (m_earlyWrite - m_earlyTapR[static_cast<size_t>(t)] + earlyLen) % earlyLen;
                earlyL += static_cast<double>(m_earlyL[static_cast<size_t>(idxL)]) * kEarlyGains[t];
                earlyR += static_cast<double>(m_earlyR[static_cast<size_t>(idxR)]) * kEarlyGains[t];
            }
            m_earlyWrite = (m_earlyWrite + 1) % earlyLen;

            double inputScaled = ((sendL + sendR) * 0.5 + (earlyL + earlyR) * 0.3) * 0.015;
            if (mode == 2)
                inputScaled = std::tanh(inputScaled * 8.0) / 8.0;

            double wetL = 0.0;
            double wetR = 0.0;
            const bool moving = m_depth > 1e-5;
            const double offsetL = moving ? m_depth * (1.0 + std::sin(m_phase)) : 0.0;
            const double offsetR = moving ? m_depth * (1.0 + std::cos(m_phase)) : 0.0;
            m_phase += m_phaseStep;
            if (m_phase >= kTwoPi)
                m_phase -= kTwoPi;

            for (int c = 0; c < kCombCount; ++c) {
                Comb &cL = m_combsL[static_cast<size_t>(c)];
                const int lenL = static_cast<int>(cL.buffer.size());
                const double oL = moving ? linearCircularRead(cL.buffer.data(), lenL, cL.index + offsetL)
                                         : static_cast<double>(cL.buffer[static_cast<size_t>(cL.index)]);
                cL.filterStore = quietVal(oL * damp2 + cL.filterStore * damp1);
                cL.buffer[static_cast<size_t>(cL.index)] = static_cast<float>(quietVal(inputScaled + cL.filterStore * feedback));
                cL.index = (cL.index + 1) % lenL;
                wetL += oL;

                Comb &cR = m_combsR[static_cast<size_t>(c)];
                const int lenR = static_cast<int>(cR.buffer.size());
                const double oR = moving ? linearCircularRead(cR.buffer.data(), lenR, cR.index + offsetR)
                                         : static_cast<double>(cR.buffer[static_cast<size_t>(cR.index)]);
                cR.filterStore = quietVal(oR * damp2 + cR.filterStore * damp1);
                cR.buffer[static_cast<size_t>(cR.index)] = static_cast<float>(quietVal(inputScaled + cR.filterStore * feedback));
                cR.index = (cR.index + 1) % lenR;
                wetR += oR;
            }

            for (int a = 0; a < kAllpassCount; ++a) {
                Allpass &apL = m_allpassL[static_cast<size_t>(a)];
                const int lenL = static_cast<int>(apL.buffer.size());
                const double bufL = static_cast<double>(apL.buffer[static_cast<size_t>(apL.index)]);
                apL.buffer[static_cast<size_t>(apL.index)] = static_cast<float>(quietVal(wetL + bufL * 0.5));
                wetL = quietVal(bufL - wetL);
                apL.index = (apL.index + 1) % lenL;

                Allpass &apR = m_allpassR[static_cast<size_t>(a)];
                const int lenR = static_cast<int>(apR.buffer.size());
                const double bufR = static_cast<double>(apR.buffer[static_cast<size_t>(apR.index)]);
                apR.buffer[static_cast<size_t>(apR.index)] = static_cast<float>(quietVal(wetR + bufR * 0.5));
                wetR = quietVal(bufR - wetR);
                apR.index = (apR.index + 1) % lenR;
            }

            const double fullWetL = earlyL + wetL * 1.5;
            const double fullWetR = earlyR + wetR * 1.5;
            const double yL = softLimitVoltage(inputL * (1.0 - modulatedMix) + fullWetL * modulatedMix, 5.0);
            const double yR = softLimitVoltage(inputR * (1.0 - modulatedMix) + fullWetR * modulatedMix, 5.0);
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peakLevel = std::max(peakLevel, std::max(std::abs(yL), std::abs(yR)));
        }

        m_leds[QStringLiteral("active")] = clampVal(peakLevel / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_preL.begin(), m_preL.end(), 0.0f);
        std::fill(m_preR.begin(), m_preR.end(), 0.0f);
        std::fill(m_earlyL.begin(), m_earlyL.end(), 0.0f);
        std::fill(m_earlyR.begin(), m_earlyR.end(), 0.0f);
        for (auto &c : m_combsL) { std::fill(c.buffer.begin(), c.buffer.end(), 0.0f); c.index = 0; c.filterStore = 0.0; }
        for (auto &c : m_combsR) { std::fill(c.buffer.begin(), c.buffer.end(), 0.0f); c.index = 0; c.filterStore = 0.0; }
        for (auto &a : m_allpassL) { std::fill(a.buffer.begin(), a.buffer.end(), 0.0f); a.index = 0; }
        for (auto &a : m_allpassR) { std::fill(a.buffer.begin(), a.buffer.end(), 0.0f); a.index = 0; }
        m_preIndex = 0;
        m_earlyWrite = 0;
        m_dcL = m_dcR = 0.0;
        m_phase = 0.0;
        m_firstBlock = true;
    }

private:
    std::vector<float> m_preL, m_preR;
    std::vector<float> m_earlyL, m_earlyR;
    std::array<int, kEarlyCount> m_earlyTapL{}, m_earlyTapR{};
    std::array<Comb, kCombCount> m_combsL, m_combsR;
    std::array<Allpass, kAllpassCount> m_allpassL, m_allpassR;
    double m_smooth;
    double m_phaseStep;
    int m_preIndex = 0;
    int m_earlyWrite = 0;
    double m_dcL = 0.0, m_dcR = 0.0;
    double m_lowCoeff = 0.0, m_preSamples = 0.0, m_depth = 0.0, m_phase = 0.0;
    double m_timeSmooth = 0.5, m_dampSmooth = 0.5, m_mixSmooth = 0.5;
    bool m_firstBlock = true;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// SHIMMER - 8-Line Hadamard FDN Pitch-Shifted Shimmer Reverb (Exact eurorack-js)
// ---------------------------------------------------------------------------
class ShimmerModule : public CoreModuleBase {
public:
    static constexpr double kH8Scale = 0.35355339059327376; // 1 / sqrt(8)

    ShimmerModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("shimmer"), ui, false, sr, bs),
          m_maxPreDelay(static_cast<int>(std::ceil(sr * 0.5))),
          m_preDelayL(static_cast<size_t>(m_maxPreDelay + 4), 0.0f),
          m_preDelayR(static_cast<size_t>(m_maxPreDelay + 4), 0.0f),
          m_pitchWindow(sr * 0.08),
          m_pitchMinDelay(sr * 0.002),
          m_pitchBufL(static_cast<size_t>(static_cast<int>(std::ceil(sr * 0.082)) + 4), 0.0f),
          m_pitchBufR(static_cast<size_t>(static_cast<int>(std::ceil(sr * 0.082)) + 4), 0.0f),
          m_freezeRamp(std::max(1, static_cast<int>(std::llround(sr * 0.01)))),
          m_clearFade(std::max(1, static_cast<int>(std::llround(sr * 0.005)))),
          m_ledCoeff(1.0 - std::exp(-1.0 / (sr * 0.05))),
          m_logAttenPerSample(-3.0 * std::log(10.0) / sr) {
        static constexpr double kFdnMs[8] = {29.7, 33.1, 37.9, 41.3, 43.7, 47.9, 53.3, 59.9};
        static constexpr double kModHz[8] = {0.071, 0.089, 0.113, 0.137, 0.163, 0.191, 0.223, 0.257};
        static constexpr double kDiffL[4] = {4.3, 6.1, 8.9, 12.7};
        static constexpr double kDiffR[4] = {4.9, 6.7, 9.7, 13.7};

        for (int s = 0; s < 4; ++s) {
            m_diffBufL[static_cast<size_t>(s)].assign(
                static_cast<size_t>(std::max(1, static_cast<int>(std::llround(kDiffL[s] * sr / 1000.0)))), 0.0f);
            m_diffBufR[static_cast<size_t>(s)].assign(
                static_cast<size_t>(std::max(1, static_cast<int>(std::llround(kDiffR[s] * sr / 1000.0)))), 0.0f);
        }
        for (int l = 0; l < 8; ++l) {
            m_nominalDelay[static_cast<size_t>(l)] = kFdnMs[l] * sr / 1000.0;
            const int maxLen = static_cast<int>(std::ceil(m_nominalDelay[static_cast<size_t>(l)] * std::sqrt(2.0) + sr * 0.00125)) + 4;
            m_fdnBuf[static_cast<size_t>(l)].assign(static_cast<size_t>(maxLen), 0.0f);
            m_modPhases[static_cast<size_t>(l)] = static_cast<double>(l) / 8.0;
            m_modInc[static_cast<size_t>(l)] = kModHz[l] / sr;
        }
        m_decaySlew.setup(sr, 20.0);
        m_sizeSlew.setup(sr, 100.0);
        m_diffSlew.setup(sr, 30.0);
        m_preSlew.setup(sr, 30.0);
        m_dampSlew.setup(sr, 10.0);
        m_hpPoleSlew.setup(sr, 20.0);
        m_modSlew.setup(sr, 50.0);
        m_ratioSlew.setup(sr, 30.0);
        m_shiftMorphSlew.setup(sr, 30.0);
        m_shimSlew.setup(sr, 20.0);
        m_mixSlew.setup(sr, 5.0);
        m_routeSlew.setup(sr, 50.0);
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("inR"))
            m_inRConnected = false;
    }

    static double flushShim(double v) {
        return (!std::isfinite(v) || std::abs(v) < 1e-20) ? 0.0 : v;
    }

    static double guardInternal(double v) {
        return clampVal(finiteOr(v), -20.0, 20.0);
    }

    static double onePoleCoeff(double cutoff, double sr) {
        const double f = clampVal(cutoff, 1.0, sr * 0.45);
        const double c = std::cos(kTwoPi * f / sr);
        const double pole = 2.0 - c - std::sqrt((2.0 - c) * (2.0 - c) - 1.0);
        return 1.0 - pole;
    }

    static void applyHadamard8(std::array<double, 8> &v) {
        for (int base = 0; base < 8; base += 4) {
            const double s0 = v[static_cast<size_t>(base)] + v[static_cast<size_t>(base + 1)];
            const double d0 = v[static_cast<size_t>(base)] - v[static_cast<size_t>(base + 1)];
            const double s1 = v[static_cast<size_t>(base + 2)] + v[static_cast<size_t>(base + 3)];
            const double d1 = v[static_cast<size_t>(base + 2)] - v[static_cast<size_t>(base + 3)];
            v[static_cast<size_t>(base)] = s0 + s1;
            v[static_cast<size_t>(base + 1)] = d0 + d1;
            v[static_cast<size_t>(base + 2)] = s0 - s1;
            v[static_cast<size_t>(base + 3)] = d0 - d1;
        }
        for (int i = 0; i < 4; ++i) {
            const double a = v[static_cast<size_t>(i)];
            const double b = v[static_cast<size_t>(i + 4)];
            v[static_cast<size_t>(i)] = (a + b) * kH8Scale;
            v[static_cast<size_t>(i + 4)] = (a - b) * kH8Scale;
        }
    }

    static double processDiffusers(double val, std::array<std::vector<float>, 4> &bufs,
                                   std::array<int, 4> &idxs, double coeff) {
        double out = val;
        for (int st = 0; st < 4; ++st) {
            auto &b = bufs[static_cast<size_t>(st)];
            const int idx = idxs[static_cast<size_t>(st)];
            const double delayed = static_cast<double>(b[static_cast<size_t>(idx)]);
            const double next = guardInternal(delayed - coeff * out);
            b[static_cast<size_t>(idx)] = static_cast<float>(flushShim(guardInternal(out + coeff * next)));
            out = next;
            idxs[static_cast<size_t>(st)] = (idx + 1 == static_cast<int>(b.size())) ? 0 : (idx + 1);
        }
        return flushShim(out);
    }

    void clearDelayAndFilterState() {
        std::fill(m_preDelayL.begin(), m_preDelayL.end(), 0.0f);
        std::fill(m_preDelayR.begin(), m_preDelayR.end(), 0.0f);
        m_preWrite = 0;
        for (auto &b : m_diffBufL) std::fill(b.begin(), b.end(), 0.0f);
        for (auto &b : m_diffBufR) std::fill(b.begin(), b.end(), 0.0f);
        m_diffIdxL.fill(0);
        m_diffIdxR.fill(0);
        for (auto &b : m_fdnBuf) std::fill(b.begin(), b.end(), 0.0f);
        m_fdnWrite.fill(0);
        m_liveDelay.fill(0.0);
        m_activeDelay.fill(0.0);
        m_frozenDelay.fill(0.0);
        m_hpIn.fill(0.0);
        m_hpOut.fill(0.0);
        m_lpState.fill(0.0);
        std::fill(m_pitchBufL.begin(), m_pitchBufL.end(), 0.0f);
        std::fill(m_pitchBufR.begin(), m_pitchBufR.end(), 0.0f);
        m_pitchFiltL.fill(0.0);
        m_pitchFiltR.fill(0.0);
        m_pitchWrite = 0;
        m_pitchPhase = 0.0;
        for (int l = 0; l < 8; ++l)
            m_modPhases[static_cast<size_t>(l)] = static_cast<double>(l) / 8.0;
        m_inLed = m_tailLed = m_pitchLed = 0.0;
    }

    void process() override {
        static constexpr int8_t kH8Rows[64] = {
            1, 1, 1, 1, 1, 1, 1, 1,
            1,-1, 1,-1, 1,-1, 1,-1,
            1, 1,-1,-1, 1, 1,-1,-1,
            1,-1,-1, 1, 1,-1,-1, 1,
            1, 1, 1, 1,-1,-1,-1,-1,
            1,-1, 1,-1,-1, 1,-1, 1,
            1, 1,-1,-1,-1,-1, 1, 1,
            1,-1,-1, 1,-1, 1, 1,-1
        };

        const double decayKnob = clampVal(param(QStringLiteral("decay")), 0.0, 1.0);
        const double sizeKnob = clampVal(param(QStringLiteral("size")), 0.0, 1.0);
        const double diffKnob = clampVal(param(QStringLiteral("diffusion")), 0.0, 1.0);
        const double preKnob = clampVal(param(QStringLiteral("preDelay")), 0.0, 1.0);
        const double dampKnob = clampVal(param(QStringLiteral("damp")), 0.0, 1.0);
        const double lowCut = clampVal(param(QStringLiteral("lowCut")), 40.0, 400.0);
        const double modKnob = clampVal(param(QStringLiteral("modDepth")), 0.0, 1.0);
        const int intKnob = static_cast<int>(clampVal(std::round(param(QStringLiteral("interval"))), -12.0, 12.0));
        const double shimKnob = clampVal(param(QStringLiteral("shimmer")), 0.0, 1.0);
        const double mixKnob = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double routeKnob = param(QStringLiteral("route")) >= 0.5 ? 1.0 : 0.0;
        const bool panelFreeze = param(QStringLiteral("freeze")) >= 0.5;
        const bool panelClear = param(QStringLiteral("clear")) >= 0.5;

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

        const double sr = static_cast<double>(m_sampleRate);
        const double poleTarget = std::exp(-kTwoPi * lowCut / sr);

        if (m_clearStage == 2) {
            clearDelayAndFilterState();
            m_clearGain = 0.0;
            m_clearRem = m_clearFade;
            m_clearStage = 3;
        }

        const int preLen = static_cast<int>(m_preDelayL.size());
        const int pBufLen = static_cast<int>(m_pitchBufL.size());

        for (int i = 0; i < m_blockSize; ++i) {
            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            const double tankInL = softLimitVoltage(dryL, 5.0);
            const double tankInR = softLimitVoltage(dryR, 5.0);

            const bool jackClear = std::isfinite(clrTrig[i]) && clrTrig[i] >= 1.0f;
            if ((panelClear && !m_lastPanelClear) || (jackClear && !m_lastJackClear)) {
                m_clearStartGain = m_clearGain;
                m_clearRem = m_clearFade;
                m_clearStage = 1;
            }
            m_lastPanelClear = panelClear;
            m_lastJackClear = jackClear;

            const double decayTarget = clampVal(decayKnob + finiteOr(dcyCv[i]) / 5.0, 0.0, 1.0);
            const double dampTarget = clampVal(dampKnob + finiteOr(dmpCv[i]) / 5.0, 0.0, 1.0);
            const double shimTarget = clampVal(shimKnob + finiteOr(shmCv[i]) / 5.0, 0.0, 1.0);
            const double mixTarget = clampVal(mixKnob + finiteOr(mixCv[i]) / 5.0, 0.0, 1.0);
            const int semi = static_cast<int>(clampVal(std::round(intKnob + finiteOr(intCv[i]) * 2.4), -12.0, 12.0));
            static constexpr double kSemiRatios[25] = {
                0.5000000000000000, 0.5297315471796477, 0.5612310241546865, 0.5946035575013605,
                0.6299605249474366, 0.6674199270850172, 0.7071067811865476, 0.7491535384383408,
                0.7937005259840998, 0.8408964152537145, 0.8908987181403393, 0.9438743126816935,
                1.0000000000000000, 1.0594630943592953, 1.1224620483093730, 1.1892071150027210,
                1.2599210498948732, 1.3348398541700344, 1.4142135623730951, 1.4983070768766815,
                1.5874010519681994, 1.6817928305074290, 1.7817974362806785, 1.8877486253633869,
                2.0000000000000000
            };
            const double ratioTarget = kSemiRatios[semi + 12];

            const double decay = m_decaySlew.process(decayTarget);
            const double size = m_sizeSlew.process(sizeKnob);
            const double diffusion = m_diffSlew.process(diffKnob);
            const double preDelay = m_preSlew.process(preKnob);
            const double damp = m_dampSlew.process(dampTarget);
            const double dcPole = m_hpPoleSlew.process(poleTarget);
            const double modDepth = m_modSlew.process(modKnob);
            const double ratio = m_ratioSlew.process(ratioTarget);
            const double shiftMorph = m_shiftMorphSlew.process(semi == 0 ? 0.0 : 1.0);
            const double shimmerAmt = m_shimSlew.process(shimTarget);
            const double mix = m_mixSlew.process(mixTarget);
            const double route = m_routeSlew.process(routeKnob);

            if (size != m_cachedSize) {
                m_sizeScale = fastExp2(size - 0.5);
                m_cachedSize = size;
            }
            const double modSamps = modDepth * sr * 0.00125;
            for (int l = 0; l < 8; ++l) {
                const size_t lu = static_cast<size_t>(l);
                m_liveDelay[lu] = clampVal(
                    m_nominalDelay[lu] * m_sizeScale + fastSinTurns(m_modPhases[lu]) * modSamps,
                    2.0, static_cast<double>(m_fdnBuf[lu].size() - 2));
            }

            const bool effFreeze = panelFreeze || (std::isfinite(frzGate[i]) && frzGate[i] >= 1.0f);
            const double fTarget = effFreeze ? 1.0 : 0.0;
            if (fTarget != m_freezeTarget) {
                m_freezeTarget = fTarget;
                if (fTarget == 1.0) {
                    for (int l = 0; l < 8; ++l)
                        m_frozenDelay[static_cast<size_t>(l)] = std::round(m_liveDelay[static_cast<size_t>(l)]);
                }
            }
            const double fStep = 1.0 / static_cast<double>(m_freezeRamp);
            if (m_freezeMorph < m_freezeTarget) m_freezeMorph = std::min(m_freezeTarget, m_freezeMorph + fStep);
            else if (m_freezeMorph > m_freezeTarget) m_freezeMorph = std::max(m_freezeTarget, m_freezeMorph - fStep);
            m_lastEffFreeze = effFreeze;

            const double inputGain = 1.0 - m_freezeMorph;
            m_preDelayL[static_cast<size_t>(m_preWrite)] = static_cast<float>(tankInL * inputGain);
            m_preDelayR[static_cast<size_t>(m_preWrite)] = static_cast<float>(tankInR * inputGain);
            const double preSamps = clampVal(0.5 * preDelay * preDelay * sr, 0.0, static_cast<double>(m_maxPreDelay));
            const double delayedL = linearCircularRead(m_preDelayL.data(), preLen, static_cast<double>(m_preWrite) - preSamps);
            const double delayedR = linearCircularRead(m_preDelayR.data(), preLen, static_cast<double>(m_preWrite) - preSamps);
            if (++m_preWrite >= preLen)
                m_preWrite = 0;

            const double diffCoeff = diffusion * 0.78;
            const double diffusedL = processDiffusers(delayedL, m_diffBufL, m_diffIdxL, diffCoeff);
            const double diffusedR = processDiffusers(delayedR, m_diffBufR, m_diffIdxR, diffCoeff);

            std::array<double, 8> fbVec{};
            for (int l = 0; l < 8; ++l) {
                const size_t lu = static_cast<size_t>(l);
                const double d = m_liveDelay[lu] + (m_frozenDelay[lu] - m_liveDelay[lu]) * m_freezeMorph;
                m_activeDelay[lu] = d;
                fbVec[lu] = guardInternal(linearCircularRead(
                    m_fdnBuf[lu].data(), static_cast<int>(m_fdnBuf[lu].size()),
                    static_cast<double>(m_fdnWrite[lu]) - d));
            }

            applyHadamard8(fbVec);
            const double wetL = fbVec[1];
            const double wetR = fbVec[2];

            const double pSrcL = diffusedL + (wetL - diffusedL) * route;
            const double pSrcR = diffusedR + (wetR - diffusedR) * route;
            if (damp != m_cachedDamp) {
                m_dampCutoff = std::min(18000.0 * fastExp2(damp * -5.169925001442312), sr * 0.45);
                m_dampCoeff = onePoleCoeff(m_dampCutoff, sr);
                m_cachedDamp = damp;
                m_cachedPitchRatio = -1.0;
            }
            if (std::abs(ratio - m_cachedPitchRatio) > 1e-6) {
                const double pitchLimit = sr * 0.45 / std::max(0.25, ratio);
                m_cachedPitchCoeff = (ratio > 1.0 && pitchLimit < m_dampCutoff)
                    ? onePoleCoeff(pitchLimit, sr)
                    : m_dampCoeff;
                m_cachedPitchRatio = ratio;
            }
            const double pitchCoeff = m_cachedPitchCoeff;

            // 4-pole anti-aliasing pre-filter + dual-head Hann stereo pitch shifter
            double pfL = pSrcL;
            double pfR = pSrcR;
            for (int pole = 0; pole < 4; ++pole) {
                m_pitchFiltL[static_cast<size_t>(pole)] = flushShim(
                    m_pitchFiltL[static_cast<size_t>(pole)] + pitchCoeff * (pfL - m_pitchFiltL[static_cast<size_t>(pole)]));
                m_pitchFiltR[static_cast<size_t>(pole)] = flushShim(
                    m_pitchFiltR[static_cast<size_t>(pole)] + pitchCoeff * (pfR - m_pitchFiltR[static_cast<size_t>(pole)]));
                pfL = m_pitchFiltL[static_cast<size_t>(pole)];
                pfR = m_pitchFiltR[static_cast<size_t>(pole)];
            }
            m_pitchBufL[static_cast<size_t>(m_pitchWrite)] = static_cast<float>(guardInternal(pfL));
            m_pitchBufR[static_cast<size_t>(m_pitchWrite)] = static_cast<float>(guardInternal(pfR));

            const double ph0 = m_pitchPhase;
            const double ph1 = wrapPhase(m_pitchPhase + 0.5);
            const double d0 = m_pitchMinDelay + ph0 * m_pitchWindow;
            const double d1 = m_pitchMinDelay + ph1 * m_pitchWindow;
            const double w0 = 0.5 - 0.5 * fastCosTurns(ph0);
            const double w1 = 1.0 - w0;
            const double shL = linearCircularRead(m_pitchBufL.data(), pBufLen, static_cast<double>(m_pitchWrite) - d0) * w0
                             + linearCircularRead(m_pitchBufL.data(), pBufLen, static_cast<double>(m_pitchWrite) - d1) * w1;
            const double shR = linearCircularRead(m_pitchBufR.data(), pBufLen, static_cast<double>(m_pitchWrite) - d0) * w0
                             + linearCircularRead(m_pitchBufR.data(), pBufLen, static_cast<double>(m_pitchWrite) - d1) * w1;
            if (++m_pitchWrite >= pBufLen)
                m_pitchWrite = 0;
            m_pitchPhase = wrapPhase(m_pitchPhase + (1.0 - ratio) / m_pitchWindow);
            const double pitchedL = pSrcL + (shL - pSrcL) * shiftMorph;
            const double pitchedR = pSrcR + (shR - pSrcR) * shiftMorph;

            const double inputShimmer = shimmerAmt * (1.0 - route);
            const double inputNorm = 1.0 / (1.0 + inputShimmer);
            const double injL = (diffusedL + inputShimmer * pitchedL) * inputNorm * inputGain;
            const double injR = (diffusedR + inputShimmer * pitchedR) * inputNorm * inputGain;
            const double regenAmt = shimmerAmt * route * (1.0 - m_freezeMorph);
            const double injSum = kH8Scale * injL + kH8Scale * injR;
            const double injDiff = kH8Scale * injL - kH8Scale * injR;

            if (decay != m_cachedDecay) {
                m_fbExponent = m_logAttenPerSample / (0.4 * std::pow(75.0, decay));
                m_cachedDecay = decay;
            }
            for (int l = 0; l < 8; ++l) {
                const size_t lu = static_cast<size_t>(l);
                double blended = fbVec[lu];
                if (regenAmt > 0.0) {
                    const double pFb = (kH8Rows[3 * 8 + l] * kH8Scale) * pitchedL
                                     + (kH8Rows[5 * 8 + l] * kH8Scale) * pitchedR;
                    blended += (pFb - blended) * regenAmt;
                }
                const double hp = flushShim(blended - m_hpIn[lu] + dcPole * m_hpOut[lu]);
                m_hpIn[lu] = blended;
                m_hpOut[lu] = hp;
                m_lpState[lu] = flushShim(m_lpState[lu] + m_dampCoeff * (hp - m_lpState[lu]));
                const double filt = m_lpState[lu] + (blended - m_lpState[lu]) * m_freezeMorph;
                const double normG = fastExp2(m_fbExponent * m_activeDelay[lu] * 1.4426950408889634);
                const double fbG = normG + (1.0 - normG) * m_freezeMorph;

                const double inj = (l < 4) ? injSum : injDiff;
                const double wr = guardInternal(inj + filt * fbG);
                const int wIdx = m_fdnWrite[lu];
                m_fdnBuf[lu][static_cast<size_t>(wIdx)] = static_cast<float>(flushShim(wr));
                m_fdnWrite[lu] = (wIdx + 1 == static_cast<int>(m_fdnBuf[lu].size())) ? 0 : (wIdx + 1);
                m_modPhases[lu] = wrapPhase(m_modPhases[lu] + m_modInc[lu]);
            }

            const double dryGain = (mix <= 0.0) ? 1.0 : ((mix >= 1.0) ? 0.0 : fastCosTurns(mix * 0.25));
            const double wetGain = (mix <= 0.0) ? 0.0 : ((mix >= 1.0) ? 1.0 : fastSinTurns(mix * 0.25));
            outL[i] = static_cast<float>(softLimitVoltage(guardInternal(dryL * dryGain + wetL * wetGain * m_clearGain), 5.0));
            outR[i] = static_cast<float>(softLimitVoltage(guardInternal(dryR * dryGain + wetR * wetGain * m_clearGain), 5.0));

            const double inAct = clampVal(std::max(std::abs(tankInL), std::abs(tankInR)) / 5.0, 0.0, 1.0);
            const double tailAct = clampVal(std::max(std::abs(wetL), std::abs(wetR)) / 5.0, 0.0, 1.0);
            const double pitchAct = clampVal(std::max(std::abs(pitchedL), std::abs(pitchedR)) / 5.0, 0.0, 1.0);
            m_inLed += m_ledCoeff * (inAct - m_inLed);
            m_tailLed += m_ledCoeff * (tailAct - m_tailLed);
            m_pitchLed += m_ledCoeff * (pitchAct - m_pitchLed);
            if (m_inLed < 1e-12) m_inLed = 0.0;
            if (m_tailLed < 1e-12) m_tailLed = 0.0;
            if (m_pitchLed < 1e-12) m_pitchLed = 0.0;
            m_lastShimAmt = shimmerAmt;

            if (m_clearStage == 1) {
                if (--m_clearRem <= 0) {
                    m_clearGain = 0.0;
                    m_clearStage = 2;
                } else {
                    m_clearGain = m_clearStartGain * (static_cast<double>(m_clearRem) / static_cast<double>(m_clearFade));
                }
            } else if (m_clearStage == 3) {
                if (--m_clearRem <= 0) {
                    m_clearGain = 1.0;
                    m_clearStage = 0;
                } else {
                    m_clearGain = 1.0 - (static_cast<double>(m_clearRem) / static_cast<double>(m_clearFade));
                }
            }
        }

        m_leds[QStringLiteral("input")] = clampVal(m_inLed, 0.0, 1.0);
        m_leds[QStringLiteral("tail")] = clampVal(m_tailLed, 0.0, 1.0);
        m_leds[QStringLiteral("pitched")] = clampVal(m_pitchLed * m_lastShimAmt, 0.0, 1.0);
        m_leds[QStringLiteral("frozen")] = m_lastEffFreeze ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        clearDelayAndFilterState();
        m_decaySlew.reset();
        m_sizeSlew.reset();
        m_diffSlew.reset();
        m_preSlew.reset();
        m_dampSlew.reset();
        m_hpPoleSlew.reset();
        m_modSlew.reset();
        m_ratioSlew.reset();
        m_shiftMorphSlew.reset();
        m_shimSlew.reset();
        m_mixSlew.reset();
        m_routeSlew.reset();
        m_cachedSize = m_cachedDamp = m_cachedDecay = -1e9;
        m_cachedPitchRatio = -1.0;
        m_freezeMorph = m_freezeTarget = 0.0;
        m_lastEffFreeze = m_lastPanelClear = m_lastJackClear = false;
        m_clearStage = m_clearRem = 0;
        m_clearGain = m_clearStartGain = 1.0;
    }

private:
    int m_maxPreDelay;
    std::vector<float> m_preDelayL, m_preDelayR;
    int m_preWrite = 0;
    std::array<std::vector<float>, 4> m_diffBufL, m_diffBufR;
    std::array<int, 4> m_diffIdxL{}, m_diffIdxR{};
    std::array<std::vector<float>, 8> m_fdnBuf;
    std::array<int, 8> m_fdnWrite{};
    std::array<double, 8> m_nominalDelay{}, m_liveDelay{}, m_activeDelay{}, m_frozenDelay{};
    std::array<double, 8> m_hpIn{}, m_hpOut{}, m_lpState{}, m_modPhases{}, m_modInc{};
    double m_pitchWindow, m_pitchMinDelay;
    std::vector<float> m_pitchBufL, m_pitchBufR;
    std::array<double, 4> m_pitchFiltL{}, m_pitchFiltR{};
    int m_pitchWrite = 0;
    double m_pitchPhase = 0.0;
    DrumSlew m_decaySlew, m_sizeSlew, m_diffSlew, m_preSlew, m_dampSlew, m_hpPoleSlew;
    DrumSlew m_modSlew, m_ratioSlew, m_shiftMorphSlew, m_shimSlew, m_mixSlew, m_routeSlew;
    int m_freezeRamp, m_clearFade;
    double m_ledCoeff, m_logAttenPerSample;
    double m_cachedSize = -1e9, m_cachedDamp = -1e9, m_cachedDecay = -1e9;
    double m_sizeScale = 1.0, m_dampCutoff = 18000.0, m_dampCoeff = 1.0, m_fbExponent = 0.0;
    double m_cachedPitchRatio = -1.0, m_cachedPitchCoeff = 1.0;
    double m_freezeMorph = 0.0, m_freezeTarget = 0.0;
    double m_clearGain = 1.0, m_clearStartGain = 1.0;
    int m_clearStage = 0, m_clearRem = 0;
    double m_inLed = 0.0, m_tailLed = 0.0, m_pitchLed = 0.0, m_lastShimAmt = 0.0;
    bool m_lastEffFreeze = false, m_lastPanelClear = false, m_lastJackClear = false;
    bool m_inRConnected = false;
};

// ---------------------------------------------------------------------------
// LOOP - 60-Second Live Looper (SOS / DUB / RPL / INF + 5ms Declick Fades)
// ---------------------------------------------------------------------------
class LoopModule : public CoreModuleBase {
public:
    static constexpr int kMaxSeconds = 60;

    LoopModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("loop"), ui, false, sr, bs),
          m_maxSamples(std::max(2, sr * kMaxSeconds)),
          m_buf(static_cast<size_t>(m_maxSamples), 0.0f),
          m_edgeFade(std::max(2, static_cast<int>(std::floor(sr * 0.005)))) {}

    static double wrapPos(double pos, int len) {
        if (len <= 0) return 0.0;
        while (pos >= len) pos -= len;
        while (pos < 0.0) pos += len;
        return pos;
    }

    bool shouldDeclick() const { return m_loopLen >= m_edgeFade * 4; }

    void startTransition() {
        m_transFrom = m_lastOut;
        m_transRem = m_edgeFade;
    }

    void fadeEdges() {
        if (!shouldDeclick()) return;
        for (int i = 0; i < m_edgeFade; ++i) {
            const float g = static_cast<float>(static_cast<double>(i) / static_cast<double>(m_edgeFade - 1));
            m_buf[static_cast<size_t>(i)] *= g;
            m_buf[static_cast<size_t>(m_loopLen - 1 - i)] *= g;
        }
    }

    void finishFirstRecording() {
        if (!m_hasLoop && m_recHead > 1) {
            m_loopLen = std::min(m_recHead, m_maxSamples);
            m_hasLoop = true;
            m_playHead = 0.0;
            fadeEdges();
            if (shouldDeclick()) startTransition();
        }
        m_recording = false;
    }

    void setRecording(bool enabled) {
        if (enabled == m_recording) return;
        if (enabled) {
            m_recording = true;
            if (!m_hasLoop) {
                std::fill(m_buf.begin(), m_buf.end(), 0.0f);
                m_recHead = 0;
                m_playHead = 0.0;
                m_loopLen = 0;
            }
        } else if (!m_hasLoop) {
            finishFirstRecording();
        } else {
            fadeEdges();
            if (shouldDeclick()) startTransition();
            m_recording = false;
        }
    }

    void emitSample(float *out, int idx, double rawVal) {
        double v = clampVal(rawVal, -5.0, 5.0);
        if (m_transRem > 0) {
            const double w = static_cast<double>(m_transRem--) / static_cast<double>(m_edgeFade);
            v = v * (1.0 - w) + m_transFrom * w;
        }
        m_lastOut = clampVal(v, -5.0, 5.0);
        out[idx] = static_cast<float>(m_lastOut);
    }

    void process() override {
        static constexpr double kModeFb[4] = {1.0, 0.85, 0.0, 0.97};
        static constexpr double kModeIn[4] = {0.8, 0.9, 1.0, 0.7};

        const double lengthKnob = clampVal(param(QStringLiteral("length")), 0.0, 1.0);
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double level = clampVal(param(QStringLiteral("level")), 0.0, 1.0);
        const int modeIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 3.0));
        const bool panelRev = param(QStringLiteral("reverse")) >= 0.5;
        const bool halfSpeed = param(QStringLiteral("halfSpeed")) >= 0.5;
        const bool recBtn = param(QStringLiteral("record")) >= 0.5;
        const bool clrBtn = param(QStringLiteral("clear")) >= 0.5;

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *recTrig = m_inputs[QStringLiteral("recTrig")].data();
        const float *revTrig = m_inputs[QStringLiteral("reverseTrig")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        if (clrBtn && !m_lastClrBtn) {
            if (shouldDeclick()) startTransition();
            std::fill(m_buf.begin(), m_buf.end(), 0.0f);
            m_hasLoop = false;
            m_recording = false;
            m_recHead = 0;
            m_playHead = 0.0;
            m_loopLen = 0;
        }
        m_lastClrBtn = clrBtn;

        if (recBtn != m_lastRecBtn) {
            m_lastRecBtn = recBtn;
            setRecording(recBtn);
        }
        if (panelRev != m_lastPanelRev) {
            m_lastPanelRev = panelRev;
            m_revToggle = false;
        }

        const int recLimit = static_cast<int>(std::floor(lengthKnob * m_maxSamples));

        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(recTrig[i]) && recTrig[i] > 2.5f;
            if (rHigh && !m_lastRecTrig)
                setRecording(!m_recording);
            m_lastRecTrig = rHigh;

            const bool vHigh = std::isfinite(revTrig[i]) && revTrig[i] > 2.5f;
            if (vHigh && !m_lastRevTrig)
                m_revToggle = !m_revToggle;
            m_lastRevTrig = vHigh;

            const double inSample = clampVal(finiteOr(in[i]), -5.0, 5.0);

            if (!m_hasLoop && m_recording) {
                if (recLimit <= 1) {
                    m_recording = false;
                    m_recHead = 0;
                    emitSample(out, i, 0.0);
                    continue;
                }
                m_buf[static_cast<size_t>(m_recHead)] = static_cast<float>(inSample);
                emitSample(out, i, inSample * level);
                ++m_recHead;
                if (m_recHead >= recLimit)
                    finishFirstRecording();
                continue;
            }

            if (!m_hasLoop || m_loopLen <= 1) {
                emitSample(out, i, inSample * (1.0 - mix) * level);
                continue;
            }

            const double wrapped = wrapPos(m_playHead, m_loopLen);
            const int i0 = static_cast<int>(std::floor(wrapped));
            const int i1 = (i0 + 1) % m_loopLen;
            const double frac = wrapped - i0;
            const double loopSample = linearInterpolate(m_buf[static_cast<size_t>(i0)],
                                                        m_buf[static_cast<size_t>(i1)], frac);
            emitSample(out, i, (inSample * (1.0 - mix) + loopSample * mix) * level);

            if (m_recording) {
                if (modeIdx == 2) { // RPL
                    m_buf[static_cast<size_t>(i0)] = static_cast<float>(inSample);
                } else {
                    const double overdub = static_cast<double>(m_buf[static_cast<size_t>(i0)]) * kModeFb[modeIdx]
                                           + inSample * kModeIn[modeIdx];
                    m_buf[static_cast<size_t>(i0)] = static_cast<float>(clampVal(overdub, -5.0, 5.0));
                }
            }

            const double dir = (panelRev != m_revToggle) ? -1.0 : 1.0;
            const double ratio = halfSpeed ? 0.5 : 1.0;
            m_playHead = wrapPos(m_playHead + dir * ratio, m_loopLen);
        }

        m_leds[QStringLiteral("recording")] = m_recording ? 1.0 : 0.0;
        m_leds[QStringLiteral("playing")] = m_hasLoop ? 1.0 : 0.0;
        m_leds[QStringLiteral("hasLoop")] = m_hasLoop ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_recording = false;
        m_recHead = m_hasLoop ? m_loopLen : 0;
        m_playHead = 0.0;
        m_revToggle = false;
        m_lastRecTrig = m_lastRevTrig = false;
        m_lastOut = m_transFrom = 0.0;
        m_transRem = 0;
    }

private:
    int m_maxSamples;
    std::vector<float> m_buf;
    int m_edgeFade;
    bool m_hasLoop = false;
    bool m_recording = false;
    int m_loopLen = 0;
    int m_recHead = 0;
    double m_playHead = 0.0;
    double m_lastOut = 0.0;
    double m_transFrom = 0.0;
    int m_transRem = 0;
    bool m_revToggle = false;
    bool m_lastRecBtn = false;
    bool m_lastClrBtn = false;
    bool m_lastPanelRev = false;
    bool m_lastRecTrig = false;
    bool m_lastRevTrig = false;
};

// ---------------------------------------------------------------------------
// GRANULITA - 32-Grain 16-Chord Granular Cloud + Stereo Freeverb & Shimmer
// ---------------------------------------------------------------------------
class GranulitaModule : public CoreModuleBase {
public:
    static constexpr int kMaxGrains = 32;
    static constexpr int kCombCount = 6;
    static constexpr int kApCount = 4;

    struct Comb {
        std::vector<float> buffer;
        int index = 0;
        double filterStore = 0.0;
    };

    struct Diffuser {
        std::vector<float> buffer;
        int index = 0;

        double process(double in) {
            const double delayed = static_cast<double>(buffer[static_cast<size_t>(index)]);
            const double wr = quietVal(in + 0.5 * delayed);
            buffer[static_cast<size_t>(index)] = static_cast<float>(wr);
            index = (index + 1) % static_cast<int>(buffer.size());
            return quietVal(delayed - 0.5 * wr);
        }
    };

    GranulitaModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("granulita"), ui, false, sr, bs),
          m_bufSize(std::max(8192, sr * 4)),
          m_bufL(static_cast<size_t>(m_bufSize), 0.0f),
          m_bufR(static_cast<size_t>(m_bufSize), 0.0f),
          m_shimSize(std::max(512, static_cast<int>(sr * 0.1))),
          m_shimBufL(static_cast<size_t>(m_shimSize), 0.0f),
          m_shimBufR(static_cast<size_t>(m_shimSize), 0.0f),
          m_biasTrack(-std::expm1(-kTwoPi * 18.0 / sr)),
          m_wetInGain(1.0 - m_biasTrack * 0.5),
          m_overlapRamp(1.0 / std::max(1.0, sr * 0.0005)),
          m_rng(31415) {
        static constexpr int kCombDelays[kCombCount] = {1557, 1617, 1491, 1422, 1277, 1356};
        static constexpr int kApDelays[kApCount] = {556, 441, 341, 225};
        const double scale = static_cast<double>(sr) / 44100.0;
        for (int c = 0; c < kCombCount; ++c) {
            m_combsL[static_cast<size_t>(c)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor(kCombDelays[c] * scale)) + 1), 0.0f);
            m_combsR[static_cast<size_t>(c)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor((kCombDelays[c] + 23) * scale)) + 1), 0.0f);
        }
        for (int a = 0; a < kApCount; ++a) {
            m_apL[static_cast<size_t>(a)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor(kApDelays[a] * scale)) + 1), 0.0f);
            m_apR[static_cast<size_t>(a)].buffer.assign(
                static_cast<size_t>(static_cast<int>(std::floor((kApDelays[a] + 23) * scale)) + 1), 0.0f);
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

    int chooseDirection(int dirMode) {
        if (dirMode == 0) return -1;
        if (dirMode == 2) return 1;
        return m_rng.nextUnit() > 0.5 ? 1 : -1;
    }

    void spawnGrain(int grainLenSamps, double pitchSemi, int dir, const int chordIntervals[4], int rootVoice) {
        Grain *slot = nullptr;
        for (auto &g : m_grains) {
            if (!g.active) {
                slot = &g;
                break;
            }
        }
        if (!slot) return;
        slot->active = true;
        slot->length = std::max(1, grainLenSamps);
        slot->elapsed = 0;
        slot->direction = dir;
        slot->pan = 0.3 + m_rng.nextUnit() * 0.4;
        const int vIdx = static_cast<int>(m_rng.bounded(4u));
        const double semi = pitchSemi + static_cast<double>(chordIntervals[vIdx] - chordIntervals[rootVoice]);
        slot->pitchRatio = std::pow(2.0, semi / 12.0);
        const double maxOff = std::min(static_cast<double>(m_bufSize) * 0.8, static_cast<double>(grainLenSamps) * 2.0);
        const double off = m_rng.nextUnit() * maxOff;
        slot->pos = std::fmod(static_cast<double>(m_write) - off + static_cast<double>(m_bufSize),
                              static_cast<double>(m_bufSize));
    }

    void process() override {
        static constexpr int kChords[16][4] = {
            {0, 0, 0, 0}, {0, 3, 0, 3}, {0, 4, 0, 4}, {0, 5, 0, 5},
            {0, 6, 0, 6}, {0, 7, 0, 7}, {0, 3, 7, 12}, {0, 4, 7, 12},
            {0, 3, 6, 9}, {0, 3, 6, 10}, {0, 3, 7, 10}, {0, 3, 7, 11},
            {0, 4, 7, 10}, {0, 4, 7, 11}, {0, 4, 8, 11}, {0, 4, 8, 12},
        };

        const double blendKnob = clampVal(param(QStringLiteral("blend")), 0.0, 1.0);
        const double pitchKnob = clampVal(param(QStringLiteral("pitch")), 0.0, 1.0);
        const double chordKnob = clampVal(param(QStringLiteral("chord")), 0.0, 1.0);
        const double voiceKnob = clampVal(param(QStringLiteral("voice")), 0.0, 1.0);
        const double verbKnob = clampVal(param(QStringLiteral("verb")), 0.0, 1.0);
        const double countKnob = clampVal(param(QStringLiteral("count")), 0.0, 1.0);
        const double lenKnob = clampVal(param(QStringLiteral("length")), 0.0, 1.0);
        const int dirMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("direction"))), 0.0, 2.0));
        const int hitMode = static_cast<int>(clampVal(std::round(param(QStringLiteral("hitMode"))), 0.0, 2.0));

        const float *inL = m_inputs[QStringLiteral("inL")].data();
        const float *inR = m_inRConnected ? m_inputs[QStringLiteral("inR")].data() : inL;
        const float *hit = m_inputs[QStringLiteral("hit")].data();
        const float *blendCv = m_inputs[QStringLiteral("blendCV")].data();
        const float *pitchCv = m_inputs[QStringLiteral("pitchCV")].data();
        const float *chordCv = m_inputs[QStringLiteral("chordCV")].data();
        const float *voiceCv = m_inputs[QStringLiteral("voiceCV")].data();
        const float *verbCv = m_inputs[QStringLiteral("verbCV")].data();
        const float *countCv = m_inputs[QStringLiteral("countCV")].data();
        const float *lenCv = m_inputs[QStringLiteral("lengthCV")].data();
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double defaultPeriod = std::max(1.0, sr * 0.5);
        double peakLevel = 0.0;

        for (int i = 0; i < m_blockSize; ++i) {
            const double modBlend = clampVal(blendKnob + finiteOr(blendCv[i]) / 5.0, 0.0, 1.0);
            const double modPitch = clampVal(pitchKnob + finiteOr(pitchCv[i]) / 5.0, 0.0, 1.0);
            const double modChord = clampVal(chordKnob + finiteOr(chordCv[i]) / 5.0, 0.0, 1.0);
            const double modVoice = clampVal(voiceKnob + finiteOr(voiceCv[i]) / 5.0, 0.0, 1.0);
            const double modVerb = clampVal(verbKnob + finiteOr(verbCv[i]) / 5.0, 0.0, 1.0);
            const double modCount = clampVal(countKnob + finiteOr(countCv[i]) / 5.0, 0.0, 1.0);
            const double modLength = clampVal(lenKnob + finiteOr(lenCv[i]) / 5.0, 0.0, 1.0);

            const double pitchSemi = (modPitch - 0.5) * 24.0;
            const int chordIdx = std::min(15, static_cast<int>(std::floor(modChord * 16.0)));
            const int rootVoice = std::min(3, static_cast<int>(std::floor(modVoice * 4.0)));
            const int grainCount = std::clamp(static_cast<int>(std::floor(modCount * kMaxGrains)), 0, kMaxGrains);

            if (modLength != m_lastModLength) {
                const double grainMs = 16.0 * std::pow(250.0, modLength);
                m_cachedGrainLen = std::max(1, static_cast<int>(std::floor(grainMs * sr / 1000.0)));
                m_lastModLength = modLength;
            }
            const int baseLen = m_cachedGrainLen;
            const int *chordIntervals = kChords[chordIdx];

            const double hitVal = finiteOr(hit[i]);
            const bool gateHigh = hitVal > 2.0;
            const bool gateRising = gateHigh && m_lastGate <= 2.0;
            m_lastGate = hitVal;

            if (hitMode != m_lastHitMode) {
                m_frozen = false;
                m_samplesSinceGrain = 0;
                m_lastHitMode = hitMode;
            }

            int schedLen = baseLen;
            if (hitMode == 0) {
                m_frozen = gateHigh;
            } else if (hitMode == 1) {
                m_frozen = false;
                m_sinceSync = std::min(m_sinceSync + 1, m_sampleRate * 60);
                if (gateRising) {
                    if (m_hasSync && m_sinceSync > 1)
                        m_syncPeriod = m_sinceSync;
                    m_hasSync = true;
                    m_sinceSync = 0;
                }
                if (gateHigh) {
                    if (++m_hitHighSamples >= m_sampleRate * 2) {
                        m_syncPeriod = 0;
                        m_hasSync = false;
                        m_sinceSync = 0;
                    }
                } else {
                    m_hitHighSamples = 0;
                }
                const double syncScale = (m_syncPeriod > 0)
                    ? clampVal(static_cast<double>(m_syncPeriod) / defaultPeriod, 0.125, 8.0)
                    : 1.0;
                schedLen = std::max(1, static_cast<int>(std::floor(static_cast<double>(baseLen) * syncScale)));
            } else {
                m_frozen = false;
                if (gateRising && grainCount > 0) {
                    const int burst = std::min(grainCount, 8);
                    for (int g = 0; g < burst; ++g)
                        spawnGrain(baseLen, pitchSemi, chooseDirection(dirMode), chordIntervals, rootVoice);
                }
            }

            if (hitMode != 2) {
                const int interval = (grainCount > 0) ? std::max(1, schedLen / grainCount) : 0;
                if (interval > 0) {
                    if (++m_samplesSinceGrain >= interval) {
                        m_samplesSinceGrain -= interval;
                        spawnGrain(schedLen, pitchSemi, chooseDirection(dirMode), chordIntervals, rootVoice);
                    }
                } else {
                    m_samplesSinceGrain = 0;
                }
            } else {
                m_samplesSinceGrain = 0;
            }

            const double dryL = finiteOr(inL[i]);
            const double dryR = finiteOr(inR[i]);
            const double centL = quietVal(dryL - m_biasL);
            const double centR = quietVal(dryR - m_biasR);
            m_biasL = quietVal(m_biasL + m_biasTrack * centL);
            m_biasR = quietVal(m_biasR + m_biasTrack * centR);

            if (!m_frozen) {
                m_bufL[static_cast<size_t>(m_write)] = static_cast<float>(m_wetInGain * centL);
                m_bufR[static_cast<size_t>(m_write)] = static_cast<float>(m_wetInGain * centR);
                if (++m_write >= m_bufSize)
                    m_write = 0;
            }

            double grainOutL = 0.0, grainOutR = 0.0;
            double overlap = 0.0, windowSum = 0.0;
            for (auto &gr : m_grains) {
                if (!gr.active) continue;
                const double ph = static_cast<double>(gr.elapsed) / static_cast<double>(gr.length);
                const double env = 0.5 * (1.0 - fastCosTurns(clampVal(ph, 0.0, 1.0)));
                windowSum += env;
                overlap += std::min(1.0, m_overlapRamp * static_cast<double>(std::min(gr.elapsed, gr.length - gr.elapsed)));
                const double sL = linearCircularRead(m_bufL.data(), m_bufSize, gr.pos);
                const double sR = linearCircularRead(m_bufR.data(), m_bufSize, gr.pos);
                grainOutL += sL * env * (1.0 - gr.pan) * 2.0;
                grainOutR += sR * env * gr.pan * 2.0;
                gr.pos += gr.pitchRatio * static_cast<double>(gr.direction);
                if (gr.pos < 0.0) gr.pos += m_bufSize;
                if (gr.pos >= m_bufSize) gr.pos -= m_bufSize;
                if (++gr.elapsed >= gr.length)
                    gr.active = false;
            }
            if (overlap > 4.0) {
                const double pDiv = std::sqrt(overlap * 0.25);
                const double coh = 0.6 * (overlap - 4.0) / static_cast<double>(kMaxGrains - 4);
                const double g = 1.0 / (pDiv + coh * std::max(0.0, windowSum - pDiv));
                grainOutL *= g;
                grainOutR *= g;
            }

            const double revDecay = std::min(modVerb * 2.0, 1.0) * 0.28 + 0.7;
            const double shimAmt = std::max(0.0, (modVerb - 0.5) * 2.0);
            const double fb = (modVerb > 0.75) ? 0.99 : revDecay;
            const double revIn = (grainOutL + grainOutR) * 0.5 * 0.015;

            double revL = 0.0, revR = 0.0;
            for (int c = 0; c < kCombCount; ++c) {
                auto &cL = m_combsL[static_cast<size_t>(c)];
                const double oL = static_cast<double>(cL.buffer[static_cast<size_t>(cL.index)]);
                cL.filterStore = quietVal(oL * 0.8 + cL.filterStore * 0.2);
                cL.buffer[static_cast<size_t>(cL.index)] = static_cast<float>(quietVal(revIn + cL.filterStore * fb));
                if (++cL.index >= static_cast<int>(cL.buffer.size()))
                    cL.index = 0;
                revL += oL;

                auto &cR = m_combsR[static_cast<size_t>(c)];
                const double oR = static_cast<double>(cR.buffer[static_cast<size_t>(cR.index)]);
                cR.filterStore = quietVal(oR * 0.8 + cR.filterStore * 0.2);
                cR.buffer[static_cast<size_t>(cR.index)] = static_cast<float>(quietVal(revIn + cR.filterStore * fb));
                if (++cR.index >= static_cast<int>(cR.buffer.size()))
                    cR.index = 0;
                revR += oR;
            }
            for (int a = 0; a < kApCount; ++a) {
                revL = m_apL[static_cast<size_t>(a)].process(revL);
                revR = m_apR[static_cast<size_t>(a)].process(revR);
            }
            if (shimAmt > 0.0) {
                m_shimBufL[static_cast<size_t>(m_shimWrite)] = static_cast<float>(revL);
                m_shimBufR[static_cast<size_t>(m_shimWrite)] = static_cast<float>(revR);
                const double sL = linearCircularRead(m_shimBufL.data(), m_shimSize, static_cast<double>(m_shimRead));
                const double sR = linearCircularRead(m_shimBufR.data(), m_shimSize, static_cast<double>(m_shimRead));
                revL = revL * (1.0 - shimAmt * 0.5) + sL * (shimAmt * 0.5);
                revR = revR * (1.0 - shimAmt * 0.5) + sR * (shimAmt * 0.5);
                if (++m_shimWrite >= m_shimSize)
                    m_shimWrite = 0;
                m_shimRead += 2;
                if (m_shimRead >= m_shimSize)
                    m_shimRead -= m_shimSize;
            }

            const double retGain = 3.0 * modVerb;
            const double wetL = grainOutL + retGain * revL;
            const double wetR = grainOutR + retGain * revR;
            const double yL = softLimitVoltage(dryL * (1.0 - modBlend) + wetL * modBlend, 5.0);
            const double yR = softLimitVoltage(dryR * (1.0 - modBlend) + wetR * modBlend, 5.0);
            outL[i] = static_cast<float>(yL);
            outR[i] = static_cast<float>(yR);
            peakLevel = std::max(peakLevel, std::max(std::abs(yL), std::abs(yR)));
        }

        m_leds[QStringLiteral("active")] = clampVal(peakLevel / 5.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_bufL.begin(), m_bufL.end(), 0.0f);
        std::fill(m_bufR.begin(), m_bufR.end(), 0.0f);
        std::fill(m_shimBufL.begin(), m_shimBufL.end(), 0.0f);
        std::fill(m_shimBufR.begin(), m_shimBufR.end(), 0.0f);
        for (auto &g : m_grains) g.active = false;
        for (auto &c : m_combsL) { std::fill(c.buffer.begin(), c.buffer.end(), 0.0f); c.index = 0; c.filterStore = 0.0; }
        for (auto &c : m_combsR) { std::fill(c.buffer.begin(), c.buffer.end(), 0.0f); c.index = 0; c.filterStore = 0.0; }
        for (auto &a : m_apL) { std::fill(a.buffer.begin(), a.buffer.end(), 0.0f); a.index = 0; }
        for (auto &a : m_apR) { std::fill(a.buffer.begin(), a.buffer.end(), 0.0f); a.index = 0; }
        m_write = m_shimWrite = m_shimRead = 0;
        m_biasL = m_biasR = 0.0;
        m_frozen = m_hasSync = false;
        m_samplesSinceGrain = m_syncPeriod = m_sinceSync = m_hitHighSamples = 0;
        m_lastGate = 0.0;
        m_lastModLength = -1.0;
    }

private:
    struct Grain {
        bool active = false;
        double pos = 0.0;
        int length = 1;
        int elapsed = 0;
        double pitchRatio = 1.0;
        int direction = 1;
        double pan = 0.5;
    };

    int m_bufSize;
    std::vector<float> m_bufL, m_bufR;
    int m_shimSize;
    std::vector<float> m_shimBufL, m_shimBufR;
    std::array<Grain, kMaxGrains> m_grains{};
    std::array<Comb, kCombCount> m_combsL, m_combsR;
    std::array<Diffuser, kApCount> m_apL, m_apR;
    double m_biasTrack, m_wetInGain, m_overlapRamp;
    Pcg32 m_rng;
    int m_write = 0, m_shimWrite = 0, m_shimRead = 0;
    double m_biasL = 0.0, m_biasR = 0.0;
    bool m_frozen = false, m_hasSync = false, m_inRConnected = false;
    int m_samplesSinceGrain = 0, m_syncPeriod = 0, m_sinceSync = 0, m_hitHighSamples = 0;
    int m_lastHitMode = 1, m_cachedGrainLen = 1;
    double m_lastGate = 0.0, m_lastModLength = -1.0;
};

// ---------------------------------------------------------------------------
// VOCODER - 12-Band RBJ Channel Vocoder (Envelope Shift + Modulator Dry Mix)
// ---------------------------------------------------------------------------
class VocoderModule : public CoreModuleBase {
public:
    static constexpr int kBands = 12;

    struct Coeffs {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    };

    VocoderModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vocoder"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (0.1 * sr))) {
        static constexpr double kFreqs[kBands] = {120, 170, 250, 370, 550, 820, 1220, 1810, 2690, 4000, 5950, 8500};
        constexpr double kBwQ = 0.70710678;
        constexpr double kBpQ = 2.0;
        for (int b = 0; b < kBands; ++b) {
            const int type = (b == 0) ? 0 : ((b == kBands - 1) ? 2 : 1);
            m_coeffs[static_cast<size_t>(b)] = makeCoeffs(type, kFreqs[b], type == 1 ? kBpQ : kBwQ, sr);
        }
        m_sibCoeffs = makeCoeffs(2, 5000.0, kBwQ, sr);
        m_anaGainSlew.setup(sr, 5.0);
        m_carGainSlew.setup(sr, 5.0);
        m_shiftSlew.setup(sr, 5.0);
        m_sibSlew.setup(sr, 5.0);
        m_mixSlew.setup(sr, 5.0);
    }

    static Coeffs makeCoeffs(int type, double freq, double q, double sr) {
        const double safeF = std::min(freq, sr * 0.42);
        const double w = kTwoPi * safeF / sr;
        const double c = std::cos(w);
        const double alpha = std::sin(w) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        double b0 = 0.0, b1 = 0.0, b2 = 0.0;
        if (type == 0) {
            b0 = (1.0 - c) * 0.5;
            b1 = 1.0 - c;
            b2 = b0;
        } else if (type == 2) {
            b0 = (1.0 + c) * 0.5;
            b1 = -(1.0 + c);
            b2 = b0;
        } else {
            b0 = alpha;
            b1 = 0.0;
            b2 = -alpha;
        }
        return {b0 / a0, b1 / a0, b2 / a0, -2.0 * c / a0, (1.0 - alpha) / a0};
    }

    void process() override {
        const double followerScale = std::sqrt(static_cast<double>(kBands));
        const double bankGain = 1.4 / followerScale;
        const double logOnePct = std::log(0.01);

        const double anaGainT = clampVal(param(QStringLiteral("analysisGain")), 0.0, 2.0);
        const double carGainT = clampVal(param(QStringLiteral("carrierGain")), 0.0, 2.0);
        const double shiftT = clampVal(param(QStringLiteral("shift")), -1.0, 1.0);
        const double sibT = clampVal(param(QStringLiteral("sibilance")), 0.0, 1.0);
        const double mixT = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const double atkMs = clampVal(param(QStringLiteral("attackMs")), 1.0, 50.0);
        const double relMs = clampVal(param(QStringLiteral("releaseMs")), 20.0, 500.0);

        const double sr = static_cast<double>(m_sampleRate);
        const double atkCoeff = std::exp(logOnePct / (atkMs * 0.001 * sr));
        const double relCoeff = std::exp(logOnePct / (relMs * 0.001 * sr));

        const float *mod = m_inputs[QStringLiteral("modulator")].data();
        const float *car = m_inputs[QStringLiteral("carrier")].data();
        const float *shiftCv = m_inputs[QStringLiteral("shiftCv")].data();
        const float *mixCv = m_inputs[QStringLiteral("mixCv")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        double anaPk = 0.0, carPk = 0.0, outPk = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double rawMod = finiteOr(mod[i]);
            const double rawCar = finiteOr(car[i]);

            const double sAnaGain = m_anaGainSlew.process(anaGainT);
            const double sCarGain = m_carGainSlew.process(carGainT);
            const double sShift = m_shiftSlew.process(clampVal(shiftT + finiteOr(shiftCv[i]) / 5.0, -1.0, 1.0));
            const double sSib = m_sibSlew.process(sibT);
            const double sMix = m_mixSlew.process(clampVal(mixT + finiteOr(mixCv[i]) / 5.0, 0.0, 1.0));

            const double anaV = softLimitVoltage(rawMod * sAnaGain, 5.0);
            const double carV = softLimitVoltage(rawCar * sCarGain, 5.0);
            const double anaIn = anaV / 5.0;
            const double carIn = carV / 5.0;
            const double dry = softLimitVoltage(rawMod, 5.0) / 5.0;
            anaPk = std::max(anaPk, std::abs(anaV));
            carPk = std::max(carPk, std::abs(carV));

            for (int b = 0; b < kBands; ++b) {
                const size_t bu = static_cast<size_t>(b);
                const auto &c = m_coeffs[bu];
                const double aBand = c.b0 * anaIn + m_a1[bu];
                m_a1[bu] = quietVal(c.b1 * anaIn - c.a1 * aBand + m_a2[bu]);
                m_a2[bu] = quietVal(c.b2 * anaIn - c.a2 * aBand);
                const double target = std::min(std::abs(aBand) * followerScale, 2.0);
                const double fc = (target > m_env[bu]) ? atkCoeff : relCoeff;
                m_env[bu] = quietVal(fc * (m_env[bu] - target) + target);
            }

            const double shiftBands = sShift * 4.0;
            double bandSum = 0.0;
            for (int b = 0; b < kBands; ++b) {
                const size_t bu = static_cast<size_t>(b);
                const auto &c = m_coeffs[bu];
                const double sBand = c.b0 * carIn + m_s1[bu];
                m_s1[bu] = quietVal(c.b1 * carIn - c.a1 * sBand + m_s2[bu]);
                m_s2[bu] = quietVal(c.b2 * carIn - c.a2 * sBand);

                const double srcIdx = static_cast<double>(b) - shiftBands;
                double shiftedEnv = 0.0;
                if (srcIdx >= 0.0 && srcIdx <= static_cast<double>(kBands - 1)) {
                    const int lo = static_cast<int>(std::floor(srcIdx));
                    const double frac = srcIdx - lo;
                    shiftedEnv = m_env[static_cast<size_t>(lo)];
                    if (frac > 0.0 && lo + 1 < kBands)
                        shiftedEnv += frac * (m_env[static_cast<size_t>(lo + 1)] - shiftedEnv);
                }
                bandSum += sBand * shiftedEnv;
            }

            const double sibOut = m_sibCoeffs.b0 * anaIn + m_sib1;
            m_sib1 = quietVal(m_sibCoeffs.b1 * anaIn - m_sibCoeffs.a1 * sibOut + m_sib2);
            m_sib2 = quietVal(m_sibCoeffs.b2 * anaIn - m_sibCoeffs.a2 * sibOut);

            const double wet = quietVal(bandSum * bankGain + 0.35 * sSib * sibOut);
            const double y = softLimitVoltage((dry * (1.0 - sMix) + wet * sMix) * 5.0, 5.0);
            out[i] = static_cast<float>(y);
            outPk = std::max(outPk, std::abs(y));
        }

        m_leds[QStringLiteral("analysis")] = std::max(std::min(anaPk / 5.0, 1.0), m_leds[QStringLiteral("analysis")] * m_ledDecay);
        m_leds[QStringLiteral("carrier")] = std::max(std::min(carPk / 5.0, 1.0), m_leds[QStringLiteral("carrier")] * m_ledDecay);
        m_leds[QStringLiteral("output")] = std::max(std::min(outPk / 5.0, 1.0), m_leds[QStringLiteral("output")] * m_ledDecay);
    }

    void reset() override {
        resetBaseBuffers();
        m_a1.fill(0.0);
        m_a2.fill(0.0);
        m_s1.fill(0.0);
        m_s2.fill(0.0);
        m_env.fill(0.0);
        m_sib1 = m_sib2 = 0.0;
        m_anaGainSlew.reset();
        m_carGainSlew.reset();
        m_shiftSlew.reset();
        m_sibSlew.reset();
        m_mixSlew.reset();
    }

private:
    std::array<Coeffs, kBands> m_coeffs{};
    Coeffs m_sibCoeffs{};
    std::array<double, kBands> m_a1{}, m_a2{}, m_s1{}, m_s2{}, m_env{};
    double m_sib1 = 0.0, m_sib2 = 0.0;
    DrumSlew m_anaGainSlew, m_carGainSlew, m_shiftSlew, m_sibSlew, m_mixSlew;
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
