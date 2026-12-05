#pragma once

#include "pluginregistry.h"

#include <QHash>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <vector>

namespace eurorack {

constexpr int kBlockSize = kDefaultBlockSize;

struct ModulePlacement {
    QString id;
    QString type;
    int row = 1;
    int index = 0;
    QHash<QString, double> params;
    QHash<QString, QJsonValue> stateParams;
};

struct CableConnection {
    QString fromModule;
    QString fromPort;
    QString toModule;
    QString toPort;
};

struct MidiMapping {
    QString moduleId;
    QString paramId;
};

struct RackTopology {
    QList<ModulePlacement> modules;
    QList<CableConnection> cables;
    QHash<QString, MidiMapping> midiMappings; // Key: "ch:cc"
};

struct TelemetrySnapshot {
    QHash<QString, QHash<QString, double>> leds;
    double masterPeakL = 0.0;
    double masterPeakR = 0.0;
    std::array<float, 128> masterWave{};
};

struct SocketProbeReading {
    bool valid = false;
    int samples = 0;
    double currentV = 0.0;
    double minV = 0.0;
    double maxV = 0.0;
    double rmsV = 0.0;
    double dcOffsetV = 0.0;
    int nonFiniteCount = 0;
    int clippedSamples = 0;
    int overrunSamples = 0;
    double limitMinV = -5.0;
    double limitMaxV = 5.0;
    double headroomDb = 144.0;
    bool isAudio = false;
    bool clipped = false;
    QString signalType;
    QString clipReason;
};

// Studio-grade real-time rack signal processor backed by a PluginRegistry.
// - Zero locks and zero allocations during continuous playback, knob dragging, MIDI,
//   and 30 fps telemetry snapshots.
// - Pre-compiled flat execution steps & route tables (no QHash lookups in processBlock).
// - Lock-free SPSC parameter queue (GUI -> RT audio thread).
// - Double-precision stereo master bus with per-sample OUT volume ramping and
//   transparent soft-knee headroom protection.
class RackEngine {
public:
    explicit RackEngine(PluginRegistry *registry, MidiService *midi = nullptr,
                        int sampleRate = static_cast<int>(kDefaultSampleRate),
                        int blockSize = kBlockSize);

    bool applyTopology(const RackTopology &topology, QString *error = nullptr,
                       bool forceRecreate = false);
    bool setSampleRate(int sampleRate, const RackTopology &topology, QString *error = nullptr);
    void setParam(const QString &moduleId, const QString &paramId, double value);
    bool setStateParam(const QString &moduleId, const QString &paramId, const QJsonValue &value);
    bool setGateVelocity(const QString &moduleId, int track, int step, double velocity);
    void resetAll();

    // Renders `frameCount` interleaved stereo float samples (L, R) in [-1, 1].
    // Real-time safe: never blocks on GUI parameter edits or telemetry reads.
    void renderInterleaved(float *outStereo, int frameCount);

    TelemetrySnapshot telemetry() const;
    QVariantMap moduleTraces() const;
    void flushBackgroundIo();
    int sampleRate() const { return m_sampleRate; }
    int blockSize() const { return m_blockSize; }
    QStringList processOrder() const;

    // Lock-free hovered-socket voltage probe (GUI selects jack, audio publishes stats).
    void setHoverProbe(const QString &moduleId, const QString &portId, bool isOutput);
    void clearHoverProbe();
    SocketProbeReading hoverProbeReading() const;

    // Lock-free stereo master output capture for live native C++ Audio Analysis & MCP.
    bool startCapture(int targetFrames);
    void cancelCapture();
    bool isCaptureActive() const;
    bool isCaptureReady() const;
    double captureProgress() const;
    bool takeCapture(std::vector<float> &outL, std::vector<float> &outR);

    // Offline multi-window deep module signal & stereo playthrough inspector (never touches live RT engine).
    static QJsonObject inspectAllModules(PluginRegistry *registry, MidiService *midi,
                                         const RackTopology &topology, int sampleRate,
                                         double durationSeconds = 12.0, int windowCount = 3);

private:
    struct Route {
        QString fromModule;
        QString fromPort;
        QString toModule;
        QString toPort;
        const float *source = nullptr;
        float *destination = nullptr;
        std::vector<float> feedbackDelay;
        bool isFeedback = false;
    };

    struct FlatRoute {
        const float *src = nullptr;
        float *dst = nullptr;
    };

    struct Step {
        DspModule *mod = nullptr;
        int routeStart = 0;
        int routeCount = 0;
    };

    struct OutputStep {
        DspModule *sink = nullptr;
        int routeStart = 0;
        int routeCount = 0;
        const float *inL = nullptr;
        const float *inR = nullptr;
        const double *volumePtr = nullptr;
        double lastVolume = 0.8;
    };

    struct FeedbackCommit {
        const float *src = nullptr;
        float *dst = nullptr;
    };

