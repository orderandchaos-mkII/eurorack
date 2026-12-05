#include "core_modules.h"
#include "module_base.h"

#include <array>
#include <limits>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// VCA - Dual DC-Coupled Linear VCA
// ---------------------------------------------------------------------------
class VcaModule : public CoreModuleBase {
public:
    VcaModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("vca"), ui, false, sr, bs),
          m_cv1Slew(sr, 3.0),
          m_cv2Slew(sr, 3.0),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))),
          m_pG1(bindParam(QStringLiteral("ch1Gain"))),
          m_pG2(bindParam(QStringLiteral("ch2Gain"))),
          m_in1(bindInput(QStringLiteral("ch1In"))),
          m_cv1(bindInput(QStringLiteral("ch1CV"))),
          m_in2(bindInput(QStringLiteral("ch2In"))),
          m_cv2(bindInput(QStringLiteral("ch2CV"))),
          m_out1(bindOutput(QStringLiteral("ch1Out"))),
          m_out2(bindOutput(QStringLiteral("ch2Out"))),
          m_ledCh1(bindLed(QStringLiteral("ch1"))),
          m_ledCh2(bindLed(QStringLiteral("ch2"))) {
        m_cv1Slew.reset(5.0);
        m_cv2Slew.reset(5.0);
    }

    void process() override {
        const double g1 = clampVal(*m_pG1, 0.0, 1.0);
        const double g2 = clampVal(*m_pG2, 0.0, 1.0);
        const float *in1 = m_in1;
        const float *cv1 = m_cv1;
        const float *in2 = m_in2;
        const float *cv2 = m_cv2;
        float *out1 = m_out1;
        float *out2 = m_out2;

        double pk1 = 0.0;
        double pk2 = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double cv1Gain = clampVal(m_cv1Slew.process(finiteOr(cv1[i], 5.0)), 0.0, 5.0) * 0.2;
            const double cv2Gain = clampVal(m_cv2Slew.process(finiteOr(cv2[i], 5.0)), 0.0, 5.0) * 0.2;
            const double s1 = finiteOr(in1[i]) * g1 * cv1Gain;
            const double s2 = finiteOr(in2[i]) * g2 * cv2Gain;
            out1[i] = static_cast<float>(s1);
            out2[i] = static_cast<float>(s2);
            pk1 = std::max(pk1, std::abs(s1));
            pk2 = std::max(pk2, std::abs(s2));
        }

        *m_ledCh1 = clampVal(std::max(pk1 * 0.2, (*m_ledCh1) * m_ledDecay), 0.0, 1.0);
        *m_ledCh2 = clampVal(std::max(pk2 * 0.2, (*m_ledCh2) * m_ledDecay), 0.0, 1.0);
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("ch1CV") && !m_cv1Connected) {
            m_cv1Connected = true;
            m_cv1Slew.reset(0.0);
        } else if (port == QStringLiteral("ch2CV") && !m_cv2Connected) {
            m_cv2Connected = true;
            m_cv2Slew.reset(0.0);
        }
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("ch1CV") && m_cv1Connected) {
            m_cv1Connected = false;
            m_cv1Slew.reset(5.0);
        } else if (port == QStringLiteral("ch2CV") && m_cv2Connected) {
            m_cv2Connected = false;
            m_cv2Slew.reset(5.0);
        }
    }

    void reset() override {
        resetBaseBuffers();
        m_cv1Slew.reset(m_cv1Connected ? 0.0 : 5.0);
        m_cv2Slew.reset(m_cv2Connected ? 0.0 : 5.0);
    }

private:
    SlewFilter m_cv1Slew;
    SlewFilter m_cv2Slew;
    double m_ledDecay;
    bool m_cv1Connected = false;
    bool m_cv2Connected = false;
    const double *m_pG1 = nullptr;
    const double *m_pG2 = nullptr;
    const float *m_in1 = nullptr;
    const float *m_cv1 = nullptr;
    const float *m_in2 = nullptr;
    const float *m_cv2 = nullptr;
    float *m_out1 = nullptr;
    float *m_out2 = nullptr;
    double *m_ledCh1 = nullptr;
    double *m_ledCh2 = nullptr;
};

// ---------------------------------------------------------------------------
// MIX - 4-Channel DC-Coupled Mixer
// ---------------------------------------------------------------------------
class MixModule : public CoreModuleBase {
public:
    MixModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("mix"), ui, false, sr, bs),
          m_slews{SlewFilter(sr, 5.0), SlewFilter(sr, 5.0), SlewFilter(sr, 5.0), SlewFilter(sr, 5.0)},
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))),
          m_pLvl{bindParam(QStringLiteral("lvl1")), bindParam(QStringLiteral("lvl2")),
                 bindParam(QStringLiteral("lvl3")), bindParam(QStringLiteral("lvl4"))},
          m_in{bindInput(QStringLiteral("in1")), bindInput(QStringLiteral("in2")),
               bindInput(QStringLiteral("in3")), bindInput(QStringLiteral("in4"))},
          m_out(bindOutput(QStringLiteral("out"))),
          m_ledLevel(bindLed(QStringLiteral("level"))) {}

    void process() override {
        const std::array<double, 4> targetLevels = {
            clampVal(*m_pLvl[0], 0.0, 1.0),
            clampVal(*m_pLvl[1], 0.0, 1.0),
            clampVal(*m_pLvl[2], 0.0, 1.0),
            clampVal(*m_pLvl[3], 0.0, 1.0),
        };
        if (!m_initialized) {
            for (int c = 0; c < 4; ++c)
                m_slews[static_cast<size_t>(c)].reset(targetLevels[static_cast<size_t>(c)]);
            m_initialized = true;
        }

        const float *in1 = m_in[0];
        const float *in2 = m_in[1];
        const float *in3 = m_in[2];
        const float *in4 = m_in[3];
        float *out = m_out;

        double peak = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double sum = finiteOr(in1[i]) * m_slews[0].process(targetLevels[0])
                               + finiteOr(in2[i]) * m_slews[1].process(targetLevels[1])
                               + finiteOr(in3[i]) * m_slews[2].process(targetLevels[2])
                               + finiteOr(in4[i]) * m_slews[3].process(targetLevels[3]);
            const double limited = softLimitVoltage(sum, 10.0);
            out[i] = static_cast<float>(limited);
            peak = std::max(peak, std::abs(limited));
        }

        *m_ledLevel = clampVal(std::max(peak * 0.2, (*m_ledLevel) * m_ledDecay), 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_initialized = false;
    }

private:
    std::array<SlewFilter, 4> m_slews;
    double m_ledDecay;
    bool m_initialized = false;
    std::array<const double *, 4> m_pLvl{};
    std::array<const float *, 4> m_in{};
    float *m_out = nullptr;
    double *m_ledLevel = nullptr;
};

