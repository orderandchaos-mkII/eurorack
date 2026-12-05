#pragma once

#include "dsp_math.h"

#include <array>
#include <cmath>
#include <vector>

namespace eurorack {

// Reusable zero-delay-feedback 2-pole SVF for tone shaping and sidechain filtering.
struct DrumSvf {
    double ic1 = 0.0;
    double ic2 = 0.0;

    struct Outputs {
        double lp = 0.0;
        double bp = 0.0;
        double hp = 0.0;
    };

    Outputs process(double x, double cutoffHz, double q, double sampleRate) {
        const double fc = clampVal(cutoffHz / sampleRate, 0.0002, 0.45);
        const double g = std::tan(kPi * fc);
        const double k = 1.0 / std::max(0.5, q);
        const double a1 = 1.0 / (1.0 + g * (g + k));
        const double v3 = x - ic2;
        const double v1 = a1 * ic1 + g * a1 * v3;
        const double v2 = ic2 + g * a1 * ic1 + g * g * a1 * v3;
        ic1 = quietVal(2.0 * v1 - ic1);
        ic2 = quietVal(2.0 * v2 - ic2);
        return {v2, v1, x - k * v1 - v2};
    }

    void reset() {
        ic1 = 0.0;
        ic2 = 0.0;
    }
};

inline double smoothWavefold(double x, double amount) {
    if (amount <= 1e-4)
        return x;
    const double drive = 1.0 + amount * 5.0;
    return std::sin(x * drive * kPi * 0.5);
}

inline double drumClean(double x) {
    return std::abs(x) < 1e-14 ? 0.0 : x;
}

inline double drumEnvelope(double level, double rate) {
    return level < 1e-8 ? 0.0 : level * rate;
}

inline double drumReleaseRate(double seconds, double sampleRate) {
    return std::exp(-6.907755278982137 / (sampleRate * std::max(1e-6, seconds)));
}

// 8 ms physical-control slew matching eurorack-js drumControls.
struct DrumSlew {
    double coeff = 0.0;
    double value = 0.0;
    bool initialized = false;

    void setup(double sampleRate, double timeMs = 8.0) {
        coeff = -std::expm1(-1.0 / (sampleRate * (timeMs * 0.001)));
    }

    void reset(double v = 0.0, bool keepInit = false) {
        value = v;
        initialized = keepInit;
    }

    double process(double target) {
        if (!initialized) {
            value = target;
            initialized = true;
            return value;
        }
        value += coeff * (target - value);
        if (std::abs(value - target) <= 1e-7)
            value = target;
        return value;
    }
};

// Exact ZDF SVF bandpass matching eurorack-js drumBandpass (returns damping * band and exposes .high).
struct DrumBandpass {
    double sampleRate = 48000.0;
    double prevHz = -1.0;
    double prevQ = -1.0;
    double g = 0.0;
    double damping = 1.0;
    double coeff = 1.0;
    double bandState = 0.0;
    double lowState = 0.0;
    double high = 0.0;

    void setSampleRate(double sr) {
        sampleRate = sr;
        prevHz = -1.0;
        prevQ = -1.0;
    }

    bool silent() const {
        return bandState == 0.0 && lowState == 0.0;
    }

    void tune(double hz, double resonance) {
        if (hz == prevHz && resonance == prevQ)
            return;
        prevHz = hz;
        prevQ = resonance;
        g = std::tan(kPi * std::min(0.44, std::max(1.0, hz) / sampleRate));
        damping = 1.0 / std::max(0.05, resonance);
        coeff = 1.0 / (1.0 + g * (g + damping));
    }

    double process(double input) {
        const double band = coeff * (bandState + g * (input - lowState));
        const double low = lowState + g * band;
        bandState = drumClean(2.0 * band - bandState);
        lowState = drumClean(2.0 * low - lowState);
        high = input - damping * band - low;
        return damping * band;
    }

    void reset() {
        bandState = 0.0;
        lowState = 0.0;
        high = 0.0;
    }
};

// Studio 4x oversampled ADAA1 algebraic saturator (x / sqrt(1 + x^2)) + 10 Hz DC block.
// Runs unconditional 4x oversampling in native C++ at every host sample rate.
struct DrumOutput {
    double dcRate = 0.0;
    double headroom = 3.8;
    double prevX = 0.0;
    double prevRoot = 1.0;
    double dc = 0.0;
    int flushRemaining = 0;
    Oversampler2x outer;
    Oversampler2x inner;

    void setup(double sr, double head = 3.8) {
        headroom = head;
        dcRate = 1.0 - std::exp((-2.0 * kPi * 10.0) / sr);
        reset();
    }

    bool silent() const {
        return flushRemaining == 0 && dc == 0.0;
    }

    double shape(double x) {
        const double root = std::sqrt(1.0 + x * x);
        const double result = (x + prevX) / (root + prevRoot);
        prevX = x;
        prevRoot = root;
        return result;
    }

    double half(double x) {
        const double even = inner.up(x);
        return inner.down(shape(even), shape(inner.odd));
    }

    double process(double signal, double drive) {
        double shaped = 0.0;
        if (signal != 0.0 || flushRemaining > 0) {
            flushRemaining = (signal != 0.0) ? 96 : (flushRemaining - 1);
            const double even = outer.up(signal * (1.0 + 3.0 * drive));
            shaped = outer.down(half(even), half(outer.odd));
        }
        const double volts = shaped * (headroom / (1.0 + 0.24 * drive));
        dc = drumClean(dc + dcRate * (volts - dc));
        return clampVal(volts - dc, -5.0, 5.0);
    }

    void reset() {
        prevX = 0.0;
        prevRoot = 1.0;
        dc = 0.0;
        flushRemaining = 0;
        outer.reset();
        inner.reset();
    }
};

// 32-tap Blackman-windowed sinc interpolation for anti-aliased upward pitch-shifting in SLICE SAMPLER.
inline double windowedSincRead(const std::vector<float> &buf, int start, int end, double position, double speed) {
    if (start >= end || buf.empty())
        return 0.0;
    const double cutoff = std::min(1.0, 0.92 / std::max(1.0, speed));
    const int radius = 16;
    const int center = static_cast<int>(std::floor(position));
    double sum = 0.0;
    double weightSum = 0.0;
    for (int k = -radius + 1; k <= radius; ++k) {
        const int idx = std::clamp(center + k, start, end - 1);
        const double x = static_cast<double>(center + k) - position;
        const double norm = (x + static_cast<double>(radius)) / static_cast<double>(2 * radius);
        const double win = 0.42 - 0.5 * std::cos(kTwoPi * norm) + 0.08 * std::cos(2.0 * kTwoPi * norm);
        const double arg = kPi * x * cutoff;
        const double sinc = (std::abs(arg) < 1e-9) ? 1.0 : (std::sin(arg) / arg);
        const double w = sinc * win * cutoff;
        sum += static_cast<double>(buf[static_cast<size_t>(idx)]) * w;
        weightSum += w;
    }
    return (weightSum > 1e-9) ? (sum / weightSum) : static_cast<double>(buf[static_cast<size_t>(std::clamp(center, start, end - 1))]);
}

} // namespace eurorack
