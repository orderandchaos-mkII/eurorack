#include "midiservice.h"

#include <alsa/asoundlib.h>

#include <algorithm>

namespace eurorack {

MidiService::MidiService(bool openHardware, QObject *parent) : QObject(parent) {
    for (auto &vec : m_activeBlockNotes)
        vec.reserve(32);
    for (auto &v : m_pitchBend)
        v.store(0, std::memory_order_relaxed);
    for (auto &v : m_modWheel)
        v.store(0, std::memory_order_relaxed);
    for (auto &row : m_cc) {
        for (auto &v : row)
            v.store(0, std::memory_order_relaxed);
    }
    if (openHardware)
        openAlsaSequencer();
}

MidiService::~MidiService() {
    closeAlsaSequencer();
}

void MidiService::openAlsaSequencer() {
    if (snd_seq_open(&m_seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) {
        if (snd_seq_open(&m_seq, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK) < 0) {
            m_seq = nullptr;
            return;
        }
    }

    snd_seq_set_client_name(m_seq, "Eurorack");
    m_clientId = snd_seq_client_id(m_seq);
    m_inPortId = snd_seq_create_simple_port(
        m_seq, "MIDI In",
        SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (m_inPortId < 0) {
        closeAlsaSequencer();
        return;
    }
    m_outPortId = snd_seq_create_simple_port(
        m_seq, "MIDI Out",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);

    const int npfds = snd_seq_poll_descriptors_count(m_seq, POLLIN);
    if (npfds > 0) {
        std::vector<pollfd> pfds(static_cast<size_t>(npfds));
        snd_seq_poll_descriptors(m_seq, pfds.data(), static_cast<unsigned int>(npfds), POLLIN);
        for (const pollfd &pfd : pfds) {
            auto *notifier = new QSocketNotifier(pfd.fd, QSocketNotifier::Read, this);
            connect(notifier, &QSocketNotifier::activated, this, &MidiService::drainAlsaEvents);
            m_notifiers.append(notifier);
        }
    }
}

void MidiService::closeAlsaSequencer() {
    for (QSocketNotifier *n : m_notifiers) {
        n->setEnabled(false);
        n->deleteLater();
    }
    m_notifiers.clear();
    if (m_seq) {
        snd_seq_close(m_seq);
        m_seq = nullptr;
    }
    m_clientId = -1;
    m_inPortId = -1;
    m_outPortId = -1;
    m_connectedClient = -1;
    m_connectedPort = -1;
    m_connectedPortId.clear();
}

QList<MidiPortInfo> MidiService::listInputPorts() const {
    QList<MidiPortInfo> ports;
    if (!m_seq)
        return ports;

    snd_seq_client_info_t *cinfo = nullptr;
    snd_seq_port_info_t *pinfo = nullptr;
    snd_seq_client_info_alloca(&cinfo);
    snd_seq_port_info_alloca(&pinfo);

    snd_seq_client_info_set_client(cinfo, -1);
    while (snd_seq_query_next_client(m_seq, cinfo) >= 0) {
        const int client = snd_seq_client_info_get_client(cinfo);
        if (client == m_clientId || client == SND_SEQ_CLIENT_SYSTEM)
            continue;
        const QString clientName = QString::fromUtf8(snd_seq_client_info_get_name(cinfo));

        snd_seq_port_info_set_client(pinfo, client);
        snd_seq_port_info_set_port(pinfo, -1);
        while (snd_seq_query_next_port(m_seq, pinfo) >= 0) {
            const unsigned int caps = snd_seq_port_info_get_capability(pinfo);
            constexpr unsigned int wanted = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ;
            if ((caps & wanted) != wanted)
                continue;
            const int port = snd_seq_port_info_get_port(pinfo);
            const QString portName = QString::fromUtf8(snd_seq_port_info_get_name(pinfo));
            MidiPortInfo info;
            info.client = client;
            info.port = port;
            info.id = QStringLiteral("%1:%2").arg(client).arg(port);
            info.name = clientName == portName ? clientName
                                               : QStringLiteral("%1 — %2").arg(clientName, portName);
            ports.append(info);
        }
    }
    return ports;
}

bool MidiService::connectInputPort(const QString &portId, QString *error) {
    if (!m_seq) {
        if (error)
            *error = QStringLiteral("ALSA MIDI sequencer is not available.");
        return false;
    }

    disconnectInputPort();
    if (portId.isEmpty())
        return true;

    const QStringList parts = portId.split(QLatin1Char(':'));
    bool okC = false, okP = false;
    if (parts.size() != 2) {
        if (error)
            *error = QStringLiteral("Invalid MIDI port identifier.");
        return false;
    }
    const int client = parts[0].toInt(&okC);
    const int port = parts[1].toInt(&okP);
    if (!okC || !okP) {
        if (error)
            *error = QStringLiteral("Invalid MIDI port identifier.");
        return false;
    }

    if (snd_seq_connect_from(m_seq, m_inPortId, client, port) < 0) {
        if (error)
            *error = QStringLiteral("Could not connect to MIDI input port %1.").arg(portId);
        return false;
    }
    m_connectedClient = client;
    m_connectedPort = port;
    m_connectedPortId = portId;
    emit connectionChanged();
    return true;
}

void MidiService::disconnectInputPort() {
    if (m_seq && m_connectedClient >= 0 && m_connectedPort >= 0) {
        snd_seq_disconnect_from(m_seq, m_inPortId, m_connectedClient, m_connectedPort);
    }
    const bool changed = !m_connectedPortId.isEmpty();
    m_connectedClient = -1;
    m_connectedPort = -1;
    m_connectedPortId.clear();
    if (changed)
        emit connectionChanged();
}

void MidiService::drainAlsaEvents() {
    if (!m_seq)
        return;
    snd_seq_event_t *ev = nullptr;
    while (snd_seq_event_input(m_seq, &ev) >= 0 && ev) {
        switch (ev->type) {
        case SND_SEQ_EVENT_NOTEON:
            if (ev->data.note.velocity > 0)
                injectNoteOn(ev->data.note.channel, ev->data.note.note, ev->data.note.velocity);
            else
                injectNoteOff(ev->data.note.channel, ev->data.note.note);
            break;
        case SND_SEQ_EVENT_NOTEOFF:
            injectNoteOff(ev->data.note.channel, ev->data.note.note);
            break;
        case SND_SEQ_EVENT_CONTROLLER:
            injectControlChange(ev->data.control.channel,
                                static_cast<int>(ev->data.control.param),
                                ev->data.control.value);
            break;
        case SND_SEQ_EVENT_PITCHBEND:
            injectPitchBend(ev->data.control.channel, ev->data.control.value);
            break;
        case SND_SEQ_EVENT_CLOCK:
            injectClockPulse();
            break;
        case SND_SEQ_EVENT_START:
            injectClockTransport(true, true);
            break;
        case SND_SEQ_EVENT_CONTINUE:
            injectClockTransport(true, false);
            break;
        case SND_SEQ_EVENT_STOP:
            injectClockTransport(false, false);
            break;
        default:
            break;
        }
    }
}

void MidiService::injectNoteOn(int channel, int note, int velocity) {
    const int ch = std::clamp(channel, 0, 15);
    const int n = std::clamp(note, 0, 127);
    const int v = std::clamp(velocity, 0, 127);
    if (v == 0) {
        injectNoteOff(ch, n);
        return;
    }
    const uint32_t w = m_noteWrite.load(std::memory_order_relaxed);
    const uint32_t r = m_noteRead.load(std::memory_order_acquire);
    if (static_cast<uint32_t>(w - r) < kNoteRingCapacity) {
        m_noteRing[w & kNoteRingMask] = {true, ch, n, v, 0};
        m_noteWrite.store(w + 1, std::memory_order_release);
    }
    emit noteActivity(ch, n, v, true);
}

void MidiService::injectNoteOff(int channel, int note) {
    const int ch = std::clamp(channel, 0, 15);
    const int n = std::clamp(note, 0, 127);
    const uint32_t w = m_noteWrite.load(std::memory_order_relaxed);
    const uint32_t r = m_noteRead.load(std::memory_order_acquire);
    if (static_cast<uint32_t>(w - r) < kNoteRingCapacity) {
        m_noteRing[w & kNoteRingMask] = {false, ch, n, 0, 0};
        m_noteWrite.store(w + 1, std::memory_order_release);
    }
    emit noteActivity(ch, n, 0, false);
}

void MidiService::injectControlChange(int channel, int controller, int value) {
    const int ch = std::clamp(channel, 0, 15);
    const int cc = std::clamp(controller, 0, 127);
    const int v = std::clamp(value, 0, 127);
    m_cc[static_cast<size_t>(ch)][static_cast<size_t>(cc)].store(v, std::memory_order_relaxed);
    if (cc == 1)
        m_modWheel[static_cast<size_t>(ch)].store(v, std::memory_order_relaxed);
    emit controlChangeReceived(ch, cc, v);
}

void MidiService::injectPitchBend(int channel, int value14BitSigned) {
    const int ch = std::clamp(channel, 0, 15);
    const int bend = std::clamp(value14BitSigned, -8192, 8191);
    m_pitchBend[static_cast<size_t>(ch)].store(bend, std::memory_order_relaxed);
}

void MidiService::injectClockPulse() {
    m_clockPulses.fetch_add(1, std::memory_order_release);
}

void MidiService::injectClockTransport(bool running, bool reset) {
    m_clockRunning.store(running, std::memory_order_release);
    if (reset)
        m_clockResets.fetch_add(1, std::memory_order_release);
}

void MidiService::enqueueOutputNote(int channel, int note, int velocity, bool isNoteOn) {
    const uint32_t w = m_outNoteWrite.load(std::memory_order_relaxed);
    const uint32_t r = m_outNoteRead.load(std::memory_order_acquire);
    if (static_cast<uint32_t>(w - r) < kNoteRingCapacity) {
        m_outNoteRing[w & kNoteRingMask] = {
            isNoteOn, std::clamp(channel, 0, 15), std::clamp(note, 0, 127), std::clamp(velocity, 0, 127), 0
        };
        m_outNoteWrite.store(w + 1, std::memory_order_release);
    }
}

void MidiService::flushOutputQueue() {
    uint32_t r = m_outNoteRead.load(std::memory_order_relaxed);
    const uint32_t w = m_outNoteWrite.load(std::memory_order_acquire);
    while (r != w) {
        const MidiNoteEvent &ev = m_outNoteRing[r & kNoteRingMask];
        if (m_seq && m_outPortId >= 0) {
            snd_seq_event_t seqEv;
            snd_seq_ev_clear(&seqEv);
            snd_seq_ev_set_source(&seqEv, m_outPortId);
            snd_seq_ev_set_subs(&seqEv);
            snd_seq_ev_set_direct(&seqEv);
            if (ev.isNoteOn)
                snd_seq_ev_set_noteon(&seqEv, ev.channel, ev.note, ev.velocity);
            else
                snd_seq_ev_set_noteoff(&seqEv, ev.channel, ev.note, 0);
            snd_seq_event_output_direct(m_seq, &seqEv);
        }
        ++r;
    }
    m_outNoteRead.store(r, std::memory_order_release);
}

void MidiService::clearState() {
    m_noteRead.store(m_noteWrite.load(std::memory_order_acquire), std::memory_order_release);
    for (auto &v : m_pitchBend)
        v.store(0, std::memory_order_relaxed);
    for (auto &v : m_modWheel)
        v.store(0, std::memory_order_relaxed);
    for (auto &row : m_cc) {
        for (auto &v : row)
            v.store(0, std::memory_order_relaxed);
    }
}

void MidiService::beginBlock() {
    for (auto &vec : m_activeBlockNotes)
        vec.clear();
    uint32_t r = m_noteRead.load(std::memory_order_relaxed);
    const uint32_t w = m_noteWrite.load(std::memory_order_acquire);
    while (r != w) {
        const MidiNoteEvent &ev = m_noteRing[r & kNoteRingMask];
        if (ev.channel >= 0 && ev.channel < 16)
            m_activeBlockNotes[static_cast<size_t>(ev.channel)].push_back(ev);
        ++r;
    }
    m_noteRead.store(r, std::memory_order_release);
}

void MidiService::endBlock() {
    for (auto &vec : m_activeBlockNotes)
        vec.clear();
}

const std::vector<MidiNoteEvent> &MidiService::blockNoteEvents(int channel) const {
    return m_activeBlockNotes[static_cast<size_t>(std::clamp(channel, 0, 15))];
}

int MidiService::pitchBend(int channel) const {
    return m_pitchBend[static_cast<size_t>(std::clamp(channel, 0, 15))].load(std::memory_order_relaxed);
}

int MidiService::modWheel(int channel) const {
    return m_modWheel[static_cast<size_t>(std::clamp(channel, 0, 15))].load(std::memory_order_relaxed);
}

int MidiService::ccValue(int channel, int controller) const {
    return m_cc[static_cast<size_t>(std::clamp(channel, 0, 15))]
               [static_cast<size_t>(std::clamp(controller, 0, 127))]
                   .load(std::memory_order_relaxed);
}

} // namespace eurorack