// ---------------------------------------------------------------------------
// ATTN - Dual Attenuverter with Offset
// ---------------------------------------------------------------------------
class AttenModule : public CoreModuleBase {
public:
    AttenModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("atten"), ui, false, sr, bs) {
        m_leds[QStringLiteral("ch1")] = 0.5;
        m_leds[QStringLiteral("ch2")] = 0.5;
    }

    void process() override {
        const double att1 = (clampVal(param(QStringLiteral("atten1")), 0.0, 1.0) - 0.5) * 2.0;
        const double att2 = (clampVal(param(QStringLiteral("atten2")), 0.0, 1.0) - 0.5) * 2.0;
        const double off1 = (clampVal(param(QStringLiteral("offset1")), 0.0, 1.0) - 0.5) * 10.0;
        const double off2 = (clampVal(param(QStringLiteral("offset2")), 0.0, 1.0) - 0.5) * 10.0;

        const float *in1 = m_inputs[QStringLiteral("in1")].data();
        const float *in2 = m_inputs[QStringLiteral("in2")].data();
        float *out1 = m_outputs[QStringLiteral("out1")].data();
        float *out2 = m_outputs[QStringLiteral("out2")].data();

        double sum1 = 0.0;
        double sum2 = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double y1 = clampVal(finiteOr(in1[i]) * att1 + off1, -10.0, 10.0);
            const double y2 = clampVal(finiteOr(in2[i]) * att2 + off2, -10.0, 10.0);
            out1[i] = static_cast<float>(y1);
            out2[i] = static_cast<float>(y2);
            sum1 += y1;
            sum2 += y2;
        }

        const double avg1 = sum1 / std::max(1, m_blockSize);
        const double avg2 = sum2 / std::max(1, m_blockSize);
        m_leds[QStringLiteral("ch1")] = clampVal((avg1 + 5.0) / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("ch2")] = clampVal((avg2 + 5.0) / 10.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_leds[QStringLiteral("ch1")] = 0.5;
        m_leds[QStringLiteral("ch2")] = 0.5;
    }
};

// ---------------------------------------------------------------------------
// SLEW - Dual Slew Limiter (0-2000ms + CV)
// ---------------------------------------------------------------------------
class SlewModule : public CoreModuleBase {
public:
    SlewModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("slew"), ui, false, sr, bs) {}

    void process() override {
        constexpr double kMaxSlewMs = 2000.0;
        constexpr double kCvScale = 200.0;
        const double r1 = clampVal(param(QStringLiteral("rate1")), 0.0, 1.0);
        const double r2 = clampVal(param(QStringLiteral("rate2")), 0.0, 1.0);

        const float *in1 = m_inputs[QStringLiteral("in1")].data();
        const float *in2 = m_inputs[QStringLiteral("in2")].data();
        const float *cv1 = m_inputs[QStringLiteral("cv1")].data();
        const float *cv2 = m_inputs[QStringLiteral("cv2")].data();
        float *out1 = m_outputs[QStringLiteral("out1")].data();
        float *out2 = m_outputs[QStringLiteral("out2")].data();

        const double sr = static_cast<double>(m_sampleRate);
        for (int i = 0; i < m_blockSize; ++i) {
            const double s1 = finiteOr(in1[i]);
            const double s2 = finiteOr(in2[i]);
            const double c1 = clampVal(finiteOr(cv1[i]), -5.0, 5.0);
            const double c2 = clampVal(finiteOr(cv2[i]), -5.0, 5.0);

            const double ms1 = clampVal(r1 * kMaxSlewMs + c1 * kCvScale, 0.0, 3000.0);
            if (ms1 <= 0.0) {
                m_state1 = s1;
            } else {
                const double coeff1 = 1.0 - std::exp(-1000.0 / (sr * ms1));
                m_state1 += coeff1 * (s1 - m_state1);
            }
            out1[i] = static_cast<float>(quietVal(m_state1));

            const double ms2 = clampVal(r2 * kMaxSlewMs + c2 * kCvScale, 0.0, 3000.0);
            if (ms2 <= 0.0) {
                m_state2 = s2;
            } else {
                const double coeff2 = 1.0 - std::exp(-1000.0 / (sr * ms2));
                m_state2 += coeff2 * (s2 - m_state2);
            }
            out2[i] = static_cast<float>(quietVal(m_state2));
        }

        m_leds[QStringLiteral("ch1")] = clampVal((m_state1 + 5.0) / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("ch2")] = clampVal((m_state2 + 5.0) / 10.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_state1 = 0.0;
        m_state2 = 0.0;
        m_leds[QStringLiteral("ch1")] = 0.5;
        m_leds[QStringLiteral("ch2")] = 0.5;
    }

private:
    double m_state1 = 0.0;
    double m_state2 = 0.0;
};

// ---------------------------------------------------------------------------
// MULT - 2-in, 6-out Buffered Splitter (in1 normals to in2)
// ---------------------------------------------------------------------------
class MultModule : public CoreModuleBase {
public:
    MultModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("mult"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("in2"))
            m_in2Connected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("in2"))
            m_in2Connected = false;
    }

    void process() override {
        const float *in1 = m_inputs[QStringLiteral("in1")].data();
        const float *in2 = m_in2Connected ? m_inputs[QStringLiteral("in2")].data() : in1;
        float *o1a = m_outputs[QStringLiteral("out1a")].data();
        float *o1b = m_outputs[QStringLiteral("out1b")].data();
        float *o1c = m_outputs[QStringLiteral("out1c")].data();
        float *o2a = m_outputs[QStringLiteral("out2a")].data();
        float *o2b = m_outputs[QStringLiteral("out2b")].data();
        float *o2c = m_outputs[QStringLiteral("out2c")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const float v1 = static_cast<float>(finiteOr(in1[i]));
            const float v2 = static_cast<float>(finiteOr(in2[i]));
            o1a[i] = v1;
            o1b[i] = v1;
            o1c[i] = v1;
            o2a[i] = v2;
            o2b[i] = v2;
            o2c[i] = v2;
        }
    }

    void reset() override { resetBaseBuffers(); }

private:
    bool m_in2Connected = false;
};

