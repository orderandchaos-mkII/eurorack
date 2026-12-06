#include "core_modules.h"
#include "module_base.h"

#include <sndfile.h>

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>

#include <array>
#include <atomic>
#include <cmath>
#include <vector>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// DB - Stereo 12-Segment VU / Peak Bar Meter with Thru Outputs
// ---------------------------------------------------------------------------
class DbModule : public CoreModuleBase {
public:
    DbModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("db"), ui, false, sr, bs),
          m_vuAlpha(1.0 - std::exp(-static_cast<double>(bs) / (sr * 0.12))),
          m_peakDecay(std::exp(-static_cast<double>(bs) / (sr * 0.35))),
          m_holdBlocks(std::max(1, static_cast<int>(std::llround(sr * 0.8 / bs)))) {}

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("R"))
            m_rConnected = true;
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("R"))
            m_rConnected = false;
    }

    void process() override {
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));
        const bool hold = param(QStringLiteral("hold")) >= 0.5;

        const float *inL = m_inputs[QStringLiteral("L")].data();
        const float *inR = m_rConnected ? m_inputs[QStringLiteral("R")].data() : inL;
        float *outL = m_outputs[QStringLiteral("outL")].data();
        float *outR = m_outputs[QStringLiteral("outR")].data();

        double sumSqL = 0.0, sumSqR = 0.0;
        double pkL = 0.0, pkR = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const double l = finiteOr(inL[i]);
            const double r = finiteOr(inR[i]);
            outL[i] = static_cast<float>(l);
            outR[i] = static_cast<float>(r);
            sumSqL += l * l;
            sumSqR += r * r;
            pkL = std::max(pkL, std::abs(l));
            pkR = std::max(pkR, std::abs(r));
        }

        const double rmsL = std::sqrt(sumSqL / std::max(1, m_blockSize)) / 5.0;
        const double rmsR = std::sqrt(sumSqR / std::max(1, m_blockSize)) / 5.0;
        m_vuL += m_vuAlpha * (rmsL - m_vuL);
        m_vuR += m_vuAlpha * (rmsR - m_vuR);

        const double normPkL = pkL / 5.0;
        const double normPkR = pkR / 5.0;
        if (normPkL >= m_holdL) {
            m_holdL = normPkL;
            m_holdLeftL = m_holdBlocks;
        } else if (hold && m_holdLeftL > 0) {
            --m_holdLeftL;
        } else {
            m_holdL *= m_peakDecay;
        }

        if (normPkR >= m_holdR) {
            m_holdR = normPkR;
            m_holdLeftR = m_holdBlocks;
        } else if (hold && m_holdLeftR > 0) {
            --m_holdLeftR;
        } else {
            m_holdR *= m_peakDecay;
        }

        auto toSegs = [](double linear) {
            const double db = 20.0 * std::log10(std::max(1e-4, linear));
            // Map -48 dB .. +6 dB onto 0 .. 12 segments
            return clampVal((db + 48.0) / 54.0, 0.0, 1.0) * 12.0;
        };

        const double dispL = (mode == 0) ? m_vuL : (mode == 1 ? normPkL : std::max(m_vuL, m_holdL));
        const double dispR = (mode == 0) ? m_vuR : (mode == 1 ? normPkR : std::max(m_vuR, m_holdR));
        const double segL = toSegs(dispL);
        const double segR = toSegs(dispR);

        if (!m_ledsBound) {
            for (int s = 0; s < 12; ++s) {
                m_ledL[static_cast<size_t>(s)] = bindLed(QStringLiteral("L%1").arg(s));
                m_ledR[static_cast<size_t>(s)] = bindLed(QStringLiteral("R%1").arg(s));
            }
            m_ledPeakL = bindLed(QStringLiteral("peakL"));
            m_ledPeakR = bindLed(QStringLiteral("peakR"));
            m_ledsBound = true;
        }
        for (int s = 0; s < 12; ++s) {
            *m_ledL[static_cast<size_t>(s)] = (segL > s + 0.3) ? 1.0 : 0.0;
            *m_ledR[static_cast<size_t>(s)] = (segR > s + 0.3) ? 1.0 : 0.0;
        }
        *m_ledPeakL = clampVal(m_holdL, 0.0, 1.0);
        *m_ledPeakR = clampVal(m_holdR, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        m_vuL = m_vuR = m_holdL = m_holdR = 0.0;
        m_holdLeftL = m_holdLeftR = 0;
    }

private:
    double m_vuAlpha;
    double m_peakDecay;
    int m_holdBlocks;
    bool m_ledsBound = false;
    std::array<double *, 12> m_ledL{};
    std::array<double *, 12> m_ledR{};
    double *m_ledPeakL = nullptr;
    double *m_ledPeakR = nullptr;
    double m_vuL = 0.0;
    double m_vuR = 0.0;
    double m_holdL = 0.0;
    double m_holdR = 0.0;
    int m_holdLeftL = 0;
    int m_holdLeftR = 0;
    bool m_rConnected = false;
};

// ---------------------------------------------------------------------------
// SCOPE - Dual-Channel Triggered Oscilloscope with Lock-Free Live Trace
// ---------------------------------------------------------------------------
class ScopeModule : public CoreModuleBase {
public:
    static constexpr int kTraceSize = 64;

    ScopeModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("scope"), ui, false, sr, bs),
          m_ring1(2048, 0.0f),
          m_ring2(2048, 0.0f) {
        for (auto &v : m_trace)
            v.store(0.0f, std::memory_order_relaxed);
    }

    void process() override {
        const double timeKnob = clampVal(param(QStringLiteral("time")), 0.0, 1.0);
        const double gain1 = expMap(clampVal(param(QStringLiteral("gain1")), 0.0, 1.0), 0.2, 5.0);
        const double gain2 = expMap(clampVal(param(QStringLiteral("gain2")), 0.0, 1.0), 0.2, 5.0);
        const double off1 = (clampVal(param(QStringLiteral("offset1")), 0.0, 1.0) - 0.5) * 2.0;
        const double off2 = (clampVal(param(QStringLiteral("offset2")), 0.0, 1.0) - 0.5) * 2.0;
        const double trigLevel = (clampVal(param(QStringLiteral("trigger")), 0.0, 1.0) - 0.5) * 10.0;

        const float *in1 = m_inputs[QStringLiteral("in1")].data();
        const float *in2 = m_inputs[QStringLiteral("in2")].data();
        float *out1 = m_outputs[QStringLiteral("out1")].data();
        float *out2 = m_outputs[QStringLiteral("out2")].data();

        double pk1 = 0.0, pk2 = 0.0;
        const int rLen = static_cast<int>(m_ring1.size());
        for (int i = 0; i < m_blockSize; ++i) {
            const float s1 = static_cast<float>(finiteOr(in1[i]));
            const float s2 = static_cast<float>(finiteOr(in2[i]));
            out1[i] = s1;
            out2[i] = s2;
            m_ring1[static_cast<size_t>(m_write)] = s1;
            m_ring2[static_cast<size_t>(m_write)] = s2;
            m_write = (m_write + 1) % rLen;
            pk1 = std::max(pk1, std::abs(static_cast<double>(s1)));
            pk2 = std::max(pk2, std::abs(static_cast<double>(s2)));
        }

        // Triggered dual-channel trace (32 Ch1 + 32 Ch2 packed into 64 floats for Y-T, X-Y, and Split modes).
        constexpr int kHalf = kTraceSize / 2;
        const int stride = std::max(1, static_cast<int>(std::round(expMap(timeKnob, 1.0, 24.0))));
        const int span = stride * kHalf;
        int start = (m_write - span - 256 + rLen * 2) % rLen;
        for (int s = 0; s < 256; ++s) {
            const int prevIdx = (start + s - 1 + rLen) % rLen;
            const int curIdx = (start + s) % rLen;
            if (m_ring1[static_cast<size_t>(prevIdx)] < trigLevel
                && m_ring1[static_cast<size_t>(curIdx)] >= trigLevel) {
                start = curIdx;
                break;
            }
        }
        for (int k = 0; k < kHalf; ++k) {
            const size_t rIdx = static_cast<size_t>((start + k * stride) % rLen);
            const float n1 = static_cast<float>(clampVal((m_ring1[rIdx] / 5.0) * gain1 + off1, -1.0, 1.0));
            const float n2 = static_cast<float>(clampVal((m_ring2[rIdx] / 5.0) * gain2 + off2, -1.0, 1.0));
            m_trace[static_cast<size_t>(k)].store(n1, std::memory_order_relaxed);
            m_trace[static_cast<size_t>(kHalf + k)].store(n2, std::memory_order_relaxed);
        }

        m_leds[QStringLiteral("ch1")] = clampVal(pk1 / 5.0, 0.0, 1.0);
        m_leds[QStringLiteral("ch2")] = clampVal(pk2 / 5.0, 0.0, 1.0);
    }

    int copyDisplayTrace(float *outBuf, int maxSamples) const override {
        const int n = std::min(kTraceSize, maxSamples);
        for (int i = 0; i < n; ++i)
            outBuf[i] = m_trace[static_cast<size_t>(i)].load(std::memory_order_relaxed);
        return n;
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_ring1.begin(), m_ring1.end(), 0.0f);
        std::fill(m_ring2.begin(), m_ring2.end(), 0.0f);
        for (auto &v : m_trace)
            v.store(0.0f, std::memory_order_relaxed);
    }

private:
    std::vector<float> m_ring1, m_ring2;
    std::array<std::atomic<float>, kTraceSize> m_trace{};
    int m_write = 0;
};

// ---------------------------------------------------------------------------
// SPECTRUM / SPECTRO / PLOT - Shared Real-Time Audio Analyzer Display Modules
// ---------------------------------------------------------------------------
class AnalyzerDisplayModule : public CoreModuleBase {
public:
    enum class Kind { Spectrum, Spectrogram, Plot };
    static constexpr int kBins = 32;

    AnalyzerDisplayModule(const QString &typeId, Kind kind, const UiContract &ui, int sr, int bs)
        : CoreModuleBase(typeId, ui, false, sr, bs),
          m_kind(kind),
          m_ring(512, 0.0f) {
        m_smooth.fill(0.0);
        for (auto &v : m_trace)
            v.store(0.0f, std::memory_order_relaxed);
    }

    void process() override {
        const float *in = m_inputs[QStringLiteral("audio")].data();
        float *out = m_outputs[QStringLiteral("out")].data();
        const bool frozen = hasParam(QStringLiteral("freeze")) && param(QStringLiteral("freeze")) >= 0.5;

        double peak = 0.0;
        const int rLen = static_cast<int>(m_ring.size());
        for (int i = 0; i < m_blockSize; ++i) {
            const float s = static_cast<float>(finiteOr(in[i]));
            out[i] = s;
            peak = std::max(peak, std::abs(static_cast<double>(s)));
            if (!frozen) {
                m_ring[static_cast<size_t>(m_write)] = s;
                m_write = (m_write + 1) % rLen;
            }
        }

        if (!frozen) {
            if (m_kind == Kind::Plot) {
                const int stride = std::max(1, rLen / kBins);
                for (int k = 0; k < kBins; ++k) {
                    const float s = m_ring[static_cast<size_t>((m_write + k * stride) % rLen)];
                    m_trace[static_cast<size_t>(k)].store(static_cast<float>(clampVal(s / 5.0, -1.0, 1.0)),
                                                          std::memory_order_relaxed);
                }
            } else {
                // Lightweight 32-band Goertzel log-spaced spectral analyzer (RT safe, zero allocs)
                const double floorDb = -90.0 + clampVal(param(QStringLiteral("floor")), 0.0, 1.0) * 45.0;
                const double decay = hasParam(QStringLiteral("decay"))
                                         ? (0.55 + clampVal(param(QStringLiteral("decay")), 0.0, 1.0) * 0.4)
                                         : 0.78;
                const double sr = static_cast<double>(m_sampleRate);
                constexpr int kWin = 128;
                for (int b = 0; b < kBins; ++b) {
                    const double frac = static_cast<double>(b) / (kBins - 1);
                    const double hz = expMap(frac, 40.0, std::min(16000.0, sr * 0.42));
                    const double w = kTwoPi * hz / sr;
                    const double coeff = 2.0 * std::cos(w);
                    double s1 = 0.0, s2 = 0.0;
                    for (int n = 0; n < kWin; ++n) {
                        const float x = m_ring[static_cast<size_t>((m_write - kWin + n + rLen) % rLen)];
                        const double s0 = (x / 5.0) + coeff * s1 - s2;
                        s2 = s1;
                        s1 = s0;
                    }
                    const double mag = std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2)) / (kWin * 0.5);
                    const double db = 20.0 * std::log10(std::max(1e-5, mag));
                    const double norm = clampVal((db - floorDb) / (0.0 - floorDb), 0.0, 1.0);
                    m_smooth[static_cast<size_t>(b)] = std::max(norm, m_smooth[static_cast<size_t>(b)] * decay);
                    m_trace[static_cast<size_t>(b)].store(static_cast<float>(m_smooth[static_cast<size_t>(b)]),
                                                          std::memory_order_relaxed);
                }
            }
        }

        m_leds[QStringLiteral("signal")] = clampVal(peak / 5.0, 0.0, 1.0);
    }

    int copyDisplayTrace(float *outBuf, int maxSamples) const override {
        const int n = std::min(kBins, maxSamples);
        for (int i = 0; i < n; ++i)
            outBuf[i] = m_trace[static_cast<size_t>(i)].load(std::memory_order_relaxed);
        return n;
    }

    void reset() override {
        resetBaseBuffers();
        std::fill(m_ring.begin(), m_ring.end(), 0.0f);
        m_smooth.fill(0.0);
        for (auto &v : m_trace)
            v.store(0.0f, std::memory_order_relaxed);
    }

