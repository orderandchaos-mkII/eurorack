#include "core_modules.h"
#include "midiservice.h"
#include "module_base.h"

namespace eurorack {

namespace {

// MIDI-CV - Monophonic MIDI to CV/Gate/Velocity/Mod Converter
class MidiCvModule : public CoreModuleBase {
public:
    MidiCvModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-cv"), ui, false, sr, bs),
          m_retriggerLength(std::max(1, static_cast<int>(std::floor(0.005 * sr)))) {}

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        float *pitchOut = m_outputs[QStringLiteral("pitch")].data();
        float *gateOut = m_outputs[QStringLiteral("gate")].data();
        float *velOut = m_outputs[QStringLiteral("velocity")].data();
        float *modOut = m_outputs[QStringLiteral("mod")].data();

        if (!m_midi) {
            std::fill(pitchOut, pitchOut + m_blockSize, 0.0f);
            std::fill(gateOut, gateOut + m_blockSize, 0.0f);
            std::fill(velOut, velOut + m_blockSize, 0.0f);
            std::fill(modOut, modOut + m_blockSize, 0.0f);
            m_leds[QStringLiteral("gate")] = 0.0;
            return;
        }

        const int channel = static_cast<int>(clampVal(std::floor(param(QStringLiteral("channel"))), 0.0, 15.0));
        const int transpose = static_cast<int>(clampVal(std::floor(param(QStringLiteral("transpose"))), -24.0, 24.0));
        const double bendRange = clampVal(param(QStringLiteral("bendRange")), 0.0, 12.0);
        const bool legato = param(QStringLiteral("legato")) > 0.5;

        const auto &events = m_midi->blockNoteEvents(channel);
        size_t eventIdx = 0;

        const double bendSemitones = (clampVal(m_midi->pitchBend(channel), -8192.0, 8192.0) / 8192.0) * bendRange;
        const double modCV = (clampVal(m_midi->modWheel(channel), 0.0, 127.0) / 127.0) * 10.0;

        for (int i = 0; i < m_blockSize; ++i) {
            while (eventIdx < events.size() && events[eventIdx].sampleOffset <= i) {
                const MidiNoteEvent &ev = events[eventIdx++];
                if (ev.isNoteOn) {
                    const int note = std::clamp(ev.note, 0, 127);
                    const int vel = std::clamp(ev.velocity, 0, 127);
                    if (m_heldCount < kMaxHeld) {
                        m_heldNotes[static_cast<size_t>(m_heldCount)] = note;
                        m_heldVels[static_cast<size_t>(m_heldCount)] = vel;
                        ++m_heldCount;
                    } else {
                        for (int s = 1; s < kMaxHeld; ++s) {
                            m_heldNotes[static_cast<size_t>(s - 1)] = m_heldNotes[static_cast<size_t>(s)];
                            m_heldVels[static_cast<size_t>(s - 1)] = m_heldVels[static_cast<size_t>(s)];
                        }
                        m_heldNotes[kMaxHeld - 1] = note;
                        m_heldVels[kMaxHeld - 1] = vel;
                    }
                    const bool wasPlaying = m_currentNote >= 0;
                    m_currentNote = note;
                    m_currentVelocity = vel;
                    if (!legato || !wasPlaying)
                        m_retriggerSamples = m_retriggerLength;
                    m_gateHigh = true;
                } else {
                    int idx = -1;
                    for (int s = 0; s < m_heldCount; ++s) {
                        if (m_heldNotes[static_cast<size_t>(s)] == ev.note) {
                            idx = s;
                            break;
                        }
                    }
                    if (idx >= 0) {
                        for (int s = idx + 1; s < m_heldCount; ++s) {
                            m_heldNotes[static_cast<size_t>(s - 1)] = m_heldNotes[static_cast<size_t>(s)];
                            m_heldVels[static_cast<size_t>(s - 1)] = m_heldVels[static_cast<size_t>(s)];
                        }
                        --m_heldCount;
                    }
                    if (ev.note == m_currentNote) {
                        if (m_heldCount > 0) {
                            m_currentNote = m_heldNotes[static_cast<size_t>(m_heldCount - 1)];
                            m_currentVelocity = m_heldVels[static_cast<size_t>(m_heldCount - 1)];
                            m_gateHigh = true;
                        } else {
                            m_currentNote = -1;
                            m_currentVelocity = 0;
                            m_gateHigh = false;
                        }
                    }
                }
            }

            const double noteWithTrans = m_currentNote >= 0 ? static_cast<double>(m_currentNote + transpose) : 60.0;
            const double pitchCV = (noteWithTrans - 60.0 + bendSemitones) / 12.0;
            pitchOut[i] = static_cast<float>(m_currentNote >= 0 ? pitchCV : 0.0);

            if (m_retriggerSamples > 0) {
                gateOut[i] = 0.0f;
                --m_retriggerSamples;
            } else {
                gateOut[i] = m_gateHigh ? 10.0f : 0.0f;
            }
            velOut[i] = static_cast<float>((static_cast<double>(m_currentVelocity) / 127.0) * 10.0);
            modOut[i] = static_cast<float>(modCV);
        }

        m_leds[QStringLiteral("gate")] = m_gateHigh ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_currentNote = -1;
        m_currentVelocity = 0;
        m_heldCount = 0;
        m_gateHigh = false;
        m_retriggerSamples = 0;
    }

private:
    static constexpr int kMaxHeld = 128;
    MidiService *m_midi = nullptr;
    int m_retriggerLength;
    int m_currentNote = -1;
    int m_currentVelocity = 0;
    std::array<int, kMaxHeld> m_heldNotes{};
    std::array<int, kMaxHeld> m_heldVels{};
    int m_heldCount = 0;
    bool m_gateHigh = false;
    int m_retriggerSamples = 0;
};

} // namespace

void appendMidiModules(QList<ModuleDefinition> &out) {
    UiContract ui;
    ui.leds = {QStringLiteral("gate")};
    ui.knobs = {
        makeKnob(QStringLiteral("channel"), QStringLiteral("Chan"), 0.0, 15.0, 0.0, 1.0),
        makeKnob(QStringLiteral("transpose"), QStringLiteral("Trans"), -24.0, 24.0, 0.0, 1.0),
        makeKnob(QStringLiteral("bendRange"), QStringLiteral("Bend"), 0.0, 12.0, 2.0, 1.0),
    };
    ui.switches = {
        makeSwitch(QStringLiteral("legato"), QStringLiteral("Legato"), 0.0, {0.0, 1.0},
                   {QStringLiteral("Retrig"), QStringLiteral("Legato")}),
    };
    ui.outputs = {
        makePort(QStringLiteral("pitch"), QStringLiteral("Pitch"), SignalType::Cv, false, -8.0, 103.0 / 12.0),
        makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, false, 0.0, 10.0),
        makePort(QStringLiteral("velocity"), QStringLiteral("Vel"), SignalType::Cv, false, 0.0, 10.0),
        makePort(QStringLiteral("mod"), QStringLiteral("Mod"), SignalType::Cv, false, 0.0, 10.0),
    };

    ModuleDefinition def;
    def.id = QStringLiteral("midi-cv");
    def.name = QStringLiteral("MIDI-CV");
    def.hp = 3;
    def.colorToken = QStringLiteral("module-color-eleven");
    def.category = QStringLiteral("midi");
    def.ui = ui;
    def.createDsp = [ui](int sr, int bs) { return std::make_unique<MidiCvModule>(ui, sr, bs); };
    out.append(def);
}

} // namespace eurorack
