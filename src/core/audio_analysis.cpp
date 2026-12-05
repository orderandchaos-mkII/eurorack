#include "audio_analysis.h"
#include "dsp_math.h"

#include <QJsonArray>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <vector>

namespace eurorack {

namespace {

double linearToDb(double v, double floorDb = -144.0) {
    if (!std::isfinite(v) || v <= 1e-8)
        return floorDb;
    return std::max(floorDb, 20.0 * std::log10(v));
}

double energyToLufs(double meanPower) {
    if (!std::isfinite(meanPower) || meanPower <= 1e-14)
        return -144.0;
    return std::max(-144.0, -0.691 + 10.0 * std::log10(meanPower));
}

struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// ITU-R BS.1770-4 K-weighting stage 1 (high shelf +4 dB @ 1681.97 Hz) & stage 2 (HPF @ 38.14 Hz).
Biquad makeKWeightShelf(double sr) {
    const double db = 3.999843853973347;
    const double f0 = 1681.974450955533;
    const double Q = 0.7071752369554196;
    const double K = std::tan(kPi * f0 / sr);
    const double Vh = std::pow(10.0, db / 20.0);
    const double Vb = std::pow(Vh, 0.4996667741545416);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad bq;
    bq.b0 = (Vh + Vb * K / Q + K * K) / a0;
    bq.b1 = 2.0 * (K * K - Vh) / a0;
    bq.b2 = (Vh - Vb * K / Q + K * K) / a0;
    bq.a1 = 2.0 * (K * K - 1.0) / a0;
    bq.a2 = (1.0 - K / Q + K * K) / a0;
    return bq;
}

Biquad makeKWeightHpf(double sr) {
    const double f0 = 38.13547087602444;
    const double Q = 0.5003270373238773;
    const double K = std::tan(kPi * f0 / sr);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad bq;
    bq.b0 = 1.0 / a0;
    bq.b1 = -2.0 / a0;
    bq.b2 = 1.0 / a0;
    bq.a1 = 2.0 * (K * K - 1.0) / a0;
    bq.a2 = (1.0 - K / Q + K * K) / a0;
    return bq;
}

// 2nd-order Butterworth LPF for low-end (<200 Hz) stereo phase correlation check.
Biquad makeLowpass(double sr, double cutoffHz) {
    const double clampedHz = clampVal(cutoffHz, 20.0, sr * 0.45);
    const double K = std::tan(kPi * clampedHz / sr);
    const double Q = 0.7071067811865476;
    const double a0 = 1.0 + K / Q + K * K;
    Biquad bq;
    bq.b0 = (K * K) / a0;
    bq.b1 = 2.0 * bq.b0;
    bq.b2 = bq.b0;
    bq.a1 = 2.0 * (K * K - 1.0) / a0;
    bq.a2 = (1.0 - K / Q + K * K) / a0;
    return bq;
}

// ITU-R BS.1770-4 Annex 2 4x oversampled 48-tap polyphase FIR true-peak detector (4 phases x 12 taps).
struct TruePeak4x {
    static constexpr int kTaps = 12;
    std::array<double, kTaps> hist{};
    int idx = 0;

    static const std::array<std::array<double, kTaps>, 4> &coeffs() {
        static const auto kTable = []() {
            std::array<std::array<double, kTaps>, 4> table{};
            constexpr int kTotal = 4 * kTaps;
            constexpr double kHalf = 0.5 * static_cast<double>(kTotal);
            for (int phase = 0; phase < 4; ++phase) {
                double sum = 0.0;
                for (int t = 0; t < kTaps; ++t) {
                    const int n = t * 4 + phase;
                    const double x = (static_cast<double>(n) - kHalf) * 0.25;
                    const double sinc = (std::abs(x) < 1e-12) ? 1.0 : std::sin(kPi * x) / (kPi * x);
                    const double w = 0.35875
                                     - 0.48829 * std::cos(kTwoPi * n / (kTotal - 1))
                                     + 0.14128 * std::cos(2.0 * kTwoPi * n / (kTotal - 1))
                                     - 0.01168 * std::cos(3.0 * kTwoPi * n / (kTotal - 1));
                    const double c = sinc * w;
                    table[static_cast<size_t>(phase)][static_cast<size_t>(t)] = c;
                    sum += c;
                }
                if (std::abs(sum) > 1e-12) {
                    for (int t = 0; t < kTaps; ++t)
                        table[static_cast<size_t>(phase)][static_cast<size_t>(t)] /= sum;
                }
            }
            return table;
        }();
        return kTable;
    }

    double process(double x) {
        hist[static_cast<size_t>(idx)] = x;
        const auto &tbl = coeffs();
        double peak = std::abs(x);
        for (int p = 0; p < 4; ++p) {
            double acc = 0.0;
            const auto &row = tbl[static_cast<size_t>(p)];
            int h = idx;
            for (int t = 0; t < kTaps; ++t) {
                acc += hist[static_cast<size_t>(h)] * row[static_cast<size_t>(t)];
                h = (h == 0) ? (kTaps - 1) : (h - 1);
            }
            peak = std::max(peak, std::abs(acc));
        }
        idx = (idx + 1) % kTaps;
        return peak;
    }
};

void radix2Fft(std::vector<std::complex<double>> &a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -kTwoPi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            const size_t half = len >> 1;
            for (size_t j = 0; j < half; ++j) {
                const std::complex<double> u = a[i + j];
                const std::complex<double> v = a[i + j + half] * w;
                a[i + j] = u + v;
                a[i + j + half] = u - v;
                w *= wlen;
            }
        }
    }
}

struct ChannelSpectrumSummary {
    double centroidHz = 0.0;
    double rolloff85Hz = 0.0;
    double bandwidthHz = 0.0;
    double dominantFreqHz = 0.0;
    double lowRatio = 0.0;
    double midRatio = 0.0;
    double highRatio = 0.0;
    double subBassRatio = 0.0;
    double bassRatio = 0.0;
    double lowMidRatio = 0.0;
    double highMidRatio = 0.0;
    double airRatio = 0.0;
    double contrastDb = 0.0;
};

