#include "audiobackend.h"

#include "dsp.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QIODevice>
#include <QMediaDevices>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace eurorack {

namespace {

class FallbackAudioDevice : public QIODevice {
public:
    explicit FallbackAudioDevice(RackEngine *engine, int bufferFrames, QObject *parent = nullptr)
        : QIODevice(parent), m_engine(engine), m_bufferBytes(static_cast<qint64>(bufferFrames) * 2 * sizeof(float)) {}

    bool isSequential() const override { return true; }

    qint64 bytesAvailable() const override {
        return m_bufferBytes + QIODevice::bytesAvailable();
    }

protected:
    qint64 readData(char *data, qint64 maxlen) override {
        if (!m_engine || maxlen <= 0)
            return 0;
        constexpr qint64 bytesPerFrame = 2 * static_cast<qint64>(sizeof(float));
        const int frames = static_cast<int>(maxlen / bytesPerFrame);
        if (frames <= 0)
            return 0;
        m_engine->renderInterleaved(reinterpret_cast<float *>(data), frames);
        return static_cast<qint64>(frames) * bytesPerFrame;
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    RackEngine *m_engine = nullptr;
    qint64 m_bufferBytes = 0;
};

void ensurePipeWireInit() {
    static const bool inited = []() {
        pw_init(nullptr, nullptr);
        return true;
    }();
    Q_UNUSED(inited);
}

void pwProcessThunk(void *userdata) {
    static_cast<AudioOutputBackend *>(userdata)->onPipeWireProcess();
}

void pwStateChangedThunk(void *userdata, enum pw_stream_state oldState,
                         enum pw_stream_state newState, const char *err) {
    static_cast<AudioOutputBackend *>(userdata)->onPipeWireStateChanged(
        static_cast<int>(oldState), static_cast<int>(newState), err);
}

const pw_stream_events kPwStreamEvents = []() {
    pw_stream_events ev{};
    ev.version = PW_VERSION_STREAM_EVENTS;
    ev.state_changed = pwStateChangedThunk;
    ev.process = pwProcessThunk;
    return ev;
}();

} // namespace

struct AudioOutputBackend::PwState {
    pw_thread_loop *loop = nullptr;
    pw_stream *stream = nullptr;
};

AudioOutputBackend::AudioOutputBackend(RackEngine *engine)
    : m_engine(engine) {}

AudioOutputBackend::~AudioOutputBackend() {
    stop();
}

bool AudioOutputBackend::start(int sampleRate, QString *error) {
    if (m_running.load(std::memory_order_acquire))
        return true;

    m_sampleRate = sampleRate > 0 ? sampleRate : 48000;
    m_renderLoadPercent.store(0, std::memory_order_relaxed);
    m_xrunCount.store(0, std::memory_order_relaxed);
    m_smoothedLoadPct = 0.0;
    m_lastPwDelayCount = 0;

    QString pwErr;
    if (startPipeWire(m_sampleRate, &pwErr)) {
        m_backendName = QStringLiteral("PipeWire RT");
        m_running.store(true, std::memory_order_release);
        return true;
    }

    QString qtErr;
    if (startQtFallback(m_sampleRate, &qtErr)) {
        m_backendName = QStringLiteral("Qt Audio");
        m_running.store(true, std::memory_order_release);
        return true;
    }

    if (error)
        *error = !qtErr.isEmpty() ? qtErr : pwErr;
    return false;
}

void AudioOutputBackend::stop() {
    m_running.store(false, std::memory_order_release);
    stopPipeWire();
    stopQtFallback();
    m_renderLoadPercent.store(0, std::memory_order_relaxed);
}

bool AudioOutputBackend::startPipeWire(int sampleRate, QString *error) {
    ensurePipeWireInit();

    auto state = std::make_unique<PwState>();
    state->loop = pw_thread_loop_new("eurorack-rt", nullptr);
    if (!state->loop) {
        if (error)
            *error = QStringLiteral("Could not create PipeWire real-time thread loop.");
        return false;
    }

    const QByteArray latencyProp = QStringLiteral("256/%1").arg(sampleRate).toUtf8();
    const QByteArray rateProp = QStringLiteral("1/%1").arg(sampleRate).toUtf8();
    pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Playback",
        PW_KEY_MEDIA_ROLE, "Music",
        PW_KEY_APP_NAME, "Eurorack",
        PW_KEY_NODE_NAME, "eurorack",
        PW_KEY_NODE_DESCRIPTION, "Eurorack Modular Synthesizer",
        PW_KEY_NODE_LATENCY, latencyProp.constData(),
        PW_KEY_NODE_RATE, rateProp.constData(),
        nullptr);

    state->stream = pw_stream_new_simple(
        pw_thread_loop_get_loop(state->loop),
        "Eurorack Out",
        props,
        &kPwStreamEvents,
        this);

    if (!state->stream) {
        pw_thread_loop_destroy(state->loop);
        if (error)
            *error = QStringLiteral("Could not open PipeWire audio stream.");
        return false;
    }

    uint8_t podBuf[1024];
    spa_pod_builder b = SPA_POD_BUILDER_INIT(podBuf, sizeof(podBuf));
    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.channels = 2;
    info.rate = static_cast<uint32_t>(sampleRate);
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;