private:
    Kind m_kind;
    std::vector<float> m_ring;
    std::array<double, kBins> m_smooth{};
    std::array<std::atomic<float>, kBins> m_trace{};
    int m_write = 0;
};

// ---------------------------------------------------------------------------
// PITCH TRACK - Real-Time Audio-to-1V/Oct Pitch & Gate Tracker
// ---------------------------------------------------------------------------
class PitchTrackModule : public CoreModuleBase {
public:
    PitchTrackModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("pitch-track"), ui, false, sr, bs),
          m_pitchSlew(sr, 15.0) {}

    void process() override {
        const double minLevel = expMap(clampVal(param(QStringLiteral("level")), 0.0, 1.0), 0.02, 1.5);
        const double smoothMs = clampVal(param(QStringLiteral("smooth")), 0.0, 250.0);
        const bool lowRange = param(QStringLiteral("range")) >= 0.5;
        m_pitchSlew.setTimeMs(std::max(0.5, smoothMs));

        const float *audio = m_inputs[QStringLiteral("audio")].data();
        float *pitchOut = m_outputs[QStringLiteral("pitch")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();

        const double sr = static_cast<double>(m_sampleRate);
        const double minHz = lowRange ? 32.0 : 65.0;
        const double maxHz = lowRange ? 600.0 : 2100.0;
        const double envAtk = 1.0 - std::exp(-1.0 / (0.005 * sr));
        const double envRel = 1.0 - std::exp(-1.0 / (0.040 * sr));

        for (int i = 0; i < m_blockSize; ++i) {
            const double x = finiteOr(audio[i]);
            const double ax = std::abs(x);
            m_env += (ax - m_env) * (ax > m_env ? envAtk : envRel);
            const bool active = m_env >= minLevel;

            ++m_samplesSinceCross;
            if (m_prevSample <= 0.0 && x > 0.0 && m_samplesSinceCross > 4) {
                const double estHz = sr / static_cast<double>(m_samplesSinceCross);
                if (estHz >= minHz && estHz <= maxHz && active) {
                    // 0V = C4 (261.6256 Hz) matching eurorack-js MIDI-CV convention
                    m_targetVOct = clampVal(std::log2(estHz / 261.625565), -2.66666667, 3.0);
                    m_locked = true;
                }
                m_samplesSinceCross = 0;
            }
            m_prevSample = x;
            if (!active)
                m_locked = false;

            const double smoothed = smoothMs > 0.5 ? m_pitchSlew.process(m_targetVOct) : m_targetVOct;
            pitchOut[i] = static_cast<float>(smoothed);
            gateOut[i] = active ? 10.0f : 0.0f;
        }

        m_leds[QStringLiteral("signal")] = clampVal(m_env / 3.0, 0.0, 1.0);
        m_leds[QStringLiteral("lock")] = m_locked ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_env = 0.0;
        m_prevSample = 0.0;
        m_samplesSinceCross = 0;
        m_targetVOct = 0.0;
        m_locked = false;
        m_pitchSlew.reset(0.0);
    }

private:
    SlewFilter m_pitchSlew;
    double m_env = 0.0;
    double m_prevSample = 0.0;
    int m_samplesSinceCross = 0;
    double m_targetVOct = 0.0;
    bool m_locked = false;
};

// ---------------------------------------------------------------------------
// JOY - 2D X/Y Vector Joystick + 4-Quadrant Outputs & Motion Recorder
// ---------------------------------------------------------------------------
class JoystickModule : public CoreModuleBase {
public:
    static constexpr int kMaxFrames = 1024;

    JoystickModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("joystick"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))) {}

    void process() override {
        const double xKnob = clampVal(param(QStringLiteral("x")), -1.0, 1.0);
        const double yKnob = clampVal(param(QStringLiteral("y")), -1.0, 1.0);
        const bool unipolar = param(QStringLiteral("range")) >= 0.5;
        const double cv1Amt = clampVal(param(QStringLiteral("cv1Amt")), 0.0, 1.0);
        const double cv2Amt = clampVal(param(QStringLiteral("cv2Amt")), 0.0, 1.0);
        const bool gateBtn = param(QStringLiteral("gateButton")) >= 0.5;
        const bool rec = param(QStringLiteral("record")) >= 0.5;
        const bool play = param(QStringLiteral("play")) >= 0.5;

        const float *cv1 = m_inputs[QStringLiteral("cv1")].data();
        const float *cv2 = m_inputs[QStringLiteral("cv2")].data();
        const float *trigIn = m_inputs[QStringLiteral("trigger")].data();
        const float *rstIn = m_inputs[QStringLiteral("reset")].data();

        float *outX = m_outputs[QStringLiteral("x")].data();
        float *outY = m_outputs[QStringLiteral("y")].data();
        float *outA = m_outputs[QStringLiteral("a")].data();
        float *outB = m_outputs[QStringLiteral("b")].data();
        float *outC = m_outputs[QStringLiteral("c")].data();
        float *outD = m_outputs[QStringLiteral("d")].data();
        float *outGate = m_outputs[QStringLiteral("gate")].data();
        float *outTrig = m_outputs[QStringLiteral("trig")].data();

        if (rec && !m_lastRec) {
            m_recLen = 0;
            m_playIdx = 0;
        }
        m_lastRec = rec;

        if (rec && m_recLen < kMaxFrames) {
            m_recX[static_cast<size_t>(m_recLen)] = static_cast<float>(xKnob);
            m_recY[static_cast<size_t>(m_recLen)] = static_cast<float>(yKnob);
            ++m_recLen;
        }

        double baseX = xKnob;
        double baseY = yKnob;
        if (!rec && play && m_recLen > 1) {
            baseX = m_recX[static_cast<size_t>(m_playIdx % m_recLen)];
            baseY = m_recY[static_cast<size_t>(m_playIdx % m_recLen)];
            m_playIdx = (m_playIdx + 1) % m_recLen;
        }

        const bool moved = (std::abs(baseX - m_prevX) + std::abs(baseY - m_prevY)) > 0.02;
        m_prevX = baseX;
        m_prevY = baseY;
        if (moved && param(QStringLiteral("sense")) >= 0.5)
            m_trigLeft = m_pulseWidth;

        double lastX = 0.0, lastY = 0.0;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rstIn[i]) && rstIn[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_playIdx = 0;
            m_lastReset = rHigh;

            const bool tHigh = std::isfinite(trigIn[i]) && trigIn[i] >= 1.0f;
            if (tHigh && !m_lastTrig)
                m_trigLeft = m_pulseWidth;
            m_lastTrig = tHigh;

            const double x = clampVal(baseX + (finiteOr(cv1[i]) / 5.0) * cv1Amt, -1.0, 1.0);
            const double y = clampVal(baseY + (finiteOr(cv2[i]) / 5.0) * cv2Amt, -1.0, 1.0);
            lastX = x;
            lastY = y;

            outX[i] = static_cast<float>(unipolar ? ((x + 1.0) * 5.0) : (x * 5.0));
            outY[i] = static_cast<float>(unipolar ? ((y + 1.0) * 5.0) : (y * 5.0));
            // 4 bilinear corner vector outputs (A=NW, B=NE, C=SW, D=SE) in 0..10V
            const double nx = (x + 1.0) * 0.5;
            const double ny = (y + 1.0) * 0.5;
            outA[i] = static_cast<float>((1.0 - nx) * ny * 10.0);
            outB[i] = static_cast<float>(nx * ny * 10.0);
            outC[i] = static_cast<float>((1.0 - nx) * (1.0 - ny) * 10.0);
            outD[i] = static_cast<float>(nx * (1.0 - ny) * 10.0);
            outGate[i] = gateBtn ? 10.0f : 0.0f;
            outTrig[i] = m_trigLeft > 0 ? 10.0f : 0.0f;
            if (m_trigLeft > 0)
                --m_trigLeft;
        }

        m_leds[QStringLiteral("xPositive")] = std::max(0.0, lastX);
        m_leds[QStringLiteral("xNegative")] = std::max(0.0, -lastX);
        m_leds[QStringLiteral("yPositive")] = std::max(0.0, lastY);
        m_leds[QStringLiteral("yNegative")] = std::max(0.0, -lastY);
        m_leds[QStringLiteral("a")] = clampVal(outA[0] / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("b")] = clampVal(outB[0] / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("c")] = clampVal(outC[0] / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("d")] = clampVal(outD[0] / 10.0, 0.0, 1.0);
        m_leds[QStringLiteral("gate")] = gateBtn ? 1.0 : 0.0;
        m_leds[QStringLiteral("record")] = rec ? 1.0 : 0.0;
        m_leds[QStringLiteral("play")] = play ? 1.0 : 0.0;
        m_leds[QStringLiteral("trigger")] = m_trigLeft > 0 ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_playIdx = 0;
        m_trigLeft = 0;
        m_lastReset = false;
        m_lastTrig = false;
    }

