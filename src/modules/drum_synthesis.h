#pragma once

#include "dsp_math.h"

#include <array>

namespace eurorack {

// Reusable zero-delay-feedback 2-pole SVF for drum tone shaping, snare wires, hats, and claps.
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

// Classic 6-square metallic cymbal/hat oscillator bank (TR-808 inspired inharmonic ratios).
struct MetallicBank {
    static constexpr std::array<double, 6> kBaseFreqs = {205.3, 304.4, 369.6, 522.7, 540.0, 800.0};
    std::array<double, 6> phases{};

    double process(double pitchMult, double sampleRate) {
        double sum = 0.0;
        for (size_t k = 0; k < 6; ++k) {
            const double f = clampVal(kBaseFreqs[k] * pitchMult, 40.0, sampleRate * 0.45);
            phases[k] = wrapPhase(phases[k] + f / sampleRate);
            sum += (phases[k] < 0.5 ? 1.0 : -1.0);
        }
        return sum / 6.0;
    }

    void reset() { phases.fill(0.0); }
};

// Smooth sinusoidal West-Coast wavefolder (clean harmonic fold without harsh aliasing spikes).
inline double smoothWavefold(double x, double amount) {
    if (amount <= 1e-4)
        return x;
    const double drive = 1.0 + amount * 5.0;
    return std::sin(x * drive * kPi * 0.5);
}

} // namespace eurorack