// ---------------------------------------------------------------------------
// MUTES - 4-Channel Cascaded Optical Performance Mute
// ---------------------------------------------------------------------------
class MutesModule : public CoreModuleBase {
public:
    MutesModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("mutes"), ui, false, sr, bs),
          m_attack(-std::expm1(-1.0 / (0.003 * sr))),
          m_release(-std::expm1(-1.0 / (0.012 * sr))),
          m_meterDecay(std::exp(-static_cast<double>(bs) / (sr * 0.07))) {
        m_gain.fill(1.0);
        m_connected.fill(false);
    }

    void onInputConnected(const QString &port) override { setConnected(port, true); }
    void onInputDisconnected(const QString &port) override { setConnected(port, false); }

    void process() override {
        static const QString kIn[4] = {
            QStringLiteral("in1"), QStringLiteral("in2"), QStringLiteral("in3"), QStringLiteral("in4")
        };
        static const QString kMute[4] = {
            QStringLiteral("mute1"), QStringLiteral("mute2"), QStringLiteral("mute3"), QStringLiteral("mute4")
        };
        static const QString kOut[4] = {
            QStringLiteral("out1"), QStringLiteral("out2"), QStringLiteral("out3"), QStringLiteral("out4")
        };
        static const QString kOn[4] = {
            QStringLiteral("on1"), QStringLiteral("on2"), QStringLiteral("on3"), QStringLiteral("on4")
        };
        static const QString kHold[4] = {
            QStringLiteral("hold1"), QStringLiteral("hold2"), QStringLiteral("hold3"), QStringLiteral("hold4")
        };
        static const QString kLed[4] = {
            QStringLiteral("level1"), QStringLiteral("level2"), QStringLiteral("level3"), QStringLiteral("level4")
        };

        const float *source = m_inputs[kIn[0]].data();
        for (int ch = 0; ch < 4; ++ch) {
            if (m_connected[static_cast<size_t>(ch)])
                source = m_inputs[kIn[ch]].data();

            const float *muteIn = m_inputs[kMute[ch]].data();
            float *outBuf = m_outputs[kOut[ch]].data();
            const bool latched = param(kOn[ch]) >= 0.5;
            const bool open = latched || param(kHold[ch]) >= 0.5;
            double &gain = m_gain[static_cast<size_t>(ch)];
            if (m_firstBlock)
                gain = (latched && !(finiteOr(muteIn[0]) >= 1.0)) ? 1.0 : 0.0;

            double peak = 0.0;
            for (int i = 0; i < m_blockSize; ++i) {
                const bool mutedByCv = finiteOr(muteIn[i]) >= 1.0;
                const double target = (open && !mutedByCv) ? 1.0 : 0.0;
                gain += (target - gain) * (target > 0.5 ? m_attack : m_release);
                if (std::abs(target - gain) < 1e-7)
                    gain = target;
                const double s = clampVal(finiteOr(source[i]), -10.0, 10.0);
                const double y = gain == 0.0 ? 0.0 : s * gain;
                outBuf[i] = static_cast<float>(y);
                peak = std::max(peak, std::abs(y));
            }
            m_leds[kLed[ch]] =
                clampVal(std::max(std::min(1.0, peak / 5.0), m_leds[kLed[ch]] * m_meterDecay), 0.0, 1.0);
        }
        m_firstBlock = false;
    }

    void reset() override {
        resetBaseBuffers();
        m_firstBlock = true;
        m_gain.fill(1.0);
        setParam(QStringLiteral("hold1"), 0.0);
        setParam(QStringLiteral("hold2"), 0.0);
        setParam(QStringLiteral("hold3"), 0.0);
        setParam(QStringLiteral("hold4"), 0.0);
    }

private:
    void setConnected(const QString &port, bool state) {
        if (port == QStringLiteral("in1"))
            m_connected[0] = state;
        else if (port == QStringLiteral("in2"))
            m_connected[1] = state;
        else if (port == QStringLiteral("in3"))
            m_connected[2] = state;
        else if (port == QStringLiteral("in4"))
            m_connected[3] = state;
    }

    double m_attack;
    double m_release;
    double m_meterDecay;
    std::array<double, 4> m_gain{};
    std::array<bool, 4> m_connected{};
    bool m_firstBlock = true;
};

// ---------------------------------------------------------------------------
// S+H - Dual Sample & Hold with Output Slew
// ---------------------------------------------------------------------------
class ShModule : public CoreModuleBase {
public:
    ShModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("sh"), ui, false, sr, bs),
          m_slew1(sr, 0.5),
          m_slew2(sr, 0.5) {}

    void process() override {
        const double slewMs1 = clampVal(param(QStringLiteral("slew1")), 0.0, 1.0) * 50.0;
        const double slewMs2 = clampVal(param(QStringLiteral("slew2")), 0.0, 1.0) * 50.0;
        if (slewMs1 > 0.0)
            m_slew1.setTimeMs(slewMs1);
        if (slewMs2 > 0.0)
            m_slew2.setTimeMs(slewMs2);

        const float *in1 = m_inputs[QStringLiteral("in1")].data();
        const float *in2 = m_inputs[QStringLiteral("in2")].data();
        const float *trig1 = m_inputs[QStringLiteral("trig1")].data();
        const float *trig2 = m_inputs[QStringLiteral("trig2")].data();
        float *out1 = m_outputs[QStringLiteral("out1")].data();
        float *out2 = m_outputs[QStringLiteral("out2")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const bool t1 = std::isfinite(trig1[i]) && trig1[i] >= 1.0f;
            if (t1 && !m_lastTrig1)
                m_held1 = clampVal(finiteOr(in1[i]), -12.0, 12.0);
            m_lastTrig1 = t1;

            const bool t2 = std::isfinite(trig2[i]) && trig2[i] >= 1.0f;
            if (t2 && !m_lastTrig2)
                m_held2 = clampVal(finiteOr(in2[i]), -12.0, 12.0);
            m_lastTrig2 = t2;

            double y1 = m_held1;
            if (slewMs1 > 0.0)
                y1 = m_slew1.process(m_held1);
            else
                m_slew1.reset(m_held1);

            double y2 = m_held2;
            if (slewMs2 > 0.0)
                y2 = m_slew2.process(m_held2);
            else
                m_slew2.reset(m_held2);

            out1[i] = static_cast<float>(y1);
            out2[i] = static_cast<float>(y2);
        }

        m_leds[QStringLiteral("ch1")] = clampVal((m_held1 + 5.0) / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("ch2")] = clampVal((m_held2 + 5.0) / 10.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_held1 = 0.0;
        m_held2 = 0.0;
        m_lastTrig1 = false;
        m_lastTrig2 = false;
        m_slew1.reset(0.0);
        m_slew2.reset(0.0);
    }

private:
    SlewFilter m_slew1;
    SlewFilter m_slew2;
    double m_held1 = 0.0;
    double m_held2 = 0.0;
    bool m_lastTrig1 = false;
    bool m_lastTrig2 = false;
};

