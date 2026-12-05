#pragma once

#include <QObject>
#include <QSocketNotifier>
#include <QString>
#include <QVariantList>
#include <QVector>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

struct _snd_seq;

namespace eurorack {

struct MidiNoteEvent {
    bool isNoteOn = false;
    int channel = 0;
    int note = 60;
    int velocity = 0;
    int sampleOffset = 0;
};

struct MidiPortInfo {
    QString id;   // "client:port"
    QString name; // "Client — Port"
    int client = -1;
    int port = -1;
};

// Event-driven ALSA Sequencer MIDI input service plus block-rate DSP MIDI state.
// Uses QSocketNotifier on the ALSA poll descriptors rather than polling on a timer.
class MidiService : public QObject {
    Q_OBJECT

public:
    explicit MidiService(bool openHardware = true, QObject *parent = nullptr);
    ~MidiService() override;

    bool isAvailable() const { return m_seq != nullptr; }
    QList<MidiPortInfo> listInputPorts() const;
    QString connectedPortId() const { return m_connectedPortId; }
    bool connectInputPort(const QString &portId, QString *error = nullptr);
    void disconnectInputPort();

    // Inject MIDI messages (called by ALSA handler, virtual keyboard, or tests).
    void injectNoteOn(int channel, int note, int velocity);
    void injectNoteOff(int channel, int note);
    void injectControlChange(int channel, int controller, int value);
    void injectPitchBend(int channel, int value14BitSigned);
    void injectClockPulse();
    void injectClockTransport(bool running, bool reset);
    void clearState();

    // Audio-thread MIDI Out push (lock-free SPSC -> flushed to ALSA MIDI Out port on GUI thread).
    void enqueueOutputNote(int channel, int note, int velocity, bool isNoteOn);
    void flushOutputQueue();

    // Audio-thread block boundary hooks so all MIDI modules observe identical events.
    void beginBlock();
    void endBlock();

    const std::vector<MidiNoteEvent> &blockNoteEvents(int channel) const;
    int pitchBend(int channel) const;
    int modWheel(int channel) const;
    int ccValue(int channel, int controller) const;
    uint32_t clockPulseCount() const { return m_clockPulses.load(std::memory_order_acquire); }
    uint32_t clockResetCount() const { return m_clockResets.load(std::memory_order_acquire); }
    bool clockRunning() const { return m_clockRunning.load(std::memory_order_acquire); }

signals:
    void controlChangeReceived(int channel, int controller, int value);
    void noteActivity(int channel, int note, int velocity, bool isNoteOn);
    void connectionChanged();

private slots:
    void drainAlsaEvents();

private:
    void openAlsaSequencer();
    void closeAlsaSequencer();

    _snd_seq *m_seq = nullptr;
    int m_clientId = -1;
    int m_inPortId = -1;
    int m_outPortId = -1;
    int m_connectedClient = -1;
    int m_connectedPort = -1;
    QString m_connectedPortId;
    QList<QSocketNotifier *> m_notifiers;

    // Lock-free SPSC ring buffer (GUI/ALSA producer -> RT audio thread consumer).
    static constexpr uint32_t kNoteRingCapacity = 512;
    static constexpr uint32_t kNoteRingMask = kNoteRingCapacity - 1;
    std::array<MidiNoteEvent, kNoteRingCapacity> m_noteRing{};
    std::atomic<uint32_t> m_noteWrite{0};
    std::atomic<uint32_t> m_noteRead{0};

    std::array<std::vector<MidiNoteEvent>, 16> m_activeBlockNotes;
    std::array<std::atomic<int>, 16> m_pitchBend{};
    std::array<std::atomic<int>, 16> m_modWheel{};
    std::array<std::array<std::atomic<int>, 128>, 16> m_cc{};
    std::atomic<uint32_t> m_clockPulses{0};
    std::atomic<uint32_t> m_clockResets{0};
    std::atomic<bool> m_clockRunning{false};

    // Lock-free SPSC outgoing MIDI note queue (RT audio thread -> ALSA MIDI Out).
    std::array<MidiNoteEvent, kNoteRingCapacity> m_outNoteRing{};
    std::atomic<uint32_t> m_outNoteWrite{0};
    std::atomic<uint32_t> m_outNoteRead{0};
};

} // namespace eurorack
