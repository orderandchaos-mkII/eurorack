#include "audio_analysis.h"
#include "dsp_math.h"

#include <algorithm>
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
    obj.insert(QStringLiteral("rmsL"), round4(rmsL));
    obj.insert(QStringLiteral("rmsR"), round4(rmsR));
    obj.insert(QStringLiteral("rmsDbfs"), round2(rmsDbfs));
    obj.insert(QStringLiteral("crestFactorDb"), round2(crestFactorDb));
    obj.insert(QStringLiteral("clippedSamples"), clippedSamples);
    obj.insert(QStringLiteral("nonFiniteSamples"), nonFiniteSamples);
    obj.insert(QStringLiteral("silent"), silent);
    obj.insert(QStringLiteral("dcOffsetL"), round4(dcOffsetL));
    obj.insert(QStringLiteral("dcOffsetR"), round4(dcOffsetR));
    obj.insert(QStringLiteral("correlation"), round4(correlation));
    obj.insert(QStringLiteral("stereoWidth"), round4(stereoWidth));
    obj.insert(QStringLiteral("lrBalanceDb"), round2(lrBalanceDb));
    obj.insert(QStringLiteral("integratedLufs"), round2(integratedLufs));
    obj.insert(QStringLiteral("spectralCentroidHz"), round2(spectralCentroidHz));
    obj.insert(QStringLiteral("spectralRolloff85Hz"), round2(spectralRolloff85Hz));
    obj.insert(QStringLiteral("dominantFreqHz"), round2(dominantFreqHz));
    obj.insert(QStringLiteral("lowBandRatio"), round4(lowBandRatio));
    obj.insert(QStringLiteral("midBandRatio"), round4(midBandRatio));
    obj.insert(QStringLiteral("highBandRatio"), round4(highBandRatio));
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
    if (!left || !right || r.frames == 0)
        return r;

    double sumL = 0.0, sumR = 0.0;
    double sumSqL = 0.0, sumSqR = 0.0;
    double sumMidSq = 0.0, sumSideSq = 0.0;
    double sumCross = 0.0;
    int finiteFrames = 0;

    Biquad kShelfL = makeKWeightShelf(r.sampleRate);
    Biquad kHpfL = makeKWeightHpf(r.sampleRate);
    Biquad kShelfR = makeKWeightShelf(r.sampleRate);
    Biquad kHpfR = makeKWeightHpf(r.sampleRate);
    double kEnergySum = 0.0;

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
        if (al >= 0.999 || ar >= 0.999)
            ++r.clippedSamples;

        sumL += l;
        sumR += rVal;
        sumSqL += l * l;
        sumSqR += rVal * rVal;
        sumCross += l * rVal;

        const double mid = 0.5 * (l + rVal);
        const double side = 0.5 * (l - rVal);
        sumMidSq += mid * mid;
        sumSideSq += side * side;

        const double kwL = kHpfL.process(kShelfL.process(l));
        const double kwR = kHpfR.process(kShelfR.process(rVal));
        kEnergySum += kwL * kwL + kwR * kwR;
    }

    if (finiteFrames == 0)
        return r;

    const double invN = 1.0 / static_cast<double>(finiteFrames);
    r.dcOffsetL = sumL * invN;
    r.dcOffsetR = sumR * invN;
    r.rmsL = std::sqrt(sumSqL * invN);
    r.rmsR = std::sqrt(sumSqR * invN);
    const double peakMax = std::max(r.peakL, r.peakR);
    const double rmsStereo = std::sqrt(0.5 * (sumSqL + sumSqR) * invN);

    r.peakDbfs = linearToDb(peakMax);
    r.rmsDbfs = linearToDb(rmsStereo);
    r.crestFactorDb = (peakMax > 1e-8 && rmsStereo > 1e-8) ? std::max(0.0, r.peakDbfs - r.rmsDbfs) : 0.0;
    r.silent = peakMax < 1e-4;

    const double denom = std::sqrt(sumSqL * sumSqR);
    r.correlation = denom > 1e-12 ? clampVal(sumCross / denom, -1.0, 1.0) : 1.0;
    const double msTotal = sumMidSq + sumSideSq;
    r.stereoWidth = msTotal > 1e-12 ? clampVal(sumSideSq / msTotal, 0.0, 1.0) : 0.0;
    r.lrBalanceDb = (r.rmsL > 1e-8 && r.rmsR > 1e-8)
                        ? clampVal(20.0 * std::log10(r.rmsR / r.rmsL), -60.0, 60.0)
                        : 0.0;

    const double meanK = kEnergySum * invN;
    r.integratedLufs = meanK > 1e-14 ? std::max(-144.0, -0.691 + 10.0 * std::log10(meanK)) : -144.0;

    // Welch-averaged 2048-point Hann-windowed FFT spectrum of mono mix.
    constexpr int kFftSize = 2048;
    constexpr int kHalf = kFftSize / 2;
    if (r.frames >= kFftSize) {
        std::vector<double> window(kFftSize);
        for (int i = 0; i < kFftSize; ++i)
            window[static_cast<size_t>(i)] = 0.5 * (1.0 - std::cos(kTwoPi * i / (kFftSize - 1)));

        std::vector<double> power(kHalf + 1, 0.0);
        std::vector<std::complex<double>> buf(kFftSize);
        const int hop = kFftSize / 2;
        int segments = 0;
        for (int start = 0; start + kFftSize <= r.frames; start += hop) {
            for (int i = 0; i < kFftSize; ++i) {
                const double mono = 0.5 * (finiteOr(left[start + i]) + finiteOr(right[start + i]));
                buf[static_cast<size_t>(i)] = std::complex<double>(mono * window[static_cast<size_t>(i)], 0.0);
            }
            radix2Fft(buf);
            for (int k = 1; k <= kHalf; ++k)
                power[static_cast<size_t>(k)] += std::norm(buf[static_cast<size_t>(k)]);
            ++segments;
        }

        if (segments > 0) {
            const double binHz = static_cast<double>(r.sampleRate) / static_cast<double>(kFftSize);
            double totalP = 0.0;
            double weightedHz = 0.0;
            double lowP = 0.0, midP = 0.0, highP = 0.0;
            double maxBinP = 0.0;
            int maxBin = 0;
            for (int k = 1; k <= kHalf; ++k) {
                const double p = power[static_cast<size_t>(k)] / static_cast<double>(segments);
                const double hz = k * binHz;
                totalP += p;
                weightedHz += p * hz;
                if (hz < 250.0)
                    lowP += p;
                else if (hz < 4000.0)
                    midP += p;
                else
                    highP += p;
                if (p > maxBinP) {
                    maxBinP = p;
                    maxBin = k;
                }
            }
            if (totalP > 1e-18) {
                r.spectralCentroidHz = weightedHz / totalP;
                r.dominantFreqHz = maxBin * binHz;
                r.lowBandRatio = lowP / totalP;
                r.midBandRatio = midP / totalP;
                r.highBandRatio = highP / totalP;
                double cum = 0.0;
                const double target = totalP * 0.85;
                for (int k = 1; k <= kHalf; ++k) {
                    cum += power[static_cast<size_t>(k)] / static_cast<double>(segments);
                    if (cum >= target) {
                        r.spectralRolloff85Hz = k * binHz;
                        break;
                    }
                }
            }
        }
    }

    return r;
}

} // namespace eurorack