// ---------------------------------------------------------------------------
// LOGIC - Dual Boolean Gate Combiner (AND / OR, normalled inputs)
// ---------------------------------------------------------------------------
class LogicModule : public CoreModuleBase {
public:
    LogicModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("logic"), ui, false, sr, bs),
          m_inAndA(bindInput(QStringLiteral("andA"))),
          m_inAndB(bindInput(QStringLiteral("andB"))),
          m_inOrA(bindInput(QStringLiteral("orA"))),
          m_inOrB(bindInput(QStringLiteral("orB"))),
          m_outAnd(bindOutput(QStringLiteral("and"))),
          m_outOr(bindOutput(QStringLiteral("or"))),
          m_ledAnd(bindLed(QStringLiteral("and"))),
          m_ledOr(bindLed(QStringLiteral("or"))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("orA"))
            m_orAConnected = true;
        else if (port == QStringLiteral("orB"))
            m_orBConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("orA"))
            m_orAConnected = false;
        else if (port == QStringLiteral("orB"))
            m_orBConnected = false;
    }

    void process() override {
        constexpr float kThreshold = 2.5f;
        constexpr float kGateHigh = 5.0f;

        const float *andA = m_inAndA;
        const float *andB = m_inAndB;
        const float *orA = m_orAConnected ? m_inOrA : andA;
        const float *orB = m_orBConnected ? m_inOrB : andB;
        float *andOut = m_outAnd;
        float *orOut = m_outOr;

        bool anyAnd = false;
        bool anyOr = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool a = std::isfinite(andA[i]) && andA[i] > kThreshold;
            const bool b = std::isfinite(andB[i]) && andB[i] > kThreshold;
            const bool c = std::isfinite(orA[i]) && orA[i] > kThreshold;
            const bool d = std::isfinite(orB[i]) && orB[i] > kThreshold;
            const bool rAnd = a && b;
            const bool rOr = c || d;
            andOut[i] = rAnd ? kGateHigh : 0.0f;
            orOut[i] = rOr ? kGateHigh : 0.0f;
            anyAnd = anyAnd || rAnd;
            anyOr = anyOr || rOr;
        }

        *m_ledAnd = anyAnd ? 1.0 : 0.0;
        *m_ledOr = anyOr ? 1.0 : 0.0;
    }

    void reset() override { resetBaseBuffers(); }

private:
    bool m_orAConnected = false;
    bool m_orBConnected = false;
    const float *m_inAndA = nullptr;
    const float *m_inAndB = nullptr;
    const float *m_inOrA = nullptr;
    const float *m_inOrB = nullptr;
    float *m_outAnd = nullptr;
    float *m_outOr = nullptr;
    double *m_ledAnd = nullptr;
    double *m_ledOr = nullptr;
};

// ---------------------------------------------------------------------------
// PWM - Anti-Aliased Pulse Width Modulation Comparator
// ---------------------------------------------------------------------------
class PwmModule : public CoreModuleBase {
public:
    PwmModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("pwm"), ui, false, sr, bs),
          m_ledSmoothCoeff(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        const double pw = clampVal(param(QStringLiteral("pw")), 0.0, 1.0);
        const double pwmAmt = clampVal(param(QStringLiteral("pwmAmt")), 0.0, 1.0);
        const double baseThreshold = (pw - 0.5) * 10.0;

        const float *in = m_inputs[QStringLiteral("in")].data();
        const float *pwmCv = m_inputs[QStringLiteral("pwmCV")].data();
        float *out = m_outputs[QStringLiteral("out")].data();
        float *inv = m_outputs[QStringLiteral("inv")].data();

        double highSum = 0.0;
        double invHighSum = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double cv = finiteOr(pwmCv[i]);
            const double sample = finiteOr(in[i]);
            const double threshold = baseThreshold - cv * pwmAmt;
            const double diff = sample - threshold;
            const bool high = diff > 0.0;

            double y = high ? 5.0 : -5.0;
            if (high != m_prevHigh) {
                const double denom = std::abs(m_prevDiff) + std::abs(diff);
                const double crossing = denom > 1e-12 ? std::abs(m_prevDiff) / denom : 0.5;
                const double prevLevel = m_prevHigh ? 5.0 : -5.0;
                const double nextLevel = high ? 5.0 : -5.0;
                y = prevLevel * crossing + nextLevel * (1.0 - crossing);
            }
            m_prevDiff = diff;
            m_prevHigh = high;

            out[i] = static_cast<float>(y);
            inv[i] = static_cast<float>(-y);
            highSum += y / 10.0 + 0.5;
            invHighSum += -y / 10.0 + 0.5;
        }

        const double dutyOut = highSum / std::max(1, m_blockSize);
        const double dutyInv = invHighSum / std::max(1, m_blockSize);
        m_ledOut = m_ledOut * m_ledSmoothCoeff + dutyOut * (1.0 - m_ledSmoothCoeff);
        m_ledInv = m_ledInv * m_ledSmoothCoeff + dutyInv * (1.0 - m_ledSmoothCoeff);
        m_leds[QStringLiteral("out")] = clampVal(m_ledOut, 0.0, 1.0);
        m_leds[QStringLiteral("inv")] = clampVal(m_ledInv, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_prevDiff = 0.0;
        m_prevHigh = false;
        m_ledOut = 0.0;
        m_ledInv = 0.0;
    }

private:
    double m_ledSmoothCoeff;
    double m_prevDiff = 0.0;
    bool m_prevHigh = false;
    double m_ledOut = 0.0;
    double m_ledInv = 0.0;
};

// ---------------------------------------------------------------------------
// RING - Balanced Ring Modulator
// ---------------------------------------------------------------------------
class RingModule : public CoreModuleBase {
public:
    RingModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("ring"), ui, false, sr, bs) {}

    void process() override {
        const double mix = clampVal(param(QStringLiteral("mix")), 0.0, 1.0);
        const float *x = m_inputs[QStringLiteral("x")].data();
        const float *y = m_inputs[QStringLiteral("y")].data();
        float *out = m_outputs[QStringLiteral("out")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const double sx = finiteOr(x[i]);
            const double sy = finiteOr(y[i]);
            const double ringMod = sx * sy * 0.2;
            out[i] = static_cast<float>(softLimitVoltage(sx * (1.0 - mix) + ringMod * mix, 5.0));
        }
    }

    void reset() override { resetBaseBuffers(); }
};