ChannelSpectrumSummary summarizePowerSpectrum(const std::vector<double> &power, int segments,
                                              double binHz, int kHalf) {
    ChannelSpectrumSummary out;
    if (segments <= 0)
        return out;

    double totalP = 0.0;
    double weightedHz = 0.0;
    double lowP = 0.0, midP = 0.0, highP = 0.0;
    double subP = 0.0, bassP = 0.0, lowMidP = 0.0, highMidP = 0.0, airP = 0.0;
    double maxBinP = 0.0;
    int maxBin = 0;

    const double invSeg = 1.0 / static_cast<double>(segments);
    for (int k = 1; k <= kHalf; ++k) {
        const double p = power[static_cast<size_t>(k)] * invSeg;
        const double hz = k * binHz;
        totalP += p;
        weightedHz += p * hz;
        if (hz < 80.0) subP += p;
        else if (hz < 250.0) bassP += p;
        else if (hz < 800.0) lowMidP += p;
        else if (hz < 4000.0) highMidP += p;
        else airP += p;

        if (hz < 250.0) lowP += p;
        else if (hz < 4000.0) midP += p;
        else highP += p;

        if (p > maxBinP) {
            maxBinP = p;
            maxBin = k;
        }
    }
    if (totalP <= 1e-18)
        return out;

    out.centroidHz = weightedHz / totalP;
    out.dominantFreqHz = maxBin * binHz;
    out.lowRatio = lowP / totalP;
    out.midRatio = midP / totalP;
    out.highRatio = highP / totalP;
    out.subBassRatio = subP / totalP;
    out.bassRatio = bassP / totalP;
    out.lowMidRatio = lowMidP / totalP;
    out.highMidRatio = highMidP / totalP;
    out.airRatio = airP / totalP;

    double spreadSum = 0.0;
    double cum = 0.0;
    const double target = totalP * 0.85;
    bool gotRolloff = false;
    for (int k = 1; k <= kHalf; ++k) {
        const double p = power[static_cast<size_t>(k)] * invSeg;
        const double diff = (k * binHz) - out.centroidHz;
        spreadSum += p * diff * diff;
        if (!gotRolloff) {
            cum += p;
            if (cum >= target) {
                out.rolloff85Hz = k * binHz;
                gotRolloff = true;
            }
        }
    }
    out.bandwidthHz = std::sqrt(std::max(0.0, spreadSum / totalP));

    // Spectral contrast: mean peak-vs-valley dB across 6 octave sub-bands (100..6400 Hz).
    static constexpr std::array<double, 7> kEdges = {100.0, 200.0, 400.0, 800.0, 1600.0, 3200.0, 6400.0};
    double contrastSum = 0.0;
    int contrastBands = 0;
    std::vector<double> vals;
    for (size_t b = 0; b + 1 < kEdges.size(); ++b) {
        const int lo = std::max(1, static_cast<int>(std::floor(kEdges[b] / binHz)));
        const int hi = std::min(kHalf, static_cast<int>(std::ceil(kEdges[b + 1] / binHz)));
        if (hi - lo < 3)
            continue;
        vals.clear();
        for (int k = lo; k <= hi; ++k)
            vals.push_back(power[static_cast<size_t>(k)] * invSeg);
        std::sort(vals.begin(), vals.end());
        const size_t q = std::max<size_t>(1, vals.size() / 5);
        double valley = 0.0, peak = 0.0;
        for (size_t i = 0; i < q; ++i) {
            valley += vals[i];
            peak += vals[vals.size() - 1 - i];
        }
        valley /= static_cast<double>(q);
        peak /= static_cast<double>(q);
        if (peak > 1e-16) {
            contrastSum += clampVal(10.0 * std::log10((peak + 1e-16) / (valley + 1e-16)), 0.0, 60.0);
            ++contrastBands;
        }
    }
    if (contrastBands > 0)
        out.contrastDb = contrastSum / static_cast<double>(contrastBands);

    return out;
}