private:
    int m_pulseWidth;
    std::array<float, kMaxFrames> m_recX{};
    std::array<float, kMaxFrames> m_recY{};
    int m_recLen = 0;
    int m_playIdx = 0;
    int m_trigLeft = 0;
    double m_prevX = 0.0;
    double m_prevY = 0.0;
    bool m_lastRec = false;
    bool m_lastReset = false;
    bool m_lastTrig = false;
};

// ---------------------------------------------------------------------------
// CV REC - Dual-Channel CV + Gate Automation Recorder
// ---------------------------------------------------------------------------
class CvRecModule : public CoreModuleBase {
public:
    static constexpr int kMaxFrames = 4096;

    CvRecModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("cv-rec"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))),
          m_slew1(sr, 6.0),
          m_slew2(sr, 6.0) {}

    void process() override {
        const bool clocked = param(QStringLiteral("mode")) >= 0.5;
        const bool smooth = param(QStringLiteral("shape")) >= 0.5;
        const bool oneShot = param(QStringLiteral("playMode")) >= 0.5;
        const bool recBtn = param(QStringLiteral("record")) >= 0.5;
        const bool playBtn = param(QStringLiteral("play")) >= 0.5;
        const bool rewBtn = param(QStringLiteral("resetAction")) >= 0.5;
        const bool clrBtn = param(QStringLiteral("clear")) >= 0.5;

        if (clrBtn && !m_lastClr) {
            m_len = 0;
            m_pos = 0;
            m_recording = false;
            m_playing = false;
        }
        m_lastClr = clrBtn;

        if (rewBtn && !m_lastRew)
            m_pos = 0;
        m_lastRew = rewBtn;

        if (recBtn && !m_lastRecBtn)
            toggleRecord();
        m_lastRecBtn = recBtn;

        if (playBtn && !m_lastPlayBtn) {
            m_recording = false;
            m_playing = !m_playing && m_len > 0;
        }
        m_lastPlayBtn = playBtn;

        const float *cv1In = m_inputs[QStringLiteral("cv1In")].data();
        const float *g1In = m_inputs[QStringLiteral("gate1In")].data();
        const float *cv2In = m_inputs[QStringLiteral("cv2In")].data();
        const float *g2In = m_inputs[QStringLiteral("gate2In")].data();
        const float *clk = m_inputs[QStringLiteral("clock")].data();
        const float *recTrig = m_inputs[QStringLiteral("recordTrig")].data();
        const float *rst = m_inputs[QStringLiteral("reset")].data();

        float *cv1Out = m_outputs[QStringLiteral("cv1Out")].data();
        float *g1Out = m_outputs[QStringLiteral("gate1Out")].data();
        float *cv2Out = m_outputs[QStringLiteral("cv2Out")].data();
        float *g2Out = m_outputs[QStringLiteral("gate2Out")].data();
        float *eolOut = m_outputs[QStringLiteral("eol")].data();

        bool clkHit = false;
        for (int i = 0; i < m_blockSize; ++i) {
            const bool rHigh = std::isfinite(rst[i]) && rst[i] >= 1.0f;
            if (rHigh && !m_lastReset)
                m_pos = 0;
            m_lastReset = rHigh;

            const bool rtHigh = std::isfinite(recTrig[i]) && recTrig[i] >= 1.0f;
            if (rtHigh && !m_lastRecTrig)
                toggleRecord();
            m_lastRecTrig = rtHigh;

            const bool cHigh = std::isfinite(clk[i]) && clk[i] >= 1.0f;
            if (cHigh && !m_lastClk)
                clkHit = true;
            m_lastClk = cHigh;
        }

        const bool advance = !clocked || clkHit;
        if (advance) {
            if (m_recording) {
                if (m_len < kMaxFrames) {
                    m_frames[static_cast<size_t>(m_len)] = {
                        static_cast<float>(finiteOr(cv1In[0])),
                        static_cast<float>(finiteOr(g1In[0])),
                        static_cast<float>(finiteOr(cv2In[0])),
                        static_cast<float>(finiteOr(g2In[0]))
                    };
                    ++m_len;
                } else {
                    m_recording = false;
                    m_playing = true;
                    m_pos = 0;
                }
            } else if (m_playing && m_len > 0) {
                ++m_pos;
                if (m_pos >= m_len) {
                    m_eolLeft = m_pulseWidth;
                    if (oneShot) {
                        m_playing = false;
                        m_pos = m_len - 1;
                    } else {
                        m_pos = 0;
                    }
                }
            }
        }

        for (int i = 0; i < m_blockSize; ++i) {
            double c1 = finiteOr(cv1In[i]);
            double g1 = finiteOr(g1In[i]);
            double c2 = finiteOr(cv2In[i]);
            double g2 = finiteOr(g2In[i]);
            if (!m_recording && m_playing && m_len > 0) {
                const Frame &f = m_frames[static_cast<size_t>(std::min(m_pos, m_len - 1))];
                c1 = smooth ? m_slew1.process(f.c1) : f.c1;
                g1 = f.g1;
                c2 = smooth ? m_slew2.process(f.c2) : f.c2;
                g2 = f.g2;
            }
            cv1Out[i] = static_cast<float>(c1);
            g1Out[i] = static_cast<float>(g1);
            cv2Out[i] = static_cast<float>(c2);
            g2Out[i] = static_cast<float>(g2);
            eolOut[i] = m_eolLeft > 0 ? 10.0f : 0.0f;
            if (m_eolLeft > 0)
                --m_eolLeft;
        }

        m_leds[QStringLiteral("recording")] = m_recording ? 1.0 : 0.0;
        m_leds[QStringLiteral("playing")] = m_playing ? 1.0 : 0.0;
        m_leds[QStringLiteral("memory")] = m_len > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("clock")] = clkHit ? 1.0 : 0.0;
        m_leds[QStringLiteral("eol")] = m_eolLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("gate1")] = g1Out[0] >= 1.0f ? 1.0 : 0.0;
        m_leds[QStringLiteral("gate2")] = g2Out[0] >= 1.0f ? 1.0 : 0.0;
        m_leds[QStringLiteral("phase")] = m_len > 0 ? static_cast<double>(m_pos) / m_len : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_pos = 0;
        m_recording = false;
        m_playing = false;
        m_eolLeft = 0;
    }