// ---------------------------------------------------------------------------
// QUANT - 16-Scale 1V/Oct Pitch Quantizer with Note-Change Trigger
// ---------------------------------------------------------------------------
class QuantModule : public CoreModuleBase {
public:
    QuantModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("quant"), ui, false, sr, bs),
          m_triggerSamples(std::max(1, static_cast<int>(std::llround(sr * 0.008)))),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))) {}

    void process() override {
        static const std::array<std::vector<int>, 16> kScales = {{
            {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, // 0: chromatic
            {0, 2, 4, 5, 7, 9, 11},                 // 1: major
            {0, 2, 3, 5, 7, 8, 10},                 // 2: minor
            {0, 2, 3, 5, 7, 8, 11},                 // 3: harmonicMin
            {0, 2, 3, 5, 7, 9, 11},                 // 4: melodicMin
            {0, 2, 3, 5, 7, 9, 10},                 // 5: dorian
            {0, 1, 3, 5, 7, 8, 10},                 // 6: phrygian
            {0, 2, 4, 6, 7, 9, 11},                 // 7: lydian
            {0, 2, 4, 5, 7, 9, 10},                 // 8: mixolydian
            {0, 1, 3, 5, 6, 8, 10},                 // 9: locrian
            {0, 2, 4, 7, 9},                        // 10: pentatonicMaj
            {0, 3, 5, 7, 10},                       // 11: pentatonicMin
            {0, 3, 5, 6, 7, 10},                    // 12: blues
            {0, 2, 4, 6, 8, 10},                    // 13: wholetone
            {0, 2, 3, 5, 6, 8, 9, 11},              // 14: diminished
            {0, 3, 4, 7, 8, 11}                     // 15: augmented
        }};

        const int scaleIdx = static_cast<int>(
            clampVal(std::round(param(QStringLiteral("scale"))), 0.0, 15.0));
        const int octOffset = static_cast<int>(
            clampVal(std::round(param(QStringLiteral("octave"))), -2.0, 2.0));
        const int semiOffset = static_cast<int>(
            clampVal(std::round(param(QStringLiteral("semitone"))), 0.0, 11.0));
        const auto &scale = kScales[static_cast<size_t>(scaleIdx)];

        const float *cvIn = m_inputs[QStringLiteral("cv")].data();
        float *cvOut = m_outputs[QStringLiteral("cv")].data();
        float *trigOut = m_outputs[QStringLiteral("trigger")].data();

        bool noteChanged = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const double inV = clampVal(finiteOr(cvIn[i]), -5.0, 5.0);
            const double semitones = inV * 12.0;
            const int baseOct = static_cast<int>(std::floor(semitones / 12.0));

            int nearest = baseOct * 12 + scale[0];
            double minDist = std::numeric_limits<double>::infinity();
            for (int delta = -1; delta <= 1; ++delta) {
                const int octBase = (baseOct + delta) * 12;
                for (int note : scale) {
                    const int cand = octBase + note;
                    const double dist = std::abs(semitones - static_cast<double>(cand));
                    if (dist < minDist) {
                        minDist = dist;
                        nearest = cand;
                    }
                }
            }

            const double quantized = static_cast<double>(nearest + semiOffset + octOffset * 12) / 12.0;
            cvOut[i] = static_cast<float>(quantized);

            if (std::abs(quantized - m_lastQuantized) > 0.001) {
                m_lastQuantized = quantized;
                m_triggerRemaining = m_triggerSamples;
                noteChanged = true;
            }
            trigOut[i] = m_triggerRemaining > 0 ? 5.0f : 0.0f;
            if (m_triggerRemaining > 0)
                --m_triggerRemaining;
        }

        m_leds[QStringLiteral("active")] =
            noteChanged ? 1.0 : m_leds[QStringLiteral("active")] * m_ledDecay;
    }

    void reset() override {
        resetBaseBuffers();
        m_lastQuantized = 0.0;
        m_triggerRemaining = 0;
    }

private:
    int m_triggerSamples;
    double m_ledDecay;
    double m_lastQuantized = 0.0;
    int m_triggerRemaining = 0;
};

// ---------------------------------------------------------------------------
// OCTO SEND / OCTO RECEIVE - 8-Lane Zero-Latency Trunk Routing
// (Actual lane routing is compiled directly by RackEngine::compileGraph)
// ---------------------------------------------------------------------------
class OctoTrunkModule : public CoreModuleBase {
public:
    OctoTrunkModule(const QString &typeId, const UiContract &ui, int sr, int bs)
        : CoreModuleBase(typeId, ui, false, sr, bs) {}

    void process() override {}
    void reset() override { resetBaseBuffers(); }
};

// ---------------------------------------------------------------------------
// OUT - Stereo Audio Output Sink & Peak Meter
// ---------------------------------------------------------------------------
class OutModule : public CoreModuleBase {
public:
    OutModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("out"), ui, true, sr, bs) {}

    void process() override {
        const float *inL = m_inputs[QStringLiteral("L")].data();
        const float *inR = m_inputs[QStringLiteral("R")].data();
        double peakL = 0.0;
        double peakR = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            peakL = std::max(peakL, std::abs(finiteOr(inL[i])));
            peakR = std::max(peakR, std::abs(finiteOr(inR[i])));
        }
        m_leds[QStringLiteral("L")] = clampVal(peakL / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("R")] = clampVal(peakR / 5.0, 0.0, 1.0);
    }

    void reset() override { resetBaseBuffers(); }
};