void estimateKeyKrumhansl(const std::array<double, 12> &chroma, QString &outKey, double &outConf) {
    // Krumhansl-Schmuckler tonal pitch-class profiles (C = 0 .. B = 11).
    static constexpr std::array<double, 12> kMajor = {
        6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
    static constexpr std::array<double, 12> kMinor = {
        6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};
    static constexpr const char *kNames[12] = {
        "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};

    double meanC = 0.0;
    for (double v : chroma)
        meanC += v;
    meanC /= 12.0;
    double varC = 0.0;
    for (double v : chroma)
        varC += (v - meanC) * (v - meanC);
    if (varC <= 1e-12) {
        outKey.clear();
        outConf = 0.0;
        return;
    }

    auto corrProfile = [&](const std::array<double, 12> &prof, int shift) {
        double meanP = 0.0;
        for (double v : prof)
            meanP += v;
        meanP /= 12.0;
        double num = 0.0, varP = 0.0;
        for (int i = 0; i < 12; ++i) {
            const double dc = chroma[static_cast<size_t>((i + shift) % 12)] - meanC;
            const double dp = prof[static_cast<size_t>(i)] - meanP;
            num += dc * dp;
            varP += dp * dp;
        }
        return (varP > 1e-12) ? (num / std::sqrt(varC * varP)) : -1.0;
    };

    double bestR = -2.0;
    double secondR = -2.0;
    int bestRoot = 0;
    bool bestMinor = false;
    for (int root = 0; root < 12; ++root) {
        for (int m = 0; m < 2; ++m) {
            const double r = corrProfile(m == 0 ? kMajor : kMinor, root);
            if (r > bestR) {
                secondR = bestR;
                bestR = r;
                bestRoot = root;
                bestMinor = (m == 1);
            } else if (r > secondR) {
                secondR = r;
            }
        }
    }
    if (bestR <= 0.1) {
        outKey.clear();
        outConf = 0.0;
        return;
    }
    outKey = QStringLiteral("%1 %2").arg(QLatin1String(kNames[bestRoot]),
                                         bestMinor ? QStringLiteral("minor") : QStringLiteral("major"));
    const double margin = clampVal((bestR - std::max(0.0, secondR)) * 2.5, 0.0, 1.0);
    outConf = clampVal(0.75 * bestR + 0.25 * margin, 0.0, 1.0);
}

double computeBestDiatonicScaleFit(const std::array<double, 12> &chroma) {
    static constexpr int kMajorSteps[7] = {0, 2, 4, 5, 7, 9, 11};
    static constexpr int kMinorSteps[7] = {0, 2, 3, 5, 7, 8, 10};
    double total = 0.0;
    for (double v : chroma)
        total += v;
    if (total <= 1e-12)
        return 0.0;
    double best = 0.0;
    for (int root = 0; root < 12; ++root) {
        double sumMaj = 0.0;
        double sumMin = 0.0;
        for (int s = 0; s < 7; ++s) {
            sumMaj += chroma[static_cast<size_t>((root + kMajorSteps[s]) % 12)];
            sumMin += chroma[static_cast<size_t>((root + kMinorSteps[s]) % 12)];
        }
        best = std::max({best, sumMaj, sumMin});
    }
    return clampVal(best / total, 0.0, 1.0);
}

// Wrap a cents difference into [-50, +50].
double wrapSemitoneCents(double cents) {
    double c = std::fmod(cents + 50.0, 100.0);
    if (c < 0.0)
        c += 100.0;
    return c - 50.0;
}

// Parabolic log-power peak interpolation on a Hann-windowed magnitude spectrum.
// Improves low-frequency pitch/chroma accuracy from ±(binHz/2) to sub-cent precision.
double interpolatedPeakHz(const std::vector<double> &framePower, int k, int kHalf, double binHz) {
    if (k <= 1 || k >= kHalf)
        return static_cast<double>(k) * binHz;
    const double lp = std::log(framePower[static_cast<size_t>(k - 1)] + 1e-20);
    const double lc = std::log(framePower[static_cast<size_t>(k)] + 1e-20);
    const double ln = std::log(framePower[static_cast<size_t>(k + 1)] + 1e-20);
    const double denom = lp - 2.0 * lc + ln;
    const double delta = (std::abs(denom) > 1e-12) ? clampVal(0.5 * (lp - ln) / denom, -0.5, 0.5) : 0.0;
    return (static_cast<double>(k) + delta) * binHz;
}

double round2(double v) { return std::round(v * 100.0) / 100.0; }
double round4(double v) { return std::round(v * 10000.0) / 10000.0; }

} // namespace

QJsonObject AudioAnalysisReport::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("schemaVersion"), schemaVersion);
    obj.insert(QStringLiteral("sampleRate"), sampleRate);
    obj.insert(QStringLiteral("frames"), frames);
    obj.insert(QStringLiteral("durationSeconds"), round2(durationSeconds));
    obj.insert(QStringLiteral("peakL"), round4(peakL));
    obj.insert(QStringLiteral("peakR"), round4(peakR));
    obj.insert(QStringLiteral("peakDbfs"), round2(peakDbfs));
    obj.insert(QStringLiteral("truePeakL"), round4(truePeakL));
    obj.insert(QStringLiteral("truePeakR"), round4(truePeakR));
    obj.insert(QStringLiteral("truePeakDbtp"), round2(truePeakDbtp));
    obj.insert(QStringLiteral("rmsL"), round4(rmsL));
    obj.insert(QStringLiteral("rmsR"), round4(rmsR));
    obj.insert(QStringLiteral("rmsDbfs"), round2(rmsDbfs));
    obj.insert(QStringLiteral("crestFactorDb"), round2(crestFactorDb));
    obj.insert(QStringLiteral("clippedSamples"), clippedSamples);
    obj.insert(QStringLiteral("fullScaleSamplesL"), fullScaleSamplesL);
    obj.insert(QStringLiteral("fullScaleSamplesR"), fullScaleSamplesR);
    obj.insert(QStringLiteral("nonFiniteSamples"), nonFiniteSamples);
    obj.insert(QStringLiteral("clickCount"), clickCount);
    obj.insert(QStringLiteral("silent"), silent);
    obj.insert(QStringLiteral("dcOffsetL"), round4(dcOffsetL));
    obj.insert(QStringLiteral("dcOffsetR"), round4(dcOffsetR));
    obj.insert(QStringLiteral("correlation"), round4(correlation));
    obj.insert(QStringLiteral("lowEndCorrelation"), round4(lowEndCorrelation));
    obj.insert(QStringLiteral("monoSumLossDb"), round2(monoSumLossDb));
    obj.insert(QStringLiteral("stereoWidth"), round4(stereoWidth));
    obj.insert(QStringLiteral("lrBalanceDb"), round2(lrBalanceDb));
    obj.insert(QStringLiteral("midRms"), round4(midRms));
    obj.insert(QStringLiteral("sideRms"), round4(sideRms));
    obj.insert(QStringLiteral("sideToMidRatio"), round4(sideToMidRatio));
    obj.insert(QStringLiteral("integratedLufs"), round2(integratedLufs));
    obj.insert(QStringLiteral("momentaryLufsMax"), round2(momentaryLufsMax));
    obj.insert(QStringLiteral("momentaryLufsLast"), round2(momentaryLufsLast));
    obj.insert(QStringLiteral("shortTermLufsMax"), round2(shortTermLufsMax));
    obj.insert(QStringLiteral("shortTermLufsLast"), round2(shortTermLufsLast));
    obj.insert(QStringLiteral("loudnessRangeLu"), round2(loudnessRangeLu));
    obj.insert(QStringLiteral("spectralCentroidHz"), round2(spectralCentroidHz));
    obj.insert(QStringLiteral("spectralCentroidLHz"), round2(spectralCentroidLHz));
    obj.insert(QStringLiteral("spectralCentroidRHz"), round2(spectralCentroidRHz));
    obj.insert(QStringLiteral("spectralRolloff85Hz"), round2(spectralRolloff85Hz));
    obj.insert(QStringLiteral("spectralRolloff85LHz"), round2(spectralRolloff85LHz));
    obj.insert(QStringLiteral("spectralRolloff85RHz"), round2(spectralRolloff85RHz));
    obj.insert(QStringLiteral("spectralBandwidthHz"), round2(spectralBandwidthHz));
    obj.insert(QStringLiteral("spectralContrastDb"), round2(spectralContrastDb));
    obj.insert(QStringLiteral("dominantFreqHz"), round2(dominantFreqHz));
    obj.insert(QStringLiteral("lowBandRatio"), round4(lowBandRatio));
    obj.insert(QStringLiteral("midBandRatio"), round4(midBandRatio));
    obj.insert(QStringLiteral("highBandRatio"), round4(highBandRatio));
    obj.insert(QStringLiteral("lowBandRatioL"), round4(lowBandRatioL));
    obj.insert(QStringLiteral("midBandRatioL"), round4(midBandRatioL));
    obj.insert(QStringLiteral("highBandRatioL"), round4(highBandRatioL));
    obj.insert(QStringLiteral("lowBandRatioR"), round4(lowBandRatioR));
    obj.insert(QStringLiteral("midBandRatioR"), round4(midBandRatioR));
    obj.insert(QStringLiteral("highBandRatioR"), round4(highBandRatioR));
    obj.insert(QStringLiteral("subBassRatio"), round4(subBassRatio));
    obj.insert(QStringLiteral("bassRatio"), round4(bassRatio));
    obj.insert(QStringLiteral("lowMidRatio"), round4(lowMidRatio));
    obj.insert(QStringLiteral("highMidRatio"), round4(highMidRatio));
    obj.insert(QStringLiteral("airRatio"), round4(airRatio));
    obj.insert(QStringLiteral("spectralFlatness"), round4(spectralFlatness));
    obj.insert(QStringLiteral("spectralFlatnessL"), round4(spectralFlatnessL));
    obj.insert(QStringLiteral("spectralFlatnessR"), round4(spectralFlatnessR));
    obj.insert(QStringLiteral("tonalityScore"), round4(tonalityScore));
    obj.insert(QStringLiteral("rhythmicPulse"), round4(rhythmicPulse));
    obj.insert(QStringLiteral("estimatedBpm"), round2(estimatedBpm));
    obj.insert(QStringLiteral("onsetsPerSec"), round2(onsetsPerSec));
    obj.insert(QStringLiteral("silenceRatio"), round4(silenceRatio));
    obj.insert(QStringLiteral("longestSilenceSec"), round2(longestSilenceSec));
    obj.insert(QStringLiteral("dynamicRangeLu"), round2(dynamicRangeLu));
    obj.insert(QStringLiteral("medianPitchHz"), round2(medianPitchHz));
    obj.insert(QStringLiteral("distinctSemitones"), distinctSemitones);
    obj.insert(QStringLiteral("tuningOffsetCents"), round2(tuningOffsetCents));
    obj.insert(QStringLiteral("intonationErrorCents"), round2(intonationErrorCents));
    obj.insert(QStringLiteral("inTuneRatio"), round4(inTuneRatio));
    obj.insert(QStringLiteral("scaleFitRatio"), round4(scaleFitRatio));
    obj.insert(QStringLiteral("estimatedKey"), estimatedKey);
    obj.insert(QStringLiteral("keyConfidence"), round4(keyConfidence));
    QJsonArray chromaArr;
    for (double c : chromaEnergy)
        chromaArr.append(round4(c));
    obj.insert(QStringLiteral("chromaEnergy"), chromaArr);
    return obj;
}