private:
    struct Frame {
        float c1 = 0.0f;
        float g1 = 0.0f;
        float c2 = 0.0f;
        float g2 = 0.0f;
    };

    void toggleRecord() {
        m_recording = !m_recording;
        if (m_recording) {
            m_len = 0;
            m_pos = 0;
            m_playing = false;
        } else if (m_len > 0) {
            m_playing = true;
            m_pos = 0;
        }
    }

    int m_pulseWidth;
    SlewFilter m_slew1, m_slew2;
    std::array<Frame, kMaxFrames> m_frames{};
    int m_len = 0;
    int m_pos = 0;
    int m_eolLeft = 0;
    bool m_recording = false;
    bool m_playing = false;
    bool m_lastRecBtn = false;
    bool m_lastPlayBtn = false;
    bool m_lastRew = false;
    bool m_lastClr = false;
    bool m_lastReset = false;
    bool m_lastRecTrig = false;
    bool m_lastClk = false;
};

// ---------------------------------------------------------------------------
// REC - Studio 24-Bit Stereo WAV Recorder (Lock-Free Ring -> libsndfile)
// ---------------------------------------------------------------------------
class RecModule : public CoreModuleBase {
public:
    static constexpr uint32_t kRingFrames = 262144; // ~5.46s at 48 kHz, ~2.73s at 96 kHz
    static constexpr uint32_t kRingMask = kRingFrames - 1;
    static constexpr uint32_t kEndQueueCap = 64;
    static constexpr uint32_t kEndQueueMask = kEndQueueCap - 1;

    RecModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("rec"), ui, false, sr, bs),
          m_ring(kRingFrames * 2, 0.0f),
          m_recordParam(bindParam(QStringLiteral("record"))),
          m_inL(bindInput(QStringLiteral("L"))),
          m_inR(bindInput(QStringLiteral("R"))),
          m_outL(bindOutput(QStringLiteral("outL"))),
          m_outR(bindOutput(QStringLiteral("outR"))),
          m_recLed(bindLed(QStringLiteral("recording"))) {}

    ~RecModule() override {
        // Only drain if a real recording session already opened a file (never create
        // stray files when temporary inspection engines like inspectAllModules tear down).
        if (m_file) {
            drainRange(m_readPos.load(std::memory_order_relaxed),
                       m_writePos.load(std::memory_order_acquire));
            closeWavFile();
        }
    }

    void onInputConnected(const QString &port) override {
        if (port == QStringLiteral("R"))
            m_rConnected.store(true, std::memory_order_release);
    }

    void onInputDisconnected(const QString &port) override {
        if (port == QStringLiteral("R"))
            m_rConnected.store(false, std::memory_order_release);
    }

    void setStateParam(const QString &id, const QJsonValue &value) override {
        if (id == QStringLiteral("outputPath")) {
            QMutexLocker locker(&m_pathMutex);
            m_customOutputPath = value.toString().trimmed();
            m_customTakeIndex = 0;
        } else if (id == QStringLiteral("record")) {
            const bool want = value.isBool() ? value.toBool() : (value.toDouble() >= 0.5);
            if (!want)
                m_wantRecord.store(false, std::memory_order_release);
        }
    }

    void process() override {
        const bool rec = m_recordParam && (*m_recordParam >= 0.5);
        const bool rConn = m_rConnected.load(std::memory_order_acquire);

        const float *inL = m_inL;
        const float *inR = rConn ? m_inR : m_inL;
        float *outL = m_outL;
        float *outR = m_outR;

        uint32_t w = m_writePos.load(std::memory_order_relaxed);
        const uint32_t r = m_readPos.load(std::memory_order_acquire);

        if (rec) {
            if (!m_lastRec)
                m_openFailed.store(false, std::memory_order_relaxed);
            m_wantRecord.store(true, std::memory_order_release);
            m_lastRec = true;
        }

        uint32_t dropped = 0;
        for (int i = 0; i < m_blockSize; ++i) {
            const float l = inL ? static_cast<float>(finiteOr(inL[i])) : 0.0f;
            const float rSamp = inR ? static_cast<float>(finiteOr(inR[i])) : 0.0f;
            if (outL)
                outL[i] = l;
            if (outR)
                outR[i] = rSamp;
            if (rec) {
                if (static_cast<uint32_t>(w - r) < kRingFrames) {
                    const uint32_t idx = (w & kRingMask) * 2;
                    m_ring[idx] = static_cast<float>(clampVal(l * 0.2, -1.0, 1.0));
                    m_ring[idx + 1] = static_cast<float>(clampVal(rSamp * 0.2, -1.0, 1.0));
                    ++w;
                } else {
                    ++dropped;
                }
            }
        }
        m_writePos.store(w, std::memory_order_release);
        if (dropped > 0)
            m_droppedFrames.fetch_add(dropped, std::memory_order_relaxed);

        if (!rec && m_lastRec) {
            const uint32_t ew = m_endWrite.load(std::memory_order_relaxed);
            const uint32_t er = m_endRead.load(std::memory_order_acquire);
            if (static_cast<uint32_t>(ew - er) < kEndQueueCap) {
                m_endQueue[ew & kEndQueueMask] = w;
                m_endWrite.store(ew + 1, std::memory_order_release);
            }
            m_lastRec = false;
            m_wantRecord.store(false, std::memory_order_release);
        }

        if (m_recLed)
            *m_recLed = (rec && !m_openFailed.load(std::memory_order_relaxed)) ? 1.0 : 0.0;
    }

    // Called from GUI thread timer (or offline render): performs all libsndfile disk I/O off the RT thread.
    void flushBackgroundIo() override {
        uint32_t r = m_readPos.load(std::memory_order_relaxed);

        // 1. Finalize any completed takes cleanly at their exact falling-edge frame boundary.
        uint32_t er = m_endRead.load(std::memory_order_relaxed);
        const uint32_t ew = m_endWrite.load(std::memory_order_acquire);
        while (er != ew) {
            const uint32_t endPos = m_endQueue[er & kEndQueueMask];
            if (r != endPos && !m_file && !m_openFailed.load(std::memory_order_relaxed))
                openWavFile();
            if (r != endPos) {
                if (m_file)
                    drainRange(r, endPos);
                r = endPos;
                m_readPos.store(r, std::memory_order_release);
            }
            closeWavFile();
            ++er;
        }
        m_endRead.store(er, std::memory_order_release);

        // 2. Stream frames for the active take (or close if stopped while audio is paused).
        const uint32_t w = m_writePos.load(std::memory_order_acquire);
        const bool want = m_wantRecord.load(std::memory_order_acquire);
        const bool failed = m_openFailed.load(std::memory_order_relaxed);

        if (want && !m_file && !failed)
            openWavFile();

        if (r != w) {
            if (m_file) {
                const uint32_t written = drainRange(r, w);
                m_framesSinceSync += written;
            }
            // Advance read cursor even if file failed to open (or stale unowned frames remain)
            // so the ring buffer never stalls permanently or leaks prior take audio.
            if (m_file || failed || !want) {
                r = w;
                m_readPos.store(r, std::memory_order_release);
            }
        }

        if (!want && m_file) {
            closeWavFile();
        } else if (m_file && m_framesSinceSync >= static_cast<uint64_t>(std::max(1, m_sampleRate))) {
            sf_write_sync(m_file);
            m_framesSinceSync = 0;
        }
    }

    void reset() override {
        resetBaseBuffers();
        closeWavFile();
        const uint32_t w = m_writePos.load(std::memory_order_acquire);
        m_readPos.store(w, std::memory_order_release);
        const uint32_t ew = m_endWrite.load(std::memory_order_acquire);
        m_endRead.store(ew, std::memory_order_release);
        m_wantRecord.store(false, std::memory_order_release);
        m_openFailed.store(false, std::memory_order_relaxed);
        m_droppedFrames.store(0, std::memory_order_relaxed);
        m_lastRec = false;
        m_framesSinceSync = 0;
    }