// ---------------------------------------------------------------------------
// CMP2 - Dual Window Comparator with Logic & Flip-Flop Outputs
// ---------------------------------------------------------------------------
class Cmp2Module : public CoreModuleBase {
public:
    Cmp2Module(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("cmp2"), ui, false, sr, bs) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("in2")) m_in2Connected = true;
        else if (port == QStringLiteral("shiftCV2")) m_shCv2Connected = true;
        else if (port == QStringLiteral("sizeCV2")) m_szCv2Connected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("in2")) m_in2Connected = false;
        else if (port == QStringLiteral("shiftCV2")) m_shCv2Connected = false;
        else if (port == QStringLiteral("sizeCV2")) m_szCv2Connected = false;
    }

    void process() override {
        const double sh1 = clampVal(param(QStringLiteral("shift1")), -5.0, 5.0);
        const double sz1 = clampVal(param(QStringLiteral("size1")), 0.0, 10.0);
        const double sh2 = clampVal(param(QStringLiteral("shift2")), -5.0, 5.0);
        const double sz2 = clampVal(param(QStringLiteral("size2")), 0.0, 10.0);

        const float *in1 = m_inputs[QStringLiteral("in1")].data();
        const float *shCv1 = m_inputs[QStringLiteral("shiftCV1")].data();
        const float *szCv1 = m_inputs[QStringLiteral("sizeCV1")].data();
        const float *in2 = m_in2Connected ? m_inputs[QStringLiteral("in2")].data() : in1;
        const float *shCv2 = m_shCv2Connected ? m_inputs[QStringLiteral("shiftCV2")].data() : shCv1;
        const float *szCv2 = m_szCv2Connected ? m_inputs[QStringLiteral("sizeCV2")].data() : szCv1;

        float *out1 = m_outputs[QStringLiteral("out1")].data();
        float *not1 = m_outputs[QStringLiteral("not1")].data();
        float *out2 = m_outputs[QStringLiteral("out2")].data();
        float *not2 = m_outputs[QStringLiteral("not2")].data();
        float *andOut = m_outputs[QStringLiteral("and")].data();
        float *orOut = m_outputs[QStringLiteral("or")].data();
        float *xorOut = m_outputs[QStringLiteral("xor")].data();
        float *ffOut = m_outputs[QStringLiteral("ff")].data();

        bool lastS1 = false, lastS2 = false, lastAnd = false, lastOr = false, lastXor = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const double c1 = sh1 + finiteOr(shCv1[i]);
            const double effSz1 = sz1 + finiteOr(szCv1[i]);
            const double c2 = sh2 + finiteOr(shCv2[i]);
            const double effSz2 = sz2 + finiteOr(szCv2[i]);

            const bool s1 = (effSz1 > 0.0) && (std::abs(finiteOr(in1[i]) - c1) <= effSz1 * 0.5);
            const bool s2 = (effSz2 > 0.0) && (std::abs(finiteOr(in2[i]) - c2) <= effSz2 * 0.5);
            const bool rXor = s1 != s2;
            if (rXor && !m_lastXor)
                m_ffState = !m_ffState;
            m_lastXor = rXor;

            out1[i] = s1 ? 10.0f : 0.0f;
            not1[i] = s1 ? 0.0f : 10.0f;
            out2[i] = s2 ? 10.0f : 0.0f;
            not2[i] = s2 ? 0.0f : 10.0f;
            andOut[i] = (s1 && s2) ? 10.0f : 0.0f;
            orOut[i] = (s1 || s2) ? 10.0f : 0.0f;
            xorOut[i] = rXor ? 10.0f : 0.0f;
            ffOut[i] = m_ffState ? 10.0f : 0.0f;

            lastS1 = s1;
            lastS2 = s2;
            lastAnd = s1 && s2;
            lastOr = s1 || s2;
            lastXor = rXor;
        }

        m_leds[QStringLiteral("state1")] = lastS1 ? 1.0 : 0.0;
        m_leds[QStringLiteral("state2")] = lastS2 ? 1.0 : 0.0;
        m_leds[QStringLiteral("and")] = lastAnd ? 1.0 : 0.0;
        m_leds[QStringLiteral("or")] = lastOr ? 1.0 : 0.0;
        m_leds[QStringLiteral("xor")] = lastXor ? 1.0 : 0.0;
        m_leds[QStringLiteral("ff")] = m_ffState ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_ffState = false;
        m_lastXor = false;
    }

private:
    bool m_in2Connected = false;
    bool m_shCv2Connected = false;
    bool m_szCv2Connected = false;
    bool m_ffState = false;
    bool m_lastXor = false;
};

// ---------------------------------------------------------------------------
// MATRIX - 4x4 DC-Coupled Matrix Mixer with 5ms Per-Route Gain Smoothing
// ---------------------------------------------------------------------------
class MatrixModule : public CoreModuleBase {
public:
    MatrixModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("matrix"), ui, false, sr, bs),
          m_ledDecay(std::exp(-static_cast<double>(bs) / (sr * 0.1))),
          m_gainSmooth(1.0 - std::exp(-1.0 / (0.005 * sr))) {}

    void process() override {
        if (!m_bound) {
            static constexpr char kRows[4] = {'a', 'b', 'c', 'd'};
            static const QString kMode[4] = {
                QStringLiteral("modeA"), QStringLiteral("modeB"), QStringLiteral("modeC"), QStringLiteral("modeD")
            };
            static const QString kOut[4] = {
                QStringLiteral("outA"), QStringLiteral("outB"), QStringLiteral("outC"), QStringLiteral("outD")
            };
            m_in[0] = bindInput(QStringLiteral("in1"));
            m_in[1] = bindInput(QStringLiteral("in2"));
            m_in[2] = bindInput(QStringLiteral("in3"));
            m_in[3] = bindInput(QStringLiteral("in4"));
            for (int r = 0; r < 4; ++r) {
                m_pMode[static_cast<size_t>(r)] = bindParam(kMode[r]);
                m_out[static_cast<size_t>(r)] = bindOutput(kOut[r]);
                m_ledOut[static_cast<size_t>(r)] = bindLed(kOut[r]);
                for (int c = 0; c < 4; ++c)
                    m_pCell[static_cast<size_t>(r * 4 + c)] = bindParam(QStringLiteral("%1%2").arg(QLatin1Char(kRows[r])).arg(c + 1));
            }
            m_bound = true;
        }

        for (int r = 0; r < 4; ++r) {
            const bool bipolar = *m_pMode[static_cast<size_t>(r)] >= 0.5;
            double targets[4];
            for (int c = 0; c < 4; ++c) {
                const double raw = clampVal(*m_pCell[static_cast<size_t>(r * 4 + c)], 0.0, 1.0);
                targets[c] = bipolar ? (raw * 2.0 - 1.0) : raw;
                if (m_first)
                    m_curGains[static_cast<size_t>(r * 4 + c)] = targets[c];
            }
            float *outBuf = m_out[static_cast<size_t>(r)];
            double peak = 0.0;
            for (int i = 0; i < m_blockSize; ++i) {
                double sum = 0.0;
                for (int c = 0; c < 4; ++c) {
                    double &g = m_curGains[static_cast<size_t>(r * 4 + c)];
                    g += m_gainSmooth * (targets[c] - g);
                    sum += finiteOr(m_in[static_cast<size_t>(c)][i]) * g;
                }
                const double lim = softLimitVoltage(sum, 10.0);
                outBuf[i] = static_cast<float>(lim);
                peak = std::max(peak, std::abs(lim));
            }
            double &led = *m_ledOut[static_cast<size_t>(r)];
            led = clampVal(std::max(peak * 0.2, led * m_ledDecay), 0.0, 1.0);
        }
        m_first = false;
    }

    void reset() override {
        resetBaseBuffers();
        m_curGains.fill(0.0);
        m_first = true;
    }

private:
    double m_ledDecay;
    double m_gainSmooth;
    std::array<double, 16> m_curGains{};
    bool m_first = true;
    bool m_bound = false;
    std::array<const double *, 4> m_pMode{};
    std::array<const double *, 16> m_pCell{};
    std::array<const float *, 4> m_in{};
    std::array<float *, 4> m_out{};
    std::array<double *, 4> m_ledOut{};
};

} // namespace

