#pragma once

#include <QString>

#include <atomic>
#include <memory>

class QAudioSink;
class QIODevice;

namespace eurorack {

class RackEngine;

// Studio-grade audio output driver.
// Prefers native PipeWire RT streaming (libpipewire-0.3 pw_thread_loop + pw_stream
// with PW_STREAM_FLAG_RT_PROCESS at native 48 kHz / 96 kHz, zero OS resampling)
// and falls back gracefully to Qt Multimedia QAudioSink on non-PipeWire systems.
class AudioOutputBackend {
public:
    explicit AudioOutputBackend(RackEngine *engine);
    ~AudioOutputBackend();

    AudioOutputBackend(const AudioOutputBackend &) = delete;
    AudioOutputBackend &operator=(const AudioOutputBackend &) = delete;

    bool start(int sampleRate, QString *error = nullptr);
    void stop();

    bool isRunning() const { return m_running.load(std::memory_order_acquire); }
    int sampleRate() const { return m_sampleRate; }
    QString backendName() const { return m_backendName; }
    int renderLoadPercent() const { return m_renderLoadPercent.load(std::memory_order_relaxed); }
    int xrunCount() const { return m_xrunCount.load(std::memory_order_relaxed); }

    // Called on the GUI thread (e.g., telemetry timer) to raise the PipeWire quantum
    // once from 1024 -> 2048 frames when streaming to high-latency network/AirPlay or
    // Bluetooth sinks (> 60 ms delay) or after repeated xruns. Safe no-op otherwise.
    void adaptLatencyIfNeeded();

    // Called from the PipeWire RT callback thread (zero locks, zero allocations).
    void onPipeWireProcess();
    void onPipeWireStateChanged(int oldState, int newState, const char *err);

private:
    bool startPipeWire(int sampleRate, QString *error);
    void stopPipeWire();
    bool startQtFallback(int sampleRate, QString *error);
    void stopQtFallback();

    RackEngine *m_engine = nullptr;
    int m_sampleRate = 48000;
    QString m_backendName;
    std::atomic<bool> m_running{false};
    std::atomic<int> m_renderLoadPercent{0};
    std::atomic<int> m_xrunCount{0};

    // PipeWire opaque handles (owned while running).
    struct PwState;
    std::unique_ptr<PwState> m_pw;
    double m_smoothedLoadPct = 0.0;
    std::atomic<bool> m_hasLastPwTime{false};
    std::atomic<bool> m_wantsHigherQuantum{false};
    bool m_explicitLatencyEnv = false;
    bool m_raisedQuantum = false;
    uint64_t m_lastPwTicks = 0;
    uint64_t m_lastPwStep = 0;
    uint32_t m_lastPwRateDenom = 0;

    // Qt Multimedia fallback handles.
    std::unique_ptr<QIODevice> m_qtDevice;
    std::unique_ptr<QAudioSink> m_qtSink;
};

} // namespace eurorack