private:
    uint32_t drainRange(uint32_t startPos, uint32_t endPos) {
        if (!m_file || startPos == endPos)
            return 0;
        std::array<float, 2048> chunk{};
        uint32_t r = startPos;
        uint32_t total = 0;
        while (r != endPos) {
            const uint32_t n = std::min<uint32_t>(endPos - r, 1024);
            for (uint32_t k = 0; k < n; ++k) {
                const uint32_t idx = ((r + k) & kRingMask) * 2;
                chunk[k * 2] = m_ring[idx];
                chunk[k * 2 + 1] = m_ring[idx + 1];
            }
            const sf_count_t wrote = sf_writef_float(m_file, chunk.data(), static_cast<sf_count_t>(n));
            if (wrote != static_cast<sf_count_t>(n)) {
                qWarning("RecModule: short write (%lld/%u frames): %s",
                         static_cast<long long>(wrote), n, sf_strerror(m_file));
                m_openFailed.store(true, std::memory_order_relaxed);
                closeWavFile();
                return total;
            }
            r += n;
            total += n;
        }
        return total;
    }

    QString resolveNextFilePath() {
        QString custom;
        int takeIdx = 0;
        {
            QMutexLocker locker(&m_pathMutex);
            custom = m_customOutputPath;
            takeIdx = m_customTakeIndex++;
        }

        if (!custom.isEmpty()) {
            const QFileInfo fi(custom);
            QDir().mkpath(fi.absolutePath());
            if (takeIdx == 0)
                return custom;
            const QString suffix = fi.suffix().isEmpty() ? QStringLiteral("wav") : fi.suffix();
            const QString stem = fi.absolutePath() + QLatin1Char('/') + fi.completeBaseName();
            QString candidate = QStringLiteral("%1_%2.%3").arg(stem).arg(takeIdx + 1, 2, 10, QLatin1Char('0')).arg(suffix);
            for (int n = takeIdx + 2; QFileInfo::exists(candidate) && n < 10000; ++n)
                candidate = QStringLiteral("%1_%2.%3").arg(stem).arg(n, 2, 10, QLatin1Char('0')).arg(suffix);
            return candidate;
        }

        QString outDir = qEnvironmentVariable("EURORACK_REC_DIR").trimmed();
        if (outDir.isEmpty()) {
            QString baseDir = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
            if (baseDir.isEmpty())
                baseDir = QDir::homePath();
            outDir = baseDir + QStringLiteral("/Eurorack");
        }
        QDir().mkpath(outDir);
        const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
        QString filePath = QStringLiteral("%1/eurorack-%2.wav").arg(outDir, stamp);
        for (int n = 1; QFileInfo::exists(filePath) && n < 10000; ++n)
            filePath = QStringLiteral("%1/eurorack-%2_%3.wav").arg(outDir, stamp).arg(n, 2, 10, QLatin1Char('0'));
        return filePath;
    }

    void openWavFile() {
        const QString filePath = resolveNextFilePath();

        SF_INFO info{};
        info.samplerate = m_sampleRate;
        info.channels = 2;
        info.format = SF_FORMAT_WAV | SF_FORMAT_PCM_24;
        m_file = sf_open(filePath.toUtf8().constData(), SFM_WRITE, &info);
        if (!m_file) {
            qWarning("RecModule: failed to open '%s' for writing: %s",
                     qPrintable(filePath), sf_strerror(nullptr));
            m_openFailed.store(true, std::memory_order_relaxed);
            return;
        }
        sf_command(m_file, SFC_SET_CLIPPING, nullptr, SF_TRUE);
        m_framesSinceSync = 0;
        m_droppedFrames.store(0, std::memory_order_relaxed);
        m_activeFilePath = filePath;
    }

    void closeWavFile() {
        if (m_file) {
            const uint64_t dropped = m_droppedFrames.exchange(0, std::memory_order_relaxed);
            if (dropped > 0) {
                qWarning("RecModule: '%s' dropped %llu frames due to ring buffer overflow",
                         qPrintable(m_activeFilePath), static_cast<unsigned long long>(dropped));
            }
            sf_close(m_file);
            m_file = nullptr;
            m_framesSinceSync = 0;
            m_activeFilePath.clear();
        }
    }

    std::vector<float> m_ring;
    std::array<uint32_t, kEndQueueCap> m_endQueue{};
    std::atomic<uint32_t> m_writePos{0};
    std::atomic<uint32_t> m_readPos{0};
    std::atomic<uint32_t> m_endWrite{0};
    std::atomic<uint32_t> m_endRead{0};
    std::atomic<bool> m_wantRecord{false};
    std::atomic<bool> m_openFailed{false};
    std::atomic<bool> m_rConnected{false};
    std::atomic<uint64_t> m_droppedFrames{0};

    const double *m_recordParam = nullptr;
    const float *m_inL = nullptr;
    const float *m_inR = nullptr;
    float *m_outL = nullptr;
    float *m_outR = nullptr;
    double *m_recLed = nullptr;
    bool m_lastRec = false;

    QMutex m_pathMutex;
    QString m_customOutputPath;
    int m_customTakeIndex = 0;
    QString m_activeFilePath;
    uint64_t m_framesSinceSync = 0;
    SNDFILE *m_file = nullptr;
};

