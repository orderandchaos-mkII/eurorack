#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace eurorack {

constexpr int kPluginApiVersion = 1;
constexpr int kDefaultBlockSize = 128;
constexpr double kDefaultSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

inline double finiteOr(double v, double fallback = 0.0) {
    return std::isfinite(v) ? v : fallback;
}

inline double clampVal(double v, double lo = 0.0, double hi = 1.0) {
    if (!std::isfinite(v))
        return lo;
    return std::min(hi, std::max(lo, v));
}

inline double expMap(double norm, double minVal, double maxVal) {
    return minVal * std::pow(maxVal / minVal, clampVal(norm));
}

inline double wrapPhase(double phase) {
    if (!std::isfinite(phase))
        return 0.0;
    double wrapped = phase - std::floor(phase);
    return wrapped >= 1.0 ? 0.0 : wrapped;
}

inline double polyBlep(double phase, double phaseIncrement) {
    if (!std::isfinite(phaseIncrement) || phaseIncrement <= 0.0)
        return 0.0;
    if (phase < phaseIncrement) {
        double x = phase / phaseIncrement;
        return x + x - x * x - 1.0;
    }
    if (phase > 1.0 - phaseIncrement) {
        double x = (phase - 1.0) / phaseIncrement;
        return x * x + x + x + 1.0;
    }
    return 0.0;
}

inline double softLimitVoltage(double value, double limit, double kneeRatio = 0.96) {
    if (!std::isfinite(value))
        return 0.0;
    double safeLimit = std::max(0.0, finiteOr(limit));
    if (safeLimit == 0.0)
        return 0.0;
    double ratio = std::min(0.999999, std::max(0.0, finiteOr(kneeRatio, 0.96)));
    double knee = safeLimit * ratio;
    double amount = std::abs(value);
    if (amount <= knee)
        return value;
    double width = safeLimit - knee;
    double limited = knee + width * (1.0 - std::exp(-(amount - knee) / width));
    return (value < 0.0 ? -1.0 : 1.0) * std::min(safeLimit, limited);
}

// Bus audio rail limiter matching eurorack-js: exact linear through ±4.5 V,
// smooth C^2 algebraic shoulder to ±5.0 V.
inline double softLimitBusAudio(double value) {
    if (!std::isfinite(value))
        return 0.0;
    const double mag = std::abs(value);
    if (mag <= 4.5)
        return value;
    const double e = mag - 4.5;
    const double limited = 4.5 + 0.5 * (e / std::hypot(0.5, e));
    return (value < 0.0 ? -1.0 : 1.0) * std::min(5.0, limited);
}

inline double quietVal(double v) {
    return std::abs(v) < 1e-24 ? 0.0 : v;
}

class SlewFilter {
public:
    explicit SlewFilter(double sampleRate = kDefaultSampleRate, double timeMs = 5.0)
        : m_sampleRate(sampleRate) {
        setTimeMs(timeMs);
    }

    void setTimeMs(double ms) {
        m_coeff = 1.0 - std::exp(-1000.0 / (m_sampleRate * std::max(0.1, ms)));
    }

    double process(double input) {
        if (!std::isfinite(input))
            return m_state;
        m_state += m_coeff * (input - m_state);
        if (std::abs(m_state) < 1e-15 && std::abs(input) < 1e-15)
            m_state = 0.0;
        return m_state;
    }

    void reset(double value = 0.0) { m_state = finiteOr(value); }

private:
    double m_sampleRate = kDefaultSampleRate;
    double m_coeff = 1.0;
    double m_state = 0.0;
};

inline double linearInterpolate(double a, double b, double fraction) {
    return a * (1.0 - fraction) + b * fraction;
}

template <typename SampleT>
inline double linearCircularRead(const SampleT *buffer, int size, double position) {
    if (!buffer || size <= 0 || !std::isfinite(position))
        return 0.0;
    const double floored = std::floor(position);
    const double fraction = position - floored;
    int index0 = static_cast<int>(floored);
    if (index0 < -size || index0 >= size)
        index0 %= size;
    if (index0 < 0)
        index0 += size;
    const int index1 = (index0 + 1 == size) ? 0 : (index0 + 1);
    return linearInterpolate(static_cast<double>(buffer[index0]),
                             static_cast<double>(buffer[index1]), fraction);
}

