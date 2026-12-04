#pragma once

#include <QJsonObject>
#include <QVariantMap>

#include <vector>

namespace eurorack {

struct AudioAnalysisReport {
    int schemaVersion = 1;
    int sampleRate = 48000;
    int frames = 0;
    double durationSeconds = 0.0;

    // Levels & dynamics
    double peakL = 0.0;
    double peakR = 0.0;
    double peakDbfs = -144.0;
    double rmsL = 0.0;
    double rmsR = 0.0;
    double rmsDbfs = -144.0;
    double crestFactorDb = 0.0;
    int clippedSamples = 0;
    int nonFiniteSamples = 0;
    bool silent = true;

    // DC offset
    double dcOffsetL = 0.0;
    double dcOffsetR = 0.0;

    // Stereo
    double correlation = 1.0;
    double stereoWidth = 0.0;
    double lrBalanceDb = 0.0;

    // Loudness (ITU-R BS.1770 K-weighted integrated loudness estimate)
    double integratedLufs = -144.0;

    // Spectral (Welch-averaged 2048-pt Hann FFT)
    double spectralCentroidHz = 0.0;
    double spectralRolloff85Hz = 0.0;
    double dominantFreqHz = 0.0;
    double lowBandRatio = 0.0;  // < 250 Hz
    double midBandRatio = 0.0;  // 250 Hz .. 4000 Hz
    double highBandRatio = 0.0; // > 4000 Hz

    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
};

// Native C++ studio audio measurement (replaces browser Rust/WASM analyzer with zero overhead).
AudioAnalysisReport analyzeStereoAudio(const float *left, const float *right,
                                       int frames, int sampleRate);

} // namespace eurorack