void appendUtilityModules(QList<ModuleDefinition> &out) {
    // VCA
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("ch1Gain"), QStringLiteral("Ch1"), 0.0, 1.0, 0.8),
            makeKnob(QStringLiteral("ch2Gain"), QStringLiteral("Ch2"), 0.0, 1.0, 0.8),
        };
        ui.inputs = {
            makePort(QStringLiteral("ch1In"), QStringLiteral("In 1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("ch1CV"), QStringLiteral("CV 1"), SignalType::Cv, true, 0.0, 5.0, 5.0),
            makePort(QStringLiteral("ch2In"), QStringLiteral("In 2"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("ch2CV"), QStringLiteral("CV 2"), SignalType::Cv, true, 0.0, 5.0, 5.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("ch1Out"), QStringLiteral("Out1"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("ch2Out"), QStringLiteral("Out2"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("vca");
        def.name = QStringLiteral("VCA");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<VcaModule>(ui, sr, bs); };
        out.append(def);
    }

    // MIX
    {
        UiContract ui;
        ui.leds = {QStringLiteral("level")};
        ui.knobs = {
            makeKnob(QStringLiteral("lvl1"), QStringLiteral("1"), 0.0, 1.0, 0.8),
            makeKnob(QStringLiteral("lvl2"), QStringLiteral("2"), 0.0, 1.0, 0.8),
            makeKnob(QStringLiteral("lvl3"), QStringLiteral("3"), 0.0, 1.0, 0.8),
            makeKnob(QStringLiteral("lvl4"), QStringLiteral("4"), 0.0, 1.0, 0.8),
        };
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In 1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In 2"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in3"), QStringLiteral("In 3"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in4"), QStringLiteral("In 4"), SignalType::Any, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("mix");
        def.name = QStringLiteral("MIX");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MixModule>(ui, sr, bs); };
        out.append(def);
    }

    // ATTN
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("atten1"), QStringLiteral("Att1"), 0.0, 1.0, 1.0),
            makeKnob(QStringLiteral("offset1"), QStringLiteral("Off1"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("atten2"), QStringLiteral("Att2"), 0.0, 1.0, 1.0),
            makeKnob(QStringLiteral("offset2"), QStringLiteral("Off2"), 0.0, 1.0, 0.5),
        };
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In2"), SignalType::Any, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1"), QStringLiteral("Out1"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out2"), QStringLiteral("Out2"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("atten");
        def.name = QStringLiteral("ATTN");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<AttenModule>(ui, sr, bs); };
        out.append(def);
    }

    // SLEW
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("rate1"), QStringLiteral("Rate1"), 0.0, 1.0, 0.1),
            makeKnob(QStringLiteral("rate2"), QStringLiteral("Rate2"), 0.0, 1.0, 0.1),
        };
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("cv1"), QStringLiteral("CV1"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In2"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("cv2"), QStringLiteral("CV2"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1"), QStringLiteral("Out1"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out2"), QStringLiteral("Out2"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("slew");
        def.name = QStringLiteral("SLEW");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SlewModule>(ui, sr, bs); };
        out.append(def);
    }

    // MULT
    {
        UiContract ui;
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In 1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In 2"), SignalType::Any, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1a"), QStringLiteral("1A"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out1b"), QStringLiteral("1B"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out1c"), QStringLiteral("1C"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out2a"), QStringLiteral("2A"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out2b"), QStringLiteral("2B"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out2c"), QStringLiteral("2C"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("mult");
        def.name = QStringLiteral("MULT");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MultModule>(ui, sr, bs); };
        out.append(def);
    }

    // MUTES
    {
        UiContract ui;
        for (int n = 1; n <= 4; ++n) {
            const QString s = QString::number(n);
            ui.leds.append(QStringLiteral("level") + s);
            ui.switches.append(makeSwitch(QStringLiteral("on") + s, s, 1.0, {0.0, 1.0},
                                          {QStringLiteral("Off"), QStringLiteral("On")}));
            ui.buttons.append(makeButton(QStringLiteral("hold") + s, QStringLiteral("H") + s, 0.0, true, true));
            ui.inputs.append(makePort(QStringLiteral("in") + s, QStringLiteral("In") + s,
                                      SignalType::Any, true, -10.0, 10.0, 0.0));
            ui.inputs.append(makePort(QStringLiteral("mute") + s, QStringLiteral("M") + s,
                                      SignalType::Gate, true, 0.0, 10.0, 0.0));
            ui.outputs.append(makePort(QStringLiteral("out") + s, QStringLiteral("Out") + s,
                                       SignalType::Any, false, -10.0, 10.0));
        }

        ModuleDefinition def;
        def.id = QStringLiteral("mutes");
        def.name = QStringLiteral("MUTES");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MutesModule>(ui, sr, bs); };
        out.append(def);
    }

    // S+H
    {
        UiContract ui;
        ui.staggeredSockets = true;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("slew1"), QStringLiteral("Slw1"), 0.0, 1.0, 0.0),
            makeKnob(QStringLiteral("slew2"), QStringLiteral("Slw2"), 0.0, 1.0, 0.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In1"), SignalType::Any, true, -12.0, 12.0, 0.0),
            makePort(QStringLiteral("trig1"), QStringLiteral("Trg1"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In2"), SignalType::Any, true, -12.0, 12.0, 0.0),
            makePort(QStringLiteral("trig2"), QStringLiteral("Trg2"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1"), QStringLiteral("Out1"), SignalType::Cv, false, -12.0, 12.0),
            makePort(QStringLiteral("out2"), QStringLiteral("Out2"), SignalType::Cv, false, -12.0, 12.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("sh");
        def.name = QStringLiteral("S+H");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-twelve");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ShModule>(ui, sr, bs); };
        out.append(def);
    }

    // LOGIC
    {
        UiContract ui;
        ui.leds = {QStringLiteral("and"), QStringLiteral("or")};
        ui.inputs = {
            makePort(QStringLiteral("andA"), QStringLiteral("AND A"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("andB"), QStringLiteral("AND B"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("orA"), QStringLiteral("OR A"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("orB"), QStringLiteral("OR B"), SignalType::Gate, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("and"), QStringLiteral("AND"), SignalType::Gate, false, 0.0, 5.0),
            makePort(QStringLiteral("or"), QStringLiteral("OR"), SignalType::Gate, false, 0.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("logic");
        def.name = QStringLiteral("LOGIC");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<LogicModule>(ui, sr, bs); };
        out.append(def);
    }

    // PWM
    {
        UiContract ui;
        ui.leds = {QStringLiteral("out"), QStringLiteral("inv")};
        ui.knobs = {
            makeKnob(QStringLiteral("pw"), QStringLiteral("PW"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("pwmAmt"), QStringLiteral("Amt"), 0.0, 1.0, 0.5),
        };
        ui.inputs = {
            makePort(QStringLiteral("in"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("pwmCV"), QStringLiteral("CV"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("inv"), QStringLiteral("Inv"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("pwm");
        def.name = QStringLiteral("PWM");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-nine");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<PwmModule>(ui, sr, bs); };
        out.append(def);
    }

    // RING
    {
        UiContract ui;
        ui.knobs = {
            makeKnob(QStringLiteral("mix"), QStringLiteral("Mix"), 0.0, 1.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("x"), QStringLiteral("X"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("y"), QStringLiteral("Y"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Out"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("ring");
        def.name = QStringLiteral("RING");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("effect");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<RingModule>(ui, sr, bs); };
        out.append(def);
    }

    // QUANT
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("scale"), QStringLiteral("Scale"), 0.0, 15.0, 1.0, 1.0),
            makeKnob(QStringLiteral("octave"), QStringLiteral("Oct"), -2.0, 2.0, 0.0, 1.0),
            makeKnob(QStringLiteral("semitone"), QStringLiteral("Semi"), 0.0, 11.0, 0.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("cv"), QStringLiteral("In"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("cv"), QStringLiteral("Out"), SignalType::Cv, false, -7.0, 95.0 / 12.0),
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, false, 0.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("quant");
        def.name = QStringLiteral("QUANT");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-nine");
        def.category = QStringLiteral("quantizer");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<QuantModule>(ui, sr, bs); };
        out.append(def);
    }

    // OCTO SEND
    {
        UiContract ui;
        for (int n = 1; n <= 8; ++n) {
            const QString s = QString::number(n);
            ui.inputs.append(makePort(QStringLiteral("in") + s, s, SignalType::Any, true, -10.0, 10.0, 0.0));
        }
        ui.outputs = {
            makePort(QStringLiteral("link"), QStringLiteral("LINK"), SignalType::OctoLink, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("octo-send");
        def.name = QStringLiteral("OCTO TX");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) {
            return std::make_unique<OctoTrunkModule>(QStringLiteral("octo-send"), ui, sr, bs);
        };
        out.append(def);
    }

    // OCTO RECEIVE
    {
        UiContract ui;
        ui.inputs = {
            makePort(QStringLiteral("link"), QStringLiteral("LINK"), SignalType::OctoLink, true, -10.0, 10.0, 0.0),
        };
        for (int n = 1; n <= 8; ++n) {
            const QString s = QString::number(n);
            ui.outputs.append(makePort(QStringLiteral("out") + s, s, SignalType::Any, false, -10.0, 10.0));
        }

        ModuleDefinition def;
        def.id = QStringLiteral("octo-receive");
        def.name = QStringLiteral("OCTO RX");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) {
            return std::make_unique<OctoTrunkModule>(QStringLiteral("octo-receive"), ui, sr, bs);
        };
        out.append(def);
    }

    // CMP2
    {
        UiContract ui;
        ui.leds = {QStringLiteral("state1"), QStringLiteral("state2"), QStringLiteral("and"),
                   QStringLiteral("or"), QStringLiteral("xor"), QStringLiteral("ff")};
        ui.knobs = {
            makeKnob(QStringLiteral("shift1"), QStringLiteral("Shft1"), -5.0, 5.0, 0.0),
            makeKnob(QStringLiteral("size1"), QStringLiteral("Size1"), 0.0, 10.0, 5.0),
            makeKnob(QStringLiteral("shift2"), QStringLiteral("Shft2"), -5.0, 5.0, 0.0),
            makeKnob(QStringLiteral("size2"), QStringLiteral("Size2"), 0.0, 10.0, 5.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In1"), SignalType::Cv, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("shiftCV1"), QStringLiteral("Sh1"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("sizeCV1"), QStringLiteral("Sz1"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In2"), SignalType::Cv, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("shiftCV2"), QStringLiteral("Sh2"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("sizeCV2"), QStringLiteral("Sz2"), SignalType::Cv, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1"), QStringLiteral("Out1"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("not1"), QStringLiteral("Not1"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("out2"), QStringLiteral("Out2"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("not2"), QStringLiteral("Not2"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("and"), QStringLiteral("AND"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("or"), QStringLiteral("OR"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("xor"), QStringLiteral("XOR"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("ff"), QStringLiteral("FF"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("cmp2");
        def.name = QStringLiteral("CMP2");
        def.hp = 6;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<Cmp2Module>(ui, sr, bs); };
        out.append(def);
    }

    // MATRIX
    {
        UiContract ui;
        ui.leds = {QStringLiteral("outA"), QStringLiteral("outB"), QStringLiteral("outC"), QStringLiteral("outD")};
        static const char kRowCh[4] = {'a', 'b', 'c', 'd'};
        static const char kRowUp[4] = {'A', 'B', 'C', 'D'};
        for (int r = 0; r < 4; ++r) {
            for (int c = 1; c <= 4; ++c) {
                ui.knobs.append(makeKnob(
                    QStringLiteral("%1%2").arg(QLatin1Char(kRowCh[r])).arg(c),
                    QStringLiteral("%1>%2").arg(c).arg(QLatin1Char(kRowUp[r])),
                    0.0, 1.0, 0.0, 0.0, true));
            }
            ui.switches.append(makeSwitch(
                QStringLiteral("mode%1").arg(QLatin1Char(kRowUp[r])),
                QStringLiteral("%1±").arg(QLatin1Char(kRowUp[r])),
                0.0, {0.0, 1.0}, {QStringLiteral("Uni"), QStringLiteral("Bi")}));
        }
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("In1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("In2"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in3"), QStringLiteral("In3"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in4"), QStringLiteral("In4"), SignalType::Any, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outA"), QStringLiteral("A"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("outB"), QStringLiteral("B"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("outC"), QStringLiteral("C"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("outD"), QStringLiteral("D"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("matrix");
        def.name = QStringLiteral("MATRIX");
        def.hp = 8;
        def.colorToken = QStringLiteral("module-color-ten");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MatrixModule>(ui, sr, bs); };
        out.append(def);
    }

    // OUT (audio output sink)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("L"), QStringLiteral("R")};
        ui.knobs = {
            makeKnob(QStringLiteral("volume"), QStringLiteral("Vol"), 0.0, 1.0, 0.8),
        };
        ui.inputs = {
            makePort(QStringLiteral("L"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("R"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("out");
        def.name = QStringLiteral("OUT");
        def.hp = 3;
        def.role = ModuleRole::AudioOutput;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("output");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<OutModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