// Deterministic PCG XSH-RR 64/32 PRNG matching eurorack-js/src/js/utils/pcg32.js.
class Pcg32 {
public:
    static constexpr uint64_t kMultiplier = 6364136223846793005ULL;
    static constexpr uint64_t kIncrement = 1442695040888963407ULL;

    explicit Pcg32(int seed = 0) { reseed(seed); }

    void reseed(int seed = 0) {
        const uint64_t s = static_cast<uint64_t>(std::clamp(seed, 0, 65535));
        m_state = 0;
        nextUint32();
        m_state += s;
        nextUint32();
    }

    uint32_t nextUint32() {
        const uint64_t oldState = m_state;
        m_state = oldState * kMultiplier + kIncrement;
        const uint32_t xorshifted = static_cast<uint32_t>(((oldState >> 18u) ^ oldState) >> 27u);
        const uint32_t rot = static_cast<uint32_t>(oldState >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((-rot) & 31u));
    }

    double nextUnit() { return static_cast<double>(nextUint32()) / 4294967296.0; }
    double nextBipolar() { return nextUnit() * 2.0 - 1.0; }

    uint32_t bounded(uint32_t bound) {
        if (bound <= 1)
            return 0;
        const uint32_t threshold = static_cast<uint32_t>(-bound) % bound;
        uint32_t draw = 0;
        do {
            draw = nextUint32();
        } while (draw < threshold);
        return draw % bound;
    }

private:
    uint64_t m_state = 0;
};

// 49-tap Blackman-windowed 2x halfband FIR oversampler matching eurorack-js/src/js/utils/oversampling.js.
class Oversampler2x {
public:
    static constexpr int kLatency = 24;

    Oversampler2x() { reset(); }

    double up(double sample) {
        const int i = m_writeUp;
        m_input[static_cast<size_t>(i + 32)] = m_input[static_cast<size_t>(i)] = sample;
        odd = 2.0 * oddBranch(m_input, i + 32);
        m_writeUp = (i + 1) & 31;
        return m_input[static_cast<size_t>(i + 20)];
    }

    double down(double even, double oddSample) {
        const int i = m_writeDown;
        m_evenHistory[static_cast<size_t>(i)] = even;
        const double value = 0.5 * m_evenHistory[static_cast<size_t>((i - 12) & 31)]
                             + oddBranch(m_oddHistory, i + 31);
        m_oddHistory[static_cast<size_t>(i + 32)] = m_oddHistory[static_cast<size_t>(i)] = oddSample;
        m_writeDown = (i + 1) & 31;
        return value;
    }

    void reset() {
        m_input.fill(0.0);
        m_evenHistory.fill(0.0);
        m_oddHistory.fill(0.0);
        m_writeUp = 0;
        m_writeDown = 0;
        odd = 0.0;
    }

    void copyFrom(const Oversampler2x &other) {
        m_input = other.m_input;
        m_evenHistory = other.m_evenHistory;
        m_oddHistory = other.m_oddHistory;
        m_writeUp = other.m_writeUp;
        m_writeDown = other.m_writeDown;
        odd = other.odd;
    }

    double odd = 0.0;

private:
    static const std::array<double, 12> &halfTaps() {
        static const std::array<double, 12> taps = []() {
            std::array<double, 12> t{};
            double sum = 0.0;
            for (int k = 0; k < 12; ++k) {
                const int i = 2 * k + 1;
                const double offset = static_cast<double>(i - 24);
                const double angle = kTwoPi * static_cast<double>(i) / 48.0;
                const double window = 0.42 - 0.5 * std::cos(angle) + 0.08 * std::cos(2.0 * angle);
                t[static_cast<size_t>(k)] =
                    window * std::sin(kPi * offset * 0.5) / (kPi * offset);
                sum += t[static_cast<size_t>(k)];
            }
            for (double &v : t)
                v *= 0.25 / sum;
            return t;
        }();
        return taps;
    }

    static double oddBranch(const std::array<double, 64> &buf, int cursor) {
        const auto &t = halfTaps();
        double out = 0.0;
        for (int k = 0; k < 12; ++k) {
            const int a = cursor - k;
            const int b = cursor - 23 + k;
            out += t[static_cast<size_t>(k)]
                   * (buf[static_cast<size_t>(a)] + buf[static_cast<size_t>(b)]);
        }
        return out;
    }

    std::array<double, 64> m_input{};
    std::array<double, 32> m_evenHistory{};
    std::array<double, 64> m_oddHistory{};
    int m_writeUp = 0;
    int m_writeDown = 0;
};

} // namespace eurorack
