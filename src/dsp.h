#pragma once

#include "pluginregistry.h"

#include <QHash>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>

#include <array>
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

// Audio-thread + UI-thread safe rack signal processor backed by a PluginRegistry.
class RackEngine {
public:
    explicit RackEngine(PluginRegistry *registry, MidiService *midi = nullptr,
                        int sampleRate = 44100, int blockSize = kBlockSize);

    bool applyTopology(const RackTopology &topology, QString *error = nullptr);
    void setParam(const QString &moduleId, const QString &paramId, double value);
    void resetAll();

    // Renders `frameCount` interleaved stereo float samples (L, R) in [-1, 1].
    void renderInterleaved(float *outStereo, int frameCount);

    TelemetrySnapshot telemetry() const;
    int sampleRate() const { return m_sampleRate; }
    int blockSize() const { return m_blockSize; }
    QStringList processOrder() const;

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

    struct Graph {
        std::map<QString, std::unique_ptr<DspModule>> instances;
        QStringList order;
        QStringList audioOutputs;
        QSet<QString> audioOutputSet;
        std::vector<Route> routes;
        QHash<QString, QList<int>> routesByDest;
    };

    void processBlock();

    PluginRegistry *m_registry = nullptr;
    MidiService *m_midi = nullptr;
    int m_sampleRate;
    int m_blockSize;
    std::unique_ptr<Graph> m_graph;
    mutable QMutex m_mutex;

    std::vector<float> m_mixL;
    std::vector<float> m_mixR;
    int m_blockReadPos = kBlockSize;
    double m_peakL = 0.0;
    double m_peakR = 0.0;
    std::array<float, 128> m_wave{};
};

// Core plugin registration helper (clk, seq, vco, vcf, adsr, vca, out).
PluginManifest corePluginManifest();
bool registerCorePlugin(PluginRegistry &registry, QString *error = nullptr);

} // namespace eurorack
