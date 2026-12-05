#pragma once

#include <QJsonObject>
#include <QString>
#include <QVariantMap>

#include <vector>

namespace eurorack {

struct AudioAnalysisReport {
    int schemaVersion = 2;
    int sampleRate = 48000;
    int frames = 0;
    double durationSeconds = 0.0;

    // Levels & dynamics (sample peak + ITU-R BS.1770-4 4x oversampled true peak)
    double peakL = 0.0;
    double peakR = 0.0;
    double peakDbfs = -144.0;
    double truePeakL = 0.0;
    double truePeakR = 0.0;
    double truePeakDbtp = -144.0;
    double rmsL = 0.0;
    double rmsR = 0.0;
    double rmsDbfs = -144.0;
    double crestFactorDb = 0.0;
    int clippedSamples = 0;
    int fullScaleSamplesL = 0;
    int fullScaleSamplesR = 0;
    int nonFiniteSamples = 0;
    int clickCount = 0; // Abrupt sample-to-sample pop/discontinuity count
    bool silent = true;

    // DC offset
    double dcOffsetL = 0.0;
    double dcOffsetR = 0.0;

    // Stereo, Mid/Side & mono compatibility
    double correlation = 1.0;
    double lowEndCorrelation = 1.0; // Sub/bass phase correlation (< 200 Hz)
    double monoSumLossDb = 0.0;     // dB lost when summing L+R to mono
    double stereoWidth = 0.0;
    double lrBalanceDb = 0.0;
    double midRms = 0.0;
    double sideRms = 0.0;
    double sideToMidRatio = 0.0; // Side-to-mid energy ratio

    // EBU R128 / ITU-R BS.1770-4 K-weighted loudness
    double integratedLufs = -144.0;    // Gated integrated (-70 LUFS abs, -10 LU rel)
    double momentaryLufsMax = -144.0;  // 400 ms sliding window max
    double momentaryLufsLast = -144.0; // 400 ms final window
    double shortTermLufsMax = -144.0;  // 3 s sliding window max
    double shortTermLufsLast = -144.0; // 3 s final window
    double loudnessRangeLu = 0.0;      // EBU R128 LRA (LU)

    // Spectral (Welch-averaged 2048-pt Hann FFT — stereo sum + per-channel L/R)
    double spectralCentroidHz = 0.0;
    double spectralCentroidLHz = 0.0;
    double spectralCentroidRHz = 0.0;
    double spectralRolloff85Hz = 0.0;
    double spectralRolloff85LHz = 0.0;
    double spectralRolloff85RHz = 0.0;
    double spectralBandwidthHz = 0.0; // Weighted spectral spread around centroid
    double spectralContrastDb = 0.0;  // Mean octave-band peak-to-valley contrast (dB)
    double dominantFreqHz = 0.0;
    double lowBandRatio = 0.0;  // < 250 Hz
    double midBandRatio = 0.0;  // 250 Hz .. 4000 Hz
    double highBandRatio = 0.0; // > 4000 Hz
    double lowBandRatioL = 0.0;
    double midBandRatioL = 0.0;
    double highBandRatioL = 0.0;
    double lowBandRatioR = 0.0;
    double midBandRatioR = 0.0;
    double highBandRatioR = 0.0;

    // 5-band mastering tonal balance
    double subBassRatio = 0.0; // < 80 Hz
    double bassRatio = 0.0;    // 80 .. 250 Hz
    double lowMidRatio = 0.0;  // 250 .. 800 Hz
    double highMidRatio = 0.0; // 800 .. 4000 Hz
    double airRatio = 0.0;     // > 4000 Hz

    // Musicality, tonality, rhythm, continuity & key/pitch diagnostics
    double spectralFlatness = 0.0; // 0 = pure tonal harmonics, 1 = white noise
    double spectralFlatnessL = 0.0;
    double spectralFlatnessR = 0.0;
    double tonalityScore = 0.0;       // 0 = pure noise/static, 1 = crisp harmonic music
    double rhythmicPulse = 0.0;       // 0 = beatless/flat smear, 1 = strong periodic groove
    double estimatedBpm = 0.0;        // Dominant pulse tempo (48..240 BPM)
    double onsetsPerSec = 0.0;        // Spectral-flux transient onset rate
    double silenceRatio = 0.0;        // Fraction of frames below silence floor
    double longestSilenceSec = 0.0;   // Longest contiguous silence/dropout gap (s)
    double dynamicRangeLu = 0.0;      // Short-window loudness range (P90 - P10) in LU
    double medianPitchHz = 0.0;       // Median active frame dominant pitch (50..4000 Hz)
    int distinctSemitones = 0;        // Distinct quantized musical semitones heard
    double tuningOffsetCents = 0.0;   // Signed circular-mean offset from A4=440 Hz (-50..+50 cents)
    double intonationErrorCents = 0.0;// Power-weighted spread around tuning center (0..50 cents)
    double inTuneRatio = 0.0;         // Fraction of tonal peak energy within ±20 cents of 12-TET
    double scaleFitRatio = 0.0;       // Fraction of chroma energy inside best diatonic scale
    QString estimatedKey;             // Krumhansl-Schmuckler key estimate (e.g. "D minor")
    double keyConfidence = 0.0;       // Key correlation confidence (0..1)
    std::vector<double> chromaEnergy; // 12 pitch classes C..B normalized to max = 1.0

    QJsonObject toJson() const;
    QVariantMap toVariantMap() const;
};

// Native C++ studio audio measurement (covers ebur128 + RealFFT parity, mastering & musicality).
AudioAnalysisReport analyzeStereoAudio(const float *left, const float *right,
                                       int frames, int sampleRate);

} // namespace eurorack