    const spa_pod *params[1];
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);

    const int rc = pw_stream_connect(
        state->stream,
        PW_DIRECTION_OUTPUT,
        PW_ID_ANY,
        static_cast<pw_stream_flags>(
            PW_STREAM_FLAG_AUTOCONNECT |
            PW_STREAM_FLAG_MAP_BUFFERS |
            PW_STREAM_FLAG_RT_PROCESS),
        params, 1);

    if (rc < 0) {
        pw_stream_destroy(state->stream);
        pw_thread_loop_destroy(state->loop);
        if (error)
            *error = QStringLiteral("Could not connect PipeWire audio stream.");
        return false;
    }

    m_pw = std::move(state);
    if (pw_thread_loop_start(m_pw->loop) < 0) {
        stopPipeWire();
        if (error)
            *error = QStringLiteral("Could not start PipeWire audio thread.");
        return false;
    }
    return true;
}

void AudioOutputBackend::stopPipeWire() {
    if (!m_pw)
        return;
    if (m_pw->loop)
        pw_thread_loop_lock(m_pw->loop);
    if (m_pw->stream) {
        pw_stream_destroy(m_pw->stream);
        m_pw->stream = nullptr;
    }
    if (m_pw->loop) {
        pw_thread_loop_unlock(m_pw->loop);
        pw_thread_loop_stop(m_pw->loop);
        pw_thread_loop_destroy(m_pw->loop);
        m_pw->loop = nullptr;
    }
    m_pw.reset();
}

void AudioOutputBackend::onPipeWireProcess() {
    if (!m_pw || !m_pw->stream || !m_engine)
        return;

    pw_buffer *b = pw_stream_dequeue_buffer(m_pw->stream);
    if (!b)
        return;

    spa_buffer *buf = b->buffer;
    auto *dst = static_cast<float *>(buf->datas[0].data);
    if (!dst) {
        pw_stream_queue_buffer(m_pw->stream, b);
        return;
    }

    constexpr uint32_t stride = 2 * sizeof(float);
    uint32_t maxFrames = buf->datas[0].maxsize / stride;
    uint32_t nFrames = b->requested > 0
                           ? std::min(static_cast<uint32_t>(b->requested), maxFrames)
                           : maxFrames;

    const auto t0 = std::chrono::steady_clock::now();
    if (nFrames > 0)
        m_engine->renderInterleaved(dst, static_cast<int>(nFrames));
    const auto t1 = std::chrono::steady_clock::now();

    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = static_cast<int32_t>(stride);
    buf->datas[0].chunk->size = nFrames * stride;

    pw_stream_queue_buffer(m_pw->stream, b);

    if (nFrames > 0 && m_sampleRate > 0) {
        const double elapsedUs =
            std::chrono::duration<double, std::micro>(t1 - t0).count();
        const double budgetUs =
            (static_cast<double>(nFrames) * 1000000.0) / static_cast<double>(m_sampleRate);
        const double pct = budgetUs > 0.0 ? (elapsedUs / budgetUs) * 100.0 : 0.0;
        m_smoothedLoadPct = m_smoothedLoadPct * 0.88 + pct * 0.12;
        m_renderLoadPercent.store(
            static_cast<int>(std::clamp(std::round(m_smoothedLoadPct), 0.0, 999.0)),
            std::memory_order_relaxed);
    }
}

void AudioOutputBackend::onPipeWireStateChanged(int, int newState, const char *) {
    if (newState == static_cast<int>(PW_STREAM_STATE_ERROR))
        m_xrunCount.fetch_add(1, std::memory_order_relaxed);
}

bool AudioOutputBackend::startQtFallback(int sampleRate, QString *error) {
    const QAudioDevice outputDevice = QMediaDevices::defaultAudioOutput();
    if (outputDevice.isNull()) {
        if (error)
            *error = QStringLiteral("No audio output device is available.");
        return false;
    }

    QAudioFormat format;
    format.setSampleRate(sampleRate);
    format.setChannelCount(2);
    format.setSampleFormat(QAudioFormat::Float);
    if (!outputDevice.isFormatSupported(format)) {
        if (error)
            *error = QStringLiteral("The audio output device does not support stereo float audio at %1 Hz.").arg(sampleRate);
        return false;
    }

    constexpr int kFallbackFrames = 4096;
    auto dev = std::make_unique<FallbackAudioDevice>(m_engine, kFallbackFrames);
    if (!dev->open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Could not open the fallback audio stream.");
        return false;
    }

    auto sink = std::make_unique<QAudioSink>(outputDevice, format);
    sink->setBufferSize(kFallbackFrames * 2 * static_cast<int>(sizeof(float)));
    sink->start(dev.get());
    if (sink->error() != QAudio::NoError) {
        sink->stop();
        if (error)
            *error = QStringLiteral("Failed to start fallback audio output.");
        return false;
    }

    m_qtDevice = std::move(dev);
    m_qtSink = std::move(sink);
    return true;
}

void AudioOutputBackend::stopQtFallback() {
    if (m_qtSink) {
        m_qtSink->stop();
        m_qtSink.reset();
    }
    if (m_qtDevice) {
        m_qtDevice->close();
        m_qtDevice.reset();
    }
}

} // namespace eurorack