QVariantMap AudioAnalysisReport::toVariantMap() const {
    return toJson().toVariantMap();
}

AudioAnalysisReport analyzeStereoAudio(const float *left, const float *right,
                                       int frames, int sampleRate) {
    AudioAnalysisReport r;
    r.sampleRate = sampleRate > 0 ? sampleRate : 48000;
    r.frames = std::max(0, frames);
    r.durationSeconds = static_cast<double>(r.frames) / static_cast<double>(r.sampleRate);
    r.chromaEnergy.assign(12, 0.0);
    if (!left || !right || r.frames == 0)
        return r;

    double sumL = 0.0, sumR = 0.0;
    double sumSqL = 0.0, sumSqR = 0.0;
    double sumMidSq = 0.0, sumSideSq = 0.0;
    double sumCross = 0.0;
    double sumLowSqL = 0.0, sumLowSqR = 0.0, sumLowCross = 0.0;
    int finiteFrames = 0;

    Biquad kShelfL = makeKWeightShelf(r.sampleRate);
    Biquad kHpfL = makeKWeightHpf(r.sampleRate);
    Biquad kShelfR = makeKWeightShelf(r.sampleRate);
    Biquad kHpfR = makeKWeightHpf(r.sampleRate);
    Biquad lpSubL = makeLowpass(r.sampleRate, 200.0);
    Biquad lpSubR = makeLowpass(r.sampleRate, 200.0);
    TruePeak4x tpL;
    TruePeak4x tpR;

    // 100 ms sub-blocks for exact EBU R128 gating (400 ms momentary = 4 sub-blocks, 3 s short-term = 30 sub-blocks).
    const int subBlockLen = std::max(1, static_cast<int>(std::llround(0.1 * r.sampleRate)));
    std::vector<double> subKPower;
    subKPower.reserve(static_cast<size_t>(r.frames / subBlockLen + 2));
    double curSubEnergy = 0.0;
    int curSubCount = 0;
    double kEnergySum = 0.0;

    double prevL = 0.0, prevR = 0.0;
    double prevDiffL = 0.0, prevDiffR = 0.0;
    int clickCooldown = 0;

    for (int i = 0; i < r.frames; ++i) {
        const float lf = left[i];
        const float rf = right[i];
        if (!std::isfinite(lf) || !std::isfinite(rf)) {
            ++r.nonFiniteSamples;
            continue;
        }
        ++finiteFrames;
        const double l = static_cast<double>(lf);
        const double rVal = static_cast<double>(rf);
        const double al = std::abs(l);
        const double ar = std::abs(rVal);
        r.peakL = std::max(r.peakL, al);
        r.peakR = std::max(r.peakR, ar);
        if (al >= 0.999)
            ++r.fullScaleSamplesL;
        if (ar >= 0.999)
            ++r.fullScaleSamplesR;
        if (al >= 0.999 || ar >= 0.999)
            ++r.clippedSamples;

        r.truePeakL = std::max(r.truePeakL, tpL.process(l));
        r.truePeakR = std::max(r.truePeakR, tpR.process(rVal));

        // Click / discontinuity detector: large single-sample jump out of a much calmer slope.
        if (finiteFrames > 2) {
            const double dL = std::abs(l - prevL);
            const double dR = std::abs(rVal - prevR);
            const bool jumpL = dL > 0.55 && dL > (prevDiffL * 8.0 + 0.25);
            const bool jumpR = dR > 0.55 && dR > (prevDiffR * 8.0 + 0.25);
            if ((jumpL || jumpR) && clickCooldown <= 0) {
                ++r.clickCount;
                clickCooldown = std::max(1, r.sampleRate / 200); // 5 ms refractory window
            }
            prevDiffL = 0.85 * prevDiffL + 0.15 * dL;
            prevDiffR = 0.85 * prevDiffR + 0.15 * dR;
        }
        if (clickCooldown > 0)
            --clickCooldown;
        prevL = l;
        prevR = rVal;

        sumL += l;
        sumR += rVal;
        sumSqL += l * l;
        sumSqR += rVal * rVal;
        sumCross += l * rVal;

        const double subL = lpSubL.process(l);
        const double subR = lpSubR.process(rVal);
        sumLowSqL += subL * subL;
        sumLowSqR += subR * subR;
        sumLowCross += subL * subR;

        const double mid = 0.5 * (l + rVal);
        const double side = 0.5 * (l - rVal);
        sumMidSq += mid * mid;
        sumSideSq += side * side;

        const double kwL = kHpfL.process(kShelfL.process(l));
        const double kwR = kHpfR.process(kShelfR.process(rVal));
        const double ke = kwL * kwL + kwR * kwR;
        kEnergySum += ke;
        curSubEnergy += ke;
        ++curSubCount;
        if (curSubCount >= subBlockLen) {
            subKPower.push_back(curSubEnergy / static_cast<double>(curSubCount));
            curSubEnergy = 0.0;
            curSubCount = 0;
        }
    }
    // Flush TruePeak4x impulse tail (6 samples of 0) so final-sample transients are captured accurately.
    for (int i = 0; i < 6; ++i) {
        r.truePeakL = std::max(r.truePeakL, tpL.process(0.0));
        r.truePeakR = std::max(r.truePeakR, tpR.process(0.0));
    }

    if (finiteFrames == 0)
        return r;

    const double invN = 1.0 / static_cast<double>(finiteFrames);
    r.dcOffsetL = sumL * invN;
    r.dcOffsetR = sumR * invN;
    r.rmsL = std::sqrt(sumSqL * invN);
    r.rmsR = std::sqrt(sumSqR * invN);
    const double peakMax = std::max(r.peakL, r.peakR);
    const double truePeakMax = std::max(r.truePeakL, r.truePeakR);
    const double rmsStereo = std::sqrt(0.5 * (sumSqL + sumSqR) * invN);

    r.peakDbfs = linearToDb(peakMax);
    r.truePeakDbtp = linearToDb(truePeakMax);
    r.rmsDbfs = linearToDb(rmsStereo);
    r.crestFactorDb = (peakMax > 1e-8 && rmsStereo > 1e-8) ? std::max(0.0, r.peakDbfs - r.rmsDbfs) : 0.0;
    r.silent = peakMax < 1e-4;

    const double denom = std::sqrt(sumSqL * sumSqR);
    r.correlation = denom > 1e-12 ? clampVal(sumCross / denom, -1.0, 1.0) : 1.0;
    const double lowDenom = std::sqrt(sumLowSqL * sumLowSqR);
    r.lowEndCorrelation = lowDenom > 1e-10 ? clampVal(sumLowCross / lowDenom, -1.0, 1.0) : r.correlation;

    r.midRms = std::sqrt(sumMidSq * invN);
    r.sideRms = std::sqrt(sumSideSq * invN);
    r.sideToMidRatio = sumMidSq > 1e-14 ? (sumSideSq / sumMidSq) : (sumSideSq > 1e-14 ? 999.0 : 0.0);
    const double msTotal = sumMidSq + sumSideSq;
    r.stereoWidth = msTotal > 1e-12 ? clampVal(sumSideSq / msTotal, 0.0, 1.0) : 0.0;
    r.monoSumLossDb = (rmsStereo > 1e-8 && r.midRms > 1e-8)
                          ? std::max(0.0, 20.0 * std::log10(rmsStereo / r.midRms))
                          : ((rmsStereo > 1e-8) ? 60.0 : 0.0);
    r.lrBalanceDb = (r.rmsL > 1e-8 && r.rmsR > 1e-8)
                        ? clampVal(20.0 * std::log10(r.rmsR / r.rmsL), -60.0, 60.0)
                        : 0.0;

    // EBU R128 / ITU-R BS.1770-4 gated loudness (M = 400 ms, S = 3.0 s, I = two-stage gated).
    const double ungatedLufs = energyToLufs(kEnergySum * invN);
    r.integratedLufs = ungatedLufs;
    r.momentaryLufsMax = ungatedLufs;
    r.momentaryLufsLast = ungatedLufs;
    r.shortTermLufsMax = ungatedLufs;
    r.shortTermLufsLast = ungatedLufs;

    if (subKPower.size() >= 4) {
        std::vector<double> mPowers;
        mPowers.reserve(subKPower.size() - 3);
        double maxM = -144.0;
        double lastM = -144.0;
        for (size_t i = 0; i + 4 <= subKPower.size(); ++i) {
            const double mp = 0.25 * (subKPower[i] + subKPower[i + 1] + subKPower[i + 2] + subKPower[i + 3]);
            mPowers.push_back(mp);
            const double ml = energyToLufs(mp);
            if (ml > maxM)
                maxM = ml;
            lastM = ml;
        }
        r.momentaryLufsMax = maxM;
        r.momentaryLufsLast = lastM;

        // Absolute gate: -70 LUFS
        const double absThreshPower = std::pow(10.0, (-70.0 + 0.691) / 10.0);
        double absSum = 0.0;
        int absCount = 0;
        for (double mp : mPowers) {
            if (mp > absThreshPower) {
                absSum += mp;
                ++absCount;
            }
        }
        if (absCount > 0) {
            const double relThreshLufs = energyToLufs(absSum / static_cast<double>(absCount)) - 10.0;
            const double relThreshPower = std::pow(10.0, (relThreshLufs + 0.691) / 10.0);
            double relSum = 0.0;
            int relCount = 0;
            for (double mp : mPowers) {
                if (mp > relThreshPower) {
                    relSum += mp;
                    ++relCount;
                }
            }
            if (relCount > 0)
                r.integratedLufs = energyToLufs(relSum / static_cast<double>(relCount));
        } else {
            r.integratedLufs = -144.0;
        }
    }

    if (subKPower.size() >= 30) {
        std::vector<double> stPowers;
        stPowers.reserve(subKPower.size() - 29);
        double winSum = 0.0;
        for (size_t i = 0; i < 30; ++i)
            winSum += subKPower[i];
        double maxS = -144.0;
        double lastS = -144.0;
        for (size_t i = 29; i < subKPower.size(); ++i) {
            if (i > 29)
                winSum += subKPower[i] - subKPower[i - 30];
            const double sp = winSum / 30.0;
            stPowers.push_back(sp);
            const double sl = energyToLufs(sp);
            if (sl > maxS)
                maxS = sl;
            lastS = sl;
        }
        r.shortTermLufsMax = maxS;
        r.shortTermLufsLast = lastS;

        // EBU Tech 3342 LRA (P95 - P10 of short-term blocks above -70 LUFS and -20 LU relative).
        const double absThreshP = std::pow(10.0, (-70.0 + 0.691) / 10.0);
        double stSum = 0.0;
        int stCnt = 0;
        for (double sp : stPowers) {
            if (sp > absThreshP) {
                stSum += sp;
                ++stCnt;
            }
        }
        if (stCnt >= 2) {
            const double relL = energyToLufs(stSum / static_cast<double>(stCnt)) - 20.0;
            const double relP = std::pow(10.0, (relL + 0.691) / 10.0);
            std::vector<double> gatedLufs;
            for (double sp : stPowers) {
                if (sp > relP)
                    gatedLufs.push_back(energyToLufs(sp));
            }
            if (gatedLufs.size() >= 2) {
                std::sort(gatedLufs.begin(), gatedLufs.end());
                const double p10 = gatedLufs[(gatedLufs.size() * 10) / 100];
                const double p95 = gatedLufs[std::min(gatedLufs.size() - 1, (gatedLufs.size() * 95) / 100)];
                r.loudnessRangeLu = std::max(0.0, p95 - p10);
            }
        }
    }

    // Welch-averaged Hann FFT (4096-pt for crisp 11.7 Hz harmonic/tuning resolution, 2048-pt fallback on short buffers).
    const int kFftSize = (r.frames >= 4096) ? 4096 : 2048;
    const int kHalf = kFftSize / 2;
    if (r.frames >= kFftSize) {
        std::vector<double> window(static_cast<size_t>(kFftSize));
        for (int i = 0; i < kFftSize; ++i)
            window[static_cast<size_t>(i)] = 0.5 * (1.0 - std::cos(kTwoPi * i / (kFftSize - 1)));

        const double binHz = static_cast<double>(r.sampleRate) / static_cast<double>(kFftSize);
        const int flatLoBin = std::max(2, static_cast<int>(std::floor(60.0 / binHz)));
        const int flatHiBin = std::min(kHalf, static_cast<int>(std::ceil(12000.0 / binHz)));
        const int pitchLoBin = std::max(2, static_cast<int>(std::floor(50.0 / binHz)));
        const int pitchHiBin = std::min(kHalf, static_cast<int>(std::ceil(4000.0 / binHz)));

        std::vector<double> powerM(static_cast<size_t>(kHalf + 1), 0.0);
        std::vector<double> powerL(static_cast<size_t>(kHalf + 1), 0.0);
        std::vector<double> powerR(static_cast<size_t>(kHalf + 1), 0.0);
        std::vector<double> segPowerAvg(static_cast<size_t>(kHalf + 1), 0.0);
        std::vector<double> prevMag(static_cast<size_t>(kHalf + 1), 0.0);
        std::vector<std::complex<double>> bufM(static_cast<size_t>(kFftSize));
        std::vector<std::complex<double>> bufLR(static_cast<size_t>(kFftSize)); // Pack L in real, R in imag -> 1 FFT for both!

        std::vector<double> frameRms;
        std::vector<double> frameFlux;
        std::vector<double> framePitches;
        std::vector<int> semitoneCounts(128, 0);
        std::array<double, 12> chromaAccum{};
        // Prominent tonal peak (cents, weight) pairs for sub-cent 12-TET tuning & intonation scoring.
        std::vector<std::pair<double, double>> tuningPeaks;
        double tuningCosSum = 0.0;
        double tuningSinSum = 0.0;
        double tuningWeightSum = 0.0;
        double inTuneWeightSum = 0.0;

        double flatSumM = 0.0, flatSumL = 0.0, flatSumR = 0.0;
        double peakRatioSum = 0.0;
        int activeFramesM = 0, activeFramesL = 0, activeFramesR = 0;
        int silentFrames = 0, curSilentRun = 0, maxSilentRun = 0;

        const int hop = kFftSize / 2;
        const double frameRate = static_cast<double>(r.sampleRate) / static_cast<double>(hop);
        int segments = 0;

        for (int start = 0; start + kFftSize <= r.frames; start += hop) {
            double segSqM = 0.0, segSqL = 0.0, segSqR = 0.0;
            for (int i = 0; i < kFftSize; ++i) {
                const double lv = finiteOr(left[start + i]);
                const double rv = finiteOr(right[start + i]);
                const double mv = 0.5 * (lv + rv);
                segSqL += lv * lv;
                segSqR += rv * rv;
                segSqM += mv * mv;
                const double w = window[static_cast<size_t>(i)];
                bufM[static_cast<size_t>(i)] = std::complex<double>(mv * w, 0.0);
                bufLR[static_cast<size_t>(i)] = std::complex<double>(lv * w, rv * w);
            }
            const double invNfft = 1.0 / static_cast<double>(kFftSize);
            const double rmsM = std::sqrt(segSqM * invNfft);
            const double rmsLv = std::sqrt(segSqL * invNfft);
            const double rmsRv = std::sqrt(segSqR * invNfft);
            const double rmsAny = std::max({rmsM, rmsLv, rmsRv});
            frameRms.push_back(rmsAny);

            if (rmsAny < 0.003) {
                ++silentFrames;
                ++curSilentRun;
                maxSilentRun = std::max(maxSilentRun, curSilentRun);
            } else {
                curSilentRun = 0;
            }

            radix2Fft(bufM);
            radix2Fft(bufLR);

            double logM = 0.0, linM = 0.0;
            double logL = 0.0, linL = 0.0;
            double logR = 0.0, linR = 0.0;
            int flatCount = 0;
            double segMaxP = 0.0;
            int segMaxBin = 0;
            double flux = 0.0;

            for (int k = 1; k <= kHalf; ++k) {
                const double pm = std::norm(bufM[static_cast<size_t>(k)]);
                // Unpack two real FFTs from complex FFT of (L + j*R).
                const std::complex<double> zk = bufLR[static_cast<size_t>(k)];
                const std::complex<double> znk = std::conj(bufLR[static_cast<size_t>(kFftSize - k)]);
                const std::complex<double> fkL = 0.5 * (zk + znk);
                const std::complex<double> fkR = std::complex<double>(0.0, -0.5) * (zk - znk);
                const double pl = std::norm(fkL);
                const double pr = std::norm(fkR);

                powerM[static_cast<size_t>(k)] += pm;
                powerL[static_cast<size_t>(k)] += pl;
                powerR[static_cast<size_t>(k)] += pr;
                const double pAvg = 0.5 * (pl + pr);
                segPowerAvg[static_cast<size_t>(k)] = pAvg;

                const double mag = std::sqrt(pAvg);
                if (segments > 0 && mag > prevMag[static_cast<size_t>(k)])
                    flux += (mag - prevMag[static_cast<size_t>(k)]);
                prevMag[static_cast<size_t>(k)] = mag;

                if (k >= flatLoBin && k <= flatHiBin) {
                    logM += std::log(pm + 1e-18);
                    linM += pm;
                    logL += std::log(pl + 1e-18);
                    linL += pl;
                    logR += std::log(pr + 1e-18);
                    linR += pr;
                    ++flatCount;
                }
                if (k >= pitchLoBin && k <= pitchHiBin && pAvg > segMaxP) {
                    segMaxP = pAvg;
                    segMaxBin = k;
                }
            }
            // Accumulate 12-bin chroma and 12-TET tuning deviations from sub-bin interpolated peaks.
            const double segMeanAvg = (flatCount > 0) ? (0.5 * (linL + linR) / static_cast<double>(flatCount)) : 0.0;
            const double tuningFloor = std::max(1e-7, segMeanAvg * 8.0);
            for (int k = std::max(2, pitchLoBin); k < std::min(kHalf, pitchHiBin); ++k) {
                const double pcVal = segPowerAvg[static_cast<size_t>(k)];
                if (pcVal > 1e-8 && pcVal >= segPowerAvg[static_cast<size_t>(k - 1)]
                    && pcVal > segPowerAvg[static_cast<size_t>(k + 1)]) {
                    const double fHz = interpolatedPeakHz(segPowerAvg, k, kHalf, binHz);
                    if (fHz >= 45.0) {
                        const double midi = 69.0 + 12.0 * std::log2(fHz / 440.0);
                        const double nearest = std::round(midi);
                        const int pc = (static_cast<int>(std::llround(nearest)) % 12 + 12) % 12;
                        chromaAccum[static_cast<size_t>(pc)] += pcVal;
                        // Only evaluate tuning on strong tonal peaks >= 110 Hz (where parabolic FFT
                        // interpolation achieves sub-cent resolution free of main-lobe DC bleed).
                        if (fHz >= 110.0 && pcVal >= tuningFloor) {
                            const double cents = (midi - nearest) * 100.0;
                            const double ang = (cents / 100.0) * kTwoPi;
                            tuningCosSum += pcVal * std::cos(ang);
                            tuningSinSum += pcVal * std::sin(ang);
                            tuningWeightSum += pcVal;
                            if (std::abs(cents) <= 20.0)
                                inTuneWeightSum += pcVal;
                            tuningPeaks.emplace_back(cents, pcVal);
                        }
                    }
                }
            }
            frameFlux.push_back(flux);

            if (flatCount > 0) {
                const double invF = 1.0 / static_cast<double>(flatCount);
                if (rmsM > 0.008 && linM > 1e-12) {
                    const double meanP = linM * invF;
                    const double geomP = std::exp(logM * invF);
                    flatSumM += clampVal(geomP / (meanP + 1e-18), 0.0, 1.0);
                    const double prom = segMaxP / (std::max(meanP, 0.5 * (linL + linR) * invF) + 1e-18);
                    peakRatioSum += clampVal(std::log10(1.0 + prom) / 2.2, 0.0, 1.0);
                    ++activeFramesM;
                    if (segMaxBin > 0 && prom > 6.0) {
                        const double fHz = interpolatedPeakHz(segPowerAvg, segMaxBin, kHalf, binHz);
                        framePitches.push_back(fHz);
                        const int midiNote = static_cast<int>(std::llround(69.0 + 12.0 * std::log2(fHz / 440.0)));
                        if (midiNote >= 0 && midiNote < 128)
                            ++semitoneCounts[static_cast<size_t>(midiNote)];
                    }
                }
                if (rmsLv > 0.008 && linL > 1e-12) {
                    flatSumL += clampVal(std::exp(logL * invF) / (linL * invF + 1e-18), 0.0, 1.0);
                    ++activeFramesL;
                }
                if (rmsRv > 0.008 && linR > 1e-12) {
                    flatSumR += clampVal(std::exp(logR * invF) / (linR * invF + 1e-18), 0.0, 1.0);
                    ++activeFramesR;
                }
            }
            ++segments;
        }

        if (segments > 0) {
            r.silenceRatio = static_cast<double>(silentFrames) / static_cast<double>(segments);
            r.longestSilenceSec = static_cast<double>(maxSilentRun) / frameRate;
        }

        if (activeFramesL > 0)
            r.spectralFlatnessL = clampVal(flatSumL / static_cast<double>(activeFramesL), 0.0, 1.0);
        if (activeFramesR > 0)
            r.spectralFlatnessR = clampVal(flatSumR / static_cast<double>(activeFramesR), 0.0, 1.0);
        if (activeFramesM > 0) {
            r.spectralFlatness = clampVal(flatSumM / static_cast<double>(activeFramesM), 0.0, 1.0);
            const double meanProm = peakRatioSum / static_cast<double>(activeFramesM);
            const double antiFlat = clampVal(1.0 - std::sqrt(r.spectralFlatness), 0.0, 1.0);
            r.tonalityScore = clampVal(0.6 * antiFlat + 0.4 * meanProm, 0.0, 1.0);
        }

        // Normalize 12-bin chroma & estimate musical key (Krumhansl-Schmuckler).
        double maxChroma = 0.0;
        for (double c : chromaAccum)
            maxChroma = std::max(maxChroma, c);
        if (maxChroma > 1e-12) {
            for (int i = 0; i < 12; ++i)
                r.chromaEnergy[static_cast<size_t>(i)] = chromaAccum[static_cast<size_t>(i)] / maxChroma;
            r.scaleFitRatio = computeBestDiatonicScaleFit(chromaAccum);
            if (r.tonalityScore >= 0.15)
                estimateKeyKrumhansl(chromaAccum, r.estimatedKey, r.keyConfidence);
        }

        if (tuningWeightSum > 1e-12) {
            const double meanAng = std::atan2(tuningSinSum, tuningCosSum);
            r.tuningOffsetCents = wrapSemitoneCents(meanAng * (100.0 / kTwoPi));
            r.inTuneRatio = clampVal(inTuneWeightSum / tuningWeightSum, 0.0, 1.0);
            double errSum = 0.0;
            for (const auto &tp : tuningPeaks)
                errSum += tp.second * std::abs(wrapSemitoneCents(tp.first - r.tuningOffsetCents));
            r.intonationErrorCents = clampVal(errSum / tuningWeightSum, 0.0, 50.0);
        }

        if (!framePitches.empty()) {
            std::sort(framePitches.begin(), framePitches.end());
            r.medianPitchHz = framePitches[framePitches.size() / 2];
            int distinct = 0;
            const int minHits = std::max(1, static_cast<int>(framePitches.size()) / 40);
            for (int cnt : semitoneCounts) {
                if (cnt >= minHits)
                    ++distinct;
            }
            r.distinctSemitones = distinct;
        }

        // Spectral-flux onset rate (onsetsPerSec).
        if (frameFlux.size() >= 6) {
            double meanFlux = 0.0;
            for (double f : frameFlux)
                meanFlux += f;
            meanFlux /= static_cast<double>(frameFlux.size());
            double varFlux = 0.0;
            for (double f : frameFlux)
                varFlux += (f - meanFlux) * (f - meanFlux);
            const double stdFlux = std::sqrt(varFlux / static_cast<double>(frameFlux.size()));
            const double thresh = meanFlux + 1.15 * stdFlux;
            const int minGap = std::max(2, static_cast<int>(std::llround(0.065 * frameRate)));
            int lastOnset = -minGap;
            int onsetCount = 0;
            for (size_t i = 1; i + 1 < frameFlux.size(); ++i) {
                const int ii = static_cast<int>(i);
                if (frameFlux[i] > thresh && frameFlux[i] > 0.5 && frameFlux[i] >= frameFlux[i - 1]
                    && frameFlux[i] > frameFlux[i + 1] && (ii - lastOnset) >= minGap) {
                    ++onsetCount;
                    lastOnset = ii;
                }
            }
            if (r.durationSeconds > 0.0)
                r.onsetsPerSec = static_cast<double>(onsetCount) / r.durationSeconds;
        }

        // Short-window dynamic range (P90 - P10 of ~400ms RMS in dB), rhythmic pulse & tempo estimate.
        if (frameRms.size() >= 8) {
            const int win400 = std::max(1, static_cast<int>(std::llround(0.4 * frameRate)));
            std::vector<double> stDb;
            for (size_t i = 0; i + static_cast<size_t>(win400) <= frameRms.size();
                 i += static_cast<size_t>(std::max(1, win400 / 2))) {
                double s = 0.0;
                for (int j = 0; j < win400; ++j)
                    s += frameRms[i + static_cast<size_t>(j)] * frameRms[i + static_cast<size_t>(j)];
                const double rmsW = std::sqrt(s / static_cast<double>(win400));
                if (rmsW > 1e-4)
                    stDb.push_back(linearToDb(rmsW));
            }
            if (stDb.size() >= 4) {
                std::sort(stDb.begin(), stDb.end());
                const double p10 = stDb[stDb.size() / 10];
                const double p90 = stDb[(stDb.size() * 9) / 10];
                r.dynamicRangeLu = std::max(0.0, p90 - p10);
                if (subKPower.size() < 30)
                    r.loudnessRangeLu = r.dynamicRangeLu;
            }

            double meanE = 0.0;
            for (double e : frameRms)
                meanE += e;
            meanE /= static_cast<double>(frameRms.size());
            double varE = 0.0;
            std::vector<double> centered(frameRms.size(), 0.0);
            for (size_t i = 0; i < frameRms.size(); ++i) {
                centered[i] = frameRms[i] - meanE;
                varE += centered[i] * centered[i];
            }
            if (varE > 1e-10 && meanE > 1e-4) {
                const double modDepth = clampVal(std::sqrt(varE / static_cast<double>(frameRms.size())) / meanE, 0.0, 1.0);
                const int lagMin = std::max(2, static_cast<int>(std::floor(0.25 * frameRate))); // <= 240 BPM
                const int lagMax = std::min(static_cast<int>(frameRms.size()) / 2,
                                            static_cast<int>(std::ceil(1.25 * frameRate)));    // >= 48 BPM
                double bestAuto = 0.0;
                int bestLag = 0;
                for (int lag = lagMin; lag <= lagMax; ++lag) {
                    double num = 0.0;
                    for (size_t i = 0; i + static_cast<size_t>(lag) < centered.size(); ++i)
                        num += centered[i] * centered[i + static_cast<size_t>(lag)];
                    const double corr = num / varE;
                    if (corr > bestAuto) {
                        bestAuto = corr;
                        bestLag = lag;
                    }
                }
                r.rhythmicPulse = clampVal(0.55 * std::max(0.0, bestAuto) + 0.45 * modDepth, 0.0, 1.0);
                if (bestLag > 0 && bestAuto > 0.12) {
                    double bpm = 60.0 * frameRate / static_cast<double>(bestLag);
                    while (bpm < 65.0)
                        bpm *= 2.0;
                    while (bpm > 185.0)
                        bpm *= 0.5;
                    r.estimatedBpm = bpm;
                }
            }
        }

        if (segments > 0) {
            const ChannelSpectrumSummary sumM = summarizePowerSpectrum(powerM, segments, binHz, kHalf);
            const ChannelSpectrumSummary sumL = summarizePowerSpectrum(powerL, segments, binHz, kHalf);
            const ChannelSpectrumSummary sumR = summarizePowerSpectrum(powerR, segments, binHz, kHalf);
            r.spectralCentroidHz = sumM.centroidHz;
            r.spectralRolloff85Hz = sumM.rolloff85Hz;
            r.spectralBandwidthHz = sumM.bandwidthHz;
            r.spectralContrastDb = sumM.contrastDb;
            r.dominantFreqHz = sumM.dominantFreqHz;
            r.lowBandRatio = sumM.lowRatio;
            r.midBandRatio = sumM.midRatio;
            r.highBandRatio = sumM.highRatio;
            r.subBassRatio = sumM.subBassRatio;
            r.bassRatio = sumM.bassRatio;
            r.lowMidRatio = sumM.lowMidRatio;
            r.highMidRatio = sumM.highMidRatio;
            r.airRatio = sumM.airRatio;

            r.spectralCentroidLHz = sumL.centroidHz;
            r.spectralRolloff85LHz = sumL.rolloff85Hz;
            r.lowBandRatioL = sumL.lowRatio;
            r.midBandRatioL = sumL.midRatio;
            r.highBandRatioL = sumL.highRatio;

            r.spectralCentroidRHz = sumR.centroidHz;
            r.spectralRolloff85RHz = sumR.rolloff85Hz;
            r.lowBandRatioR = sumR.lowRatio;
            r.midBandRatioR = sumR.midRatio;
            r.highBandRatioR = sumR.highRatio;
        }
    }

    return r;
}

} // namespace eurorack