// ---------------------------------------------------------------------------
// Spacer - Blank Cosmetic Rack Spacer Panel (Dynamic HP 1..84)
// ---------------------------------------------------------------------------
class SpacerModule : public CoreModuleBase {
public:
    SpacerModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("spacer"), ui, false, sr, bs) {}

    void process() override {}
    void reset() override { resetBaseBuffers(); }
};

} // namespace

void appendAnalyzerModules(QList<ModuleDefinition> &out) {
    // DB
    {
        UiContract ui;
        for (int i = 0; i < 12; ++i)
            ui.leds.append(QStringLiteral("L%1").arg(i));
        for (int i = 0; i < 12; ++i)
            ui.leds.append(QStringLiteral("R%1").arg(i));
        ui.leds.append({QStringLiteral("peakL"), QStringLiteral("peakR")});
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                       {QStringLiteral("VU"), QStringLiteral("Peak"), QStringLiteral("Both")}),
            makeSwitch(QStringLiteral("hold"), QStringLiteral("Hold"), 1.0, {0.0, 1.0},
                       {QStringLiteral("Off"), QStringLiteral("On")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("L"), QStringLiteral("L"), SignalType::Audio, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("R"), QStringLiteral("R"), SignalType::Audio, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -10.0, 10.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("db");
        def.name = QStringLiteral("DB");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-one");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<DbModule>(ui, sr, bs); };
        out.append(def);
    }

    // SCOPE
    {
        UiContract ui;
        ui.leds = {QStringLiteral("ch1"), QStringLiteral("ch2")};
        ui.knobs = {
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("trigger"), QStringLiteral("Trig"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("gain1"), QStringLiteral("Gn 1"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("gain2"), QStringLiteral("Gn 2"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("offset1"), QStringLiteral("Off1"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("offset2"), QStringLiteral("Off2"), 0.0, 1.0, 0.5, 0.0, true),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, {0.0, 1.0, 2.0},
                           {QStringLiteral("Y-T"), QStringLiteral("X-Y"), QStringLiteral("Splt")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("in1"), QStringLiteral("1"), SignalType::Any, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("in2"), QStringLiteral("2"), SignalType::Any, true, -10.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out1"), QStringLiteral("1"), SignalType::Any, false, -10.0, 10.0),
            makePort(QStringLiteral("out2"), QStringLiteral("2"), SignalType::Any, false, -10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("scope");
        def.name = QStringLiteral("SCOPE");
        def.hp = 16;
        def.colorToken = QStringLiteral("module-color-four");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<ScopeModule>(ui, sr, bs); };
        out.append(def);
    }

    // SPECTRUM
    {
        UiContract ui;
        ui.leds = {QStringLiteral("signal")};
        ui.knobs = {
            makeKnob(QStringLiteral("floor"), QStringLiteral("Floor"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("decay"), QStringLiteral("Decay"), 0.0, 1.0, 0.5, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("scale"), QStringLiteral("Scale"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Log"), QStringLiteral("Lin")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("Audio"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Thru"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("spectrum");
        def.name = QStringLiteral("SPECTRUM");
        def.hp = 12;
        def.colorToken = QStringLiteral("module-color-two");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) {
            return std::make_unique<AnalyzerDisplayModule>(
                QStringLiteral("spectrum"), AnalyzerDisplayModule::Kind::Spectrum, ui, sr, bs);
        };
        out.append(def);
    }

    // SPECTRO
    {
        UiContract ui;
        ui.leds = {QStringLiteral("signal")};
        ui.knobs = {
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("floor"), QStringLiteral("Floor"), 0.0, 1.0, 0.5, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("freeze"), QStringLiteral("Frz"), 0.0, {0.0, 1.0}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("Audio"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Thru"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("spectrogram");
        def.name = QStringLiteral("SPECTRO");
        def.hp = 14;
        def.colorToken = QStringLiteral("module-color-nine");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) {
            return std::make_unique<AnalyzerDisplayModule>(
                QStringLiteral("spectrogram"), AnalyzerDisplayModule::Kind::Spectrogram, ui, sr, bs);
        };
        out.append(def);
    }

    // PLOT
    {
        UiContract ui;
        ui.leds = {QStringLiteral("signal")};
        ui.knobs = {
            makeKnob(QStringLiteral("time"), QStringLiteral("Time"), 0.0, 1.0, 0.5, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("freeze"), QStringLiteral("Frz"), 0.0, {0.0, 1.0}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("Audio"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("out"), QStringLiteral("Thru"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("plot");
        def.name = QStringLiteral("PLOT");
        def.hp = 12;
        def.colorToken = QStringLiteral("module-color-two");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) {
            return std::make_unique<AnalyzerDisplayModule>(
                QStringLiteral("plot"), AnalyzerDisplayModule::Kind::Plot, ui, sr, bs);
        };
        out.append(def);
    }

    // PITCH TRACK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("signal"), QStringLiteral("lock")};
        ui.knobs = {
            makeKnob(QStringLiteral("level"), QStringLiteral("Lvl"), 0.0, 1.0, 0.5),
            makeKnob(QStringLiteral("smooth"), QStringLiteral("Smth"), 0.0, 250.0, 15.0),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("range"), QStringLiteral("Rng"), 0.0, {0.0, 1.0},
                       {QStringLiteral("FAST"), QStringLiteral("LOW")}),
        };
        ui.inputs = {
            makePort(QStringLiteral("audio"), QStringLiteral("In"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("pitch"), QStringLiteral("Pitch"), SignalType::Cv, false, -8.0 / 3.0, 3.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("pitch-track");
        def.name = QStringLiteral("PITCH TRACK");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-twelve");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<PitchTrackModule>(ui, sr, bs); };
        out.append(def);
    }

    // JOY (joystick)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("xPositive"), QStringLiteral("xNegative"),
                   QStringLiteral("yPositive"), QStringLiteral("yNegative"),
                   QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("d"),
                   QStringLiteral("gate"), QStringLiteral("record"), QStringLiteral("play"), QStringLiteral("trigger")};
        ui.knobs = {
            makeKnob(QStringLiteral("x"), QStringLiteral("X"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("y"), QStringLiteral("Y"), -1.0, 1.0, 0.0, 0.0, true),
            makeKnob(QStringLiteral("cv1Amt"), QStringLiteral("CV1"), 0.0, 1.0, 0.5, 0.0, true),
            makeKnob(QStringLiteral("cv2Amt"), QStringLiteral("CV2"), 0.0, 1.0, 0.5, 0.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("range"), QStringLiteral("Rng"), 0.0, {0.0, 1.0}),
            makeSwitch(QStringLiteral("sense"), QStringLiteral("Move"), 1.0, {0.0, 1.0}),
        };
        ui.buttons = {
            makeModeButton(QStringLiteral("cvMode"), QStringLiteral("CV"), 0.0, {0.0, 1.0, 2.0}),
            makeModeButton(QStringLiteral("loopMode"), QStringLiteral("Loop"), 1.0, {0.0, 1.0, 2.0}),
            makeButton(QStringLiteral("gateButton"), QStringLiteral("Gate"), 0.0, true, true),
            makeButton(QStringLiteral("record"), QStringLiteral("Rec"), 0.0, true, false),
            makeButton(QStringLiteral("play"), QStringLiteral("Play"), 0.0, true, false),
        };
        ui.inputs = {
            makePort(QStringLiteral("cv1"), QStringLiteral("CV1"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("cv2"), QStringLiteral("CV2"), SignalType::Cv, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("trigger"), QStringLiteral("Trig"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("x"), QStringLiteral("X"), SignalType::Cv, false, -5.0, 10.0),
            makePort(QStringLiteral("y"), QStringLiteral("Y"), SignalType::Cv, false, -5.0, 10.0),
            makePort(QStringLiteral("a"), QStringLiteral("A"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("b"), QStringLiteral("B"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("c"), QStringLiteral("C"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("d"), QStringLiteral("D"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("trig"), QStringLiteral("Trig"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("joystick");
        def.name = QStringLiteral("JOY");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-six");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<JoystickModule>(ui, sr, bs); };
        out.append(def);
    }

    // CV REC
    {
        UiContract ui;
        ui.leds = {QStringLiteral("recording"), QStringLiteral("playing"), QStringLiteral("memory"),
                   QStringLiteral("clock"), QStringLiteral("eol"), QStringLiteral("gate1"),
                   QStringLiteral("gate2"), QStringLiteral("phase")};
        ui.switches = {
            makeSwitch(QStringLiteral("mode"), QStringLiteral("Clk"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Free"), QStringLiteral("Clk")}),
            makeSwitch(QStringLiteral("shape"), QStringLiteral("Shp"), 1.0, {0.0, 1.0},
                       {QStringLiteral("Step"), QStringLiteral("Smth")}),
            makeSwitch(QStringLiteral("playMode"), QStringLiteral("Ply"), 0.0, {0.0, 1.0},
                       {QStringLiteral("Loop"), QStringLiteral("One")}),
        };
        ui.buttons = {
            makeButton(QStringLiteral("record"), QStringLiteral("Rec"), 0.0, true, true),
            makeButton(QStringLiteral("play"), QStringLiteral("Play"), 0.0, true, true),
            makeButton(QStringLiteral("resetAction"), QStringLiteral("Rew"), 0.0, true, true),
            makeButton(QStringLiteral("clear"), QStringLiteral("Clr"), 0.0, true, true),
        };
        ui.inputs = {
            makePort(QStringLiteral("cv1In"), QStringLiteral("CV1"), SignalType::Cv, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("gate1In"), QStringLiteral("G1"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("cv2In"), QStringLiteral("CV2"), SignalType::Cv, true, -10.0, 10.0, 0.0),
            makePort(QStringLiteral("gate2In"), QStringLiteral("G2"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("recordTrig"), QStringLiteral("Rec"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, true, 0.0, 10.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("cv1Out"), QStringLiteral("CV1"), SignalType::Cv, false, -10.0, 10.0),
            makePort(QStringLiteral("gate1Out"), QStringLiteral("G1"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("cv2Out"), QStringLiteral("CV2"), SignalType::Cv, false, -10.0, 10.0),
            makePort(QStringLiteral("gate2Out"), QStringLiteral("G2"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("eol"), QStringLiteral("EOL"), SignalType::Trigger, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("cv-rec");
        def.name = QStringLiteral("CV REC");
        def.hp = 10;
        def.colorToken = QStringLiteral("module-color-seven");
        def.category = QStringLiteral("modulation");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<CvRecModule>(ui, sr, bs); };
        out.append(def);
    }

    // REC (libsndfile 24-bit WAV recorder)
    {
        UiContract ui;
        ui.leds = {QStringLiteral("recording")};
        ui.buttons = {
            makeButton(QStringLiteral("record"), QStringLiteral("Rec"), 0.0, false, false),
        };
        ui.inputs = {
            makePort(QStringLiteral("L"), QStringLiteral("L"), SignalType::Audio, true, -5.0, 5.0, 0.0),
            makePort(QStringLiteral("R"), QStringLiteral("R"), SignalType::Audio, true, -5.0, 5.0, 0.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("outL"), QStringLiteral("L"), SignalType::Audio, false, -5.0, 5.0),
            makePort(QStringLiteral("outR"), QStringLiteral("R"), SignalType::Audio, false, -5.0, 5.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("rec");
        def.name = QStringLiteral("REC");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eight");
        def.category = QStringLiteral("utility");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<RecModule>(ui, sr, bs); };
        out.append(def);
    }

    // Spacer (decorative Eurorack blind panel with 6 eurorack-js generative prints)
    {
        UiContract ui;
        ui.knobs = {
            makeKnob(QStringLiteral("hp"), QStringLiteral("HP"), 1.0, 84.0, 4.0, 1.0, true),
        };
        ui.switches = {
            makeSwitch(QStringLiteral("style"), QStringLiteral("Style"), 0.0,
                       {0.0, 1.0, 2.0, 3.0, 4.0, 5.0},
                       {QStringLiteral("Contour"), QStringLiteral("Orbit"), QStringLiteral("Weave"),
                        QStringLiteral("Dunes"), QStringLiteral("Prism"), QStringLiteral("Pulse")}),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("spacer");
        def.name = QStringLiteral("Spacer");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-three");
        def.category = QStringLiteral("other");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<SpacerModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