    struct LedSlot {
        DspModule *mod = nullptr;
        const double *directPtr = nullptr;
        QString modId;
        QString ledId;
    };

    struct ParamCmd {
        uint32_t gen = 0;
        int modSlot = -1;
        int paramSlot = -1;
        double value = 0.0;
    };

    struct Graph {
        uint32_t generation = 0;
        std::map<QString, std::unique_ptr<DspModule>> instances;
        std::vector<DspModule *> moduleSlots;
        QHash<QString, int> slotByModuleId;
        std::vector<QString> internedParams;
        QHash<QString, int> paramSlotByName;
        QStringList order;
        QSet<QString> audioOutputSet;
        std::vector<Route> routes;

        // Flat RT-safe execution tables (contiguous, zero hashing).
        std::vector<FlatRoute> flatRoutes;
        std::vector<Step> steps;
        std::vector<OutputStep> outputSteps;
        std::vector<FeedbackCommit> feedbackCommits;
        std::vector<FeedbackCommit> octoMirrors; // Mirrors resolved OCTO lanes into octo-receive out1..out8 for hover probing.
        std::vector<float> zeroSilence;

        // Wait-free LED snapshot table (audio writes atomics, GUI reads atomics).
        std::vector<LedSlot> ledSlots;
        std::unique_ptr<std::atomic<double>[]> ledValues;
    };

    void drainParamQueue(Graph *graph);
    void processBlock(Graph *graph);

    PluginRegistry *m_registry = nullptr;
    MidiService *m_midi = nullptr;
    int m_sampleRate;
    int m_blockSize;
    uint32_t m_generation = 0;

    std::unique_ptr<Graph> m_graph;
    mutable QMutex m_swapMutex; // Only locked during structural topology swaps, never by setParam/telemetry.

    // GUI-thread immutable lookup copies updated only on GUI thread under swap.
    uint32_t m_guiGeneration = 0;
    QHash<QString, int> m_guiSlotByModule;
    QHash<QString, int> m_guiParamSlot;
    QStringList m_guiProcessOrder;

    // Lock-free SPSC parameter queue (GUI thread -> RT audio thread).
    static constexpr uint32_t kParamQueueCap = 1024;
    static constexpr uint32_t kParamQueueMask = kParamQueueCap - 1;
    std::array<ParamCmd, kParamQueueCap> m_paramQueue{};
    std::atomic<uint32_t> m_paramWrite{0};
    std::atomic<uint32_t> m_paramRead{0};

    // Double-precision stereo master bus (audio thread only).
    std::vector<double> m_mixL;
    std::vector<double> m_mixR;
    int m_blockReadPos = kBlockSize;
    double m_peakL = 0.0;
    double m_peakR = 0.0;

    // Lock-free double-buffered telemetry (audio writes, GUI reads without locking).
    std::atomic<double> m_pubPeakL{0.0};
    std::atomic<double> m_pubPeakR{0.0};
    std::array<std::array<float, 128>, 2> m_waveBuffers{};
    std::atomic<int> m_pubWaveIdx{0};

    // Trivially-copyable POD written on the RT audio thread (zero QString/heap activity).
    struct ProbeBlockStats {
        bool valid = false;
        int samples = 0;
        double currentV = 0.0;
        double minV = 0.0;
        double maxV = 0.0;
        double rmsV = 0.0;
        double dcOffsetV = 0.0;
        int nonFiniteCount = 0;
    };

    // Lock-free hovered-socket probe (audio thread reads m_probeBuffer, writes double-buffered POD
    // plus atomic peak/clip accumulators so short transients between GUI polls are never missed).
    std::atomic<const float *> m_probeBuffer{nullptr};
    std::array<ProbeBlockStats, 2> m_probeReadings{};
    std::atomic<int> m_pubProbeIdx{0};
    double m_probeLimitMinV = -5.0;
    double m_probeLimitMaxV = 5.0;
    bool m_probeIsAudio = false;
    bool m_probeIsMasterOut = false;
    QString m_probeSignalType;
    mutable std::atomic<int> m_probeClipAccum{0};
    mutable std::atomic<int> m_probeOverrunAccum{0};
    mutable std::atomic<int64_t> m_probeStickyMinUv{std::numeric_limits<int64_t>::max()};
    mutable std::atomic<int64_t> m_probeStickyMaxUv{std::numeric_limits<int64_t>::min()};

    // Lock-free master stereo capture (pre-allocated on GUI thread, filled on RT audio thread).
    enum class CaptureState : int { Idle = 0, Capturing = 1, Ready = 2 };
    std::atomic<int> m_captureState{0};
    std::atomic<int> m_captureWritten{0};
    int m_captureTarget = 0;
    std::vector<float> m_captureL;
    std::vector<float> m_captureR;
};

// Core plugin registration helper (midi-cv, clk, seq, vco, vcf, adsr, vca, out).
PluginManifest corePluginManifest();
bool registerCorePlugin(PluginRegistry &registry, QString *error = nullptr);

} // namespace eurorack
