#include "core_modules.h"
#include "midiservice.h"
#include "module_base.h"

#include <array>

namespace eurorack {

namespace {

// ---------------------------------------------------------------------------
// MIDI-CV - Monophonic MIDI to CV/Gate/Velocity/Mod Converter
// ---------------------------------------------------------------------------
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

// ---------------------------------------------------------------------------
// MIDI-4 - 4-Voice Polyphonic MIDI-to-CV Converter
// ---------------------------------------------------------------------------
class Midi4Module : public CoreModuleBase {
public:
    Midi4Module(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-4"), ui, false, sr, bs) {}

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        static const QString kPitch[4] = {
            QStringLiteral("pitch1"), QStringLiteral("pitch2"), QStringLiteral("pitch3"), QStringLiteral("pitch4")
        };
        static const QString kGate[4] = {
            QStringLiteral("gate1"), QStringLiteral("gate2"), QStringLiteral("gate3"), QStringLiteral("gate4")
        };
        static const QString kLed[4] = {
            QStringLiteral("v1"), QStringLiteral("v2"), QStringLiteral("v3"), QStringLiteral("v4")
        };

        const int ch = static_cast<int>(clampVal(std::round(param(QStringLiteral("channel"))), 0.0, 15.0));
        const int trans = static_cast<int>(clampVal(std::round(param(QStringLiteral("transpose"))), -24.0, 24.0));
        const double bendRange = clampVal(param(QStringLiteral("bendRange")), 0.0, 12.0);
        const int mode = static_cast<int>(clampVal(std::round(param(QStringLiteral("mode"))), 0.0, 2.0));

        const double bendSemi = m_midi
                                    ? (clampVal(m_midi->pitchBend(ch), -8192.0, 8192.0) / 8192.0) * bendRange
                                    : 0.0;

        if (m_midi) {
            for (const MidiNoteEvent &ev : m_midi->blockNoteEvents(ch)) {
                if (ev.isNoteOn) {
                    int slot = -1;
                    if (mode == 1) { // round-robin
                        slot = m_rrNext;
                        m_rrNext = (m_rrNext + 1) & 3;
                    } else {
                        for (int v = 0; v < 4; ++v) {
                            if (!m_voices[static_cast<size_t>(v)].active) {
                                slot = v;
                                break;
                            }
                        }
                        if (slot < 0) {
                            uint64_t oldest = UINT64_MAX;
                            for (int v = 0; v < 4; ++v) {
                                if (m_voices[static_cast<size_t>(v)].age < oldest) {
                                    oldest = m_voices[static_cast<size_t>(v)].age;
                                    slot = v;
                                }
                            }
                        }
                    }
                    if (slot >= 0) {
                        m_voices[static_cast<size_t>(slot)] = {ev.note, true, ++m_ageCounter};
                    }
                } else {
                    for (auto &v : m_voices) {
                        if (v.active && v.note == ev.note)
                            v.active = false;
                    }
                }
            }
        }

        for (int v = 0; v < 4; ++v) {
            const Voice &vc = m_voices[static_cast<size_t>(v)];
            const float pCv = static_cast<float>((static_cast<double>(vc.note + trans) - 60.0 + bendSemi) / 12.0);
            const float gCv = vc.active ? 10.0f : 0.0f;
            float *pBuf = m_outputs[kPitch[v]].data();
            float *gBuf = m_outputs[kGate[v]].data();
            std::fill(pBuf, pBuf + m_blockSize, pCv);
            std::fill(gBuf, gBuf + m_blockSize, gCv);
            m_leds[kLed[v]] = vc.active ? 1.0 : 0.0;
        }
    }

    void reset() override {
        resetBaseBuffers();
        for (auto &v : m_voices)
            v = {60, false, 0};
        m_rrNext = 0;
    }

private:
    struct Voice {
        int note = 60;
        bool active = false;
        uint64_t age = 0;
    };

    MidiService *m_midi = nullptr;
    std::array<Voice, 4> m_voices{};
    uint64_t m_ageCounter = 0;
    int m_rrNext = 0;
};

// ---------------------------------------------------------------------------
// MIDI-CC - 4-Channel MIDI CC to 0-10V CV Converter
// ---------------------------------------------------------------------------
class MidiCcModule : public CoreModuleBase {
public:
    MidiCcModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-cc"), ui, false, sr, bs),
          m_slews{SlewFilter(sr, 6.0), SlewFilter(sr, 6.0), SlewFilter(sr, 6.0), SlewFilter(sr, 6.0)} {}

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        static const QString kCc[4] = {
            QStringLiteral("cc1"), QStringLiteral("cc2"), QStringLiteral("cc3"), QStringLiteral("cc4")
        };
        static const QString kOut[4] = {
            QStringLiteral("cv1"), QStringLiteral("cv2"), QStringLiteral("cv3"), QStringLiteral("cv4")
        };

        const int ch = static_cast<int>(clampVal(std::round(param(QStringLiteral("channel"))), 0.0, 15.0));
        double maxV = 0.0;

        for (int k = 0; k < 4; ++k) {
            const int ccNum = static_cast<int>(clampVal(std::round(param(kCc[k])), 0.0, 127.0));
            const double target = m_midi ? (static_cast<double>(m_midi->ccValue(ch, ccNum)) / 127.0) * 10.0 : 0.0;
            float *buf = m_outputs[kOut[k]].data();
            for (int i = 0; i < m_blockSize; ++i) {
                const double y = m_slews[static_cast<size_t>(k)].process(target);
                buf[i] = static_cast<float>(y);
                maxV = std::max(maxV, y);
            }
        }
        m_leds[QStringLiteral("active")] = clampVal(maxV / 10.0, 0.0, 1.0);
    }

    void reset() override {
        resetBaseBuffers();
        for (auto &s : m_slews)
            s.reset(0.0);
    }

private:
    MidiService *m_midi = nullptr;
    std::array<SlewFilter, 4> m_slews;
};

// ---------------------------------------------------------------------------
// M-CLK - MIDI Clock (24 PPQN) to Analog Clock / Reset / Run
// ---------------------------------------------------------------------------
class MidiClkModule : public CoreModuleBase {
public:
    MidiClkModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-clk"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))) {}

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        static constexpr std::array<int, 8> kDivs = {1, 2, 3, 6, 12, 24, 48, 96};
        const int divIdx = static_cast<int>(clampVal(std::round(param(QStringLiteral("division"))), 0.0, 7.0));
        const int ticksPerPulse = kDivs[static_cast<size_t>(divIdx)];

        float *clkOut = m_outputs[QStringLiteral("clock")].data();
        float *rstOut = m_outputs[QStringLiteral("reset")].data();
        float *runOut = m_outputs[QStringLiteral("run")].data();

        bool running = false;
        if (m_midi) {
            running = m_midi->clockRunning();
            const uint32_t rst = m_midi->clockResetCount();
            if (rst != m_lastResets) {
                m_lastResets = rst;
                m_resetLeft = m_pulseWidth;
                m_tickAccum = 0;
            }
            const uint32_t pulses = m_midi->clockPulseCount();
            if (pulses != m_lastPulses) {
                const uint32_t delta = pulses - m_lastPulses;
                m_lastPulses = pulses;
                m_tickAccum += static_cast<int>(delta);
                if (m_tickAccum >= ticksPerPulse) {
                    m_tickAccum %= ticksPerPulse;
                    m_clkLeft = m_pulseWidth;
                }
            }
        }

        for (int i = 0; i < m_blockSize; ++i) {
            clkOut[i] = m_clkLeft > 0 ? 10.0f : 0.0f;
            rstOut[i] = m_resetLeft > 0 ? 10.0f : 0.0f;
            runOut[i] = running ? 10.0f : 0.0f;
            if (m_clkLeft > 0)
                --m_clkLeft;
            if (m_resetLeft > 0)
                --m_resetLeft;
        }

        m_leds[QStringLiteral("clock")] = m_clkLeft > 0 ? 1.0 : 0.0;
        m_leds[QStringLiteral("run")] = running ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        m_tickAccum = 0;
        m_clkLeft = 0;
        m_resetLeft = 0;
    }

private:
    MidiService *m_midi = nullptr;
    int m_pulseWidth;
    uint32_t m_lastPulses = 0;
    uint32_t m_lastResets = 0;
    int m_tickAccum = 0;
    int m_clkLeft = 0;
    int m_resetLeft = 0;
};

// ---------------------------------------------------------------------------
// MIDI-DRUM - 8-Pad General MIDI Drum Note to Trigger & Velocity Converter
// ---------------------------------------------------------------------------
class MidiDrumModule : public CoreModuleBase {
public:
    MidiDrumModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-drum"), ui, false, sr, bs),
          m_pulseWidth(std::max(4, static_cast<int>(sr * 0.008))),
          m_pChannel(bindParam(QStringLiteral("channel"))),
          m_outVel(bindOutput(QStringLiteral("velocity"))) {
        for (int p = 0; p < 8; ++p) {
            m_pNotes[static_cast<size_t>(p)] = bindParam(QStringLiteral("note%1").arg(p + 1));
            m_outTrigs[static_cast<size_t>(p)] = bindOutput(QStringLiteral("trig%1").arg(p + 1));
            m_ledPads[static_cast<size_t>(p)] = bindLed(QStringLiteral("pad%1").arg(p + 1));
        }
    }

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        const int chanParam = static_cast<int>(clampVal(std::round(*m_pChannel), 0.0, 16.0));
        int noteMap[8];
        for (int p = 0; p < 8; ++p)
            noteMap[p] = static_cast<int>(clampVal(std::round(*m_pNotes[static_cast<size_t>(p)]), 0.0, 127.0));

        if (m_midi) {
            const int chStart = (chanParam == 0) ? 0 : (chanParam - 1);
            const int chEnd = (chanParam == 0) ? 15 : (chanParam - 1);
            for (int ch = chStart; ch <= chEnd; ++ch) {
                for (const MidiNoteEvent &ev : m_midi->blockNoteEvents(ch)) {
                    if (!ev.isNoteOn)
                        continue;
                    for (int p = 0; p < 8; ++p) {
                        if (ev.note == noteMap[p]) {
                            m_padLeft[static_cast<size_t>(p)] = m_pulseWidth;
                            m_lastVel = (static_cast<double>(ev.velocity) / 127.0) * 10.0;
                        }
                    }
                }
            }
        }

        for (int p = 0; p < 8; ++p) {
            float *buf = m_outTrigs[static_cast<size_t>(p)];
            for (int i = 0; i < m_blockSize; ++i) {
                buf[i] = m_padLeft[static_cast<size_t>(p)] > 0 ? 10.0f : 0.0f;
                if (m_padLeft[static_cast<size_t>(p)] > 0)
                    --m_padLeft[static_cast<size_t>(p)];
            }
            *m_ledPads[static_cast<size_t>(p)] = m_padLeft[static_cast<size_t>(p)] > 0 ? 1.0 : 0.0;
        }
        std::fill(m_outVel, m_outVel + m_blockSize, static_cast<float>(m_lastVel));
    }

    void reset() override {
        resetBaseBuffers();
        m_padLeft.fill(0);
        m_lastVel = 0.0;
    }

private:
    MidiService *m_midi = nullptr;
    int m_pulseWidth;
    std::array<int, 8> m_padLeft{};
    double m_lastVel = 0.0;
    const double *m_pChannel = nullptr;
    std::array<const double *, 8> m_pNotes{};
    float *m_outVel = nullptr;
    std::array<float *, 8> m_outTrigs{};
    std::array<double *, 8> m_ledPads{};
};

// ---------------------------------------------------------------------------
// MIDI OUT - CV/Gate/Velocity to ALSA MIDI Output Note Generator
// ---------------------------------------------------------------------------
class MidiOutModule : public CoreModuleBase {
public:
    MidiOutModule(const UiContract &ui, int sr, int bs)
        : CoreModuleBase(QStringLiteral("midi-out"), ui, false, sr, bs) {}

    void setMidiService(MidiService *midi) override { m_midi = midi; }

    void process() override {
        const int ch = static_cast<int>(clampVal(std::round(param(QStringLiteral("channel"))), 1.0, 16.0)) - 1;
        const float *pitch = m_inputs[QStringLiteral("pitch")].data();
        const float *gate = m_inputs[QStringLiteral("gate")].data();
        const float *vel = m_inputs[QStringLiteral("velocity")].data();

        for (int i = 0; i < m_blockSize; ++i) {
            const bool gHigh = std::isfinite(gate[i]) && gate[i] >= 1.0f;
            if (gHigh && !m_lastGate) {
                const int note = std::clamp(static_cast<int>(std::llround(60.0 + finiteOr(pitch[i]) * 12.0)), 0, 127);
                const int v = std::clamp(static_cast<int>(std::llround((clampVal(finiteOr(vel[i], 10.0), 0.0, 10.0) / 10.0) * 127.0)), 1, 127);
                if (m_midi)
                    m_midi->enqueueOutputNote(ch, note, v, true);
                m_activeNote = note;
                m_activeCh = ch;
            } else if (!gHigh && m_lastGate && m_activeNote >= 0) {
                if (m_midi)
                    m_midi->enqueueOutputNote(m_activeCh, m_activeNote, 0, false);
                m_activeNote = -1;
            }
            m_lastGate = gHigh;
        }
        m_leds[QStringLiteral("gate")] = m_lastGate ? 1.0 : 0.0;
    }

    void reset() override {
        resetBaseBuffers();
        if (m_midi && m_activeNote >= 0)
            m_midi->enqueueOutputNote(m_activeCh, m_activeNote, 0, false);
        m_activeNote = -1;
        m_lastGate = false;
    }

private:
    MidiService *m_midi = nullptr;
    int m_activeNote = -1;
    int m_activeCh = 0;
    bool m_lastGate = false;
};

} // namespace

void appendMidiModules(QList<ModuleDefinition> &out) {
    // MIDI-CV
    {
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

    // MIDI-4
    {
        UiContract ui;
        ui.leds = {QStringLiteral("v1"), QStringLiteral("v2"), QStringLiteral("v3"), QStringLiteral("v4")};
        ui.knobs = {
            makeKnob(QStringLiteral("channel"), QStringLiteral("Chan"), 0.0, 15.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("transpose"), QStringLiteral("Trans"), -24.0, 24.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("bendRange"), QStringLiteral("Bend"), 0.0, 12.0, 2.0, 1.0, true),
            makeKnob(QStringLiteral("mode"), QStringLiteral("Mode"), 0.0, 2.0, 0.0, 1.0, true),
        };
        ui.outputs = {
            makePort(QStringLiteral("pitch1"), QStringLiteral("P1"), SignalType::Cv, false, -8.0, 103.0 / 12.0),
            makePort(QStringLiteral("gate1"), QStringLiteral("G1"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("pitch2"), QStringLiteral("P2"), SignalType::Cv, false, -8.0, 103.0 / 12.0),
            makePort(QStringLiteral("gate2"), QStringLiteral("G2"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("pitch3"), QStringLiteral("P3"), SignalType::Cv, false, -8.0, 103.0 / 12.0),
            makePort(QStringLiteral("gate3"), QStringLiteral("G3"), SignalType::Gate, false, 0.0, 10.0),
            makePort(QStringLiteral("pitch4"), QStringLiteral("P4"), SignalType::Cv, false, -8.0, 103.0 / 12.0),
            makePort(QStringLiteral("gate4"), QStringLiteral("G4"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("midi-4");
        def.name = QStringLiteral("MIDI-4");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("midi");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<Midi4Module>(ui, sr, bs); };
        out.append(def);
    }

    // MIDI-CC
    {
        UiContract ui;
        ui.leds = {QStringLiteral("active")};
        ui.knobs = {
            makeKnob(QStringLiteral("channel"), QStringLiteral("Chan"), 0.0, 15.0, 0.0, 1.0, true),
            makeKnob(QStringLiteral("cc1"), QStringLiteral("CC1"), 0.0, 127.0, 1.0, 1.0, true),
            makeKnob(QStringLiteral("cc2"), QStringLiteral("CC2"), 0.0, 127.0, 7.0, 1.0, true),
            makeKnob(QStringLiteral("cc3"), QStringLiteral("CC3"), 0.0, 127.0, 74.0, 1.0, true),
            makeKnob(QStringLiteral("cc4"), QStringLiteral("CC4"), 0.0, 127.0, 71.0, 1.0, true),
        };
        ui.outputs = {
            makePort(QStringLiteral("cv1"), QStringLiteral("CV1"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("cv2"), QStringLiteral("CV2"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("cv3"), QStringLiteral("CV3"), SignalType::Cv, false, 0.0, 10.0),
            makePort(QStringLiteral("cv4"), QStringLiteral("CV4"), SignalType::Cv, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("midi-cc");
        def.name = QStringLiteral("MIDI-CC");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("midi");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MidiCcModule>(ui, sr, bs); };
        out.append(def);
    }

    // M-CLK
    {
        UiContract ui;
        ui.leds = {QStringLiteral("clock"), QStringLiteral("run")};
        ui.knobs = {
            makeKnob(QStringLiteral("division"), QStringLiteral("Div"), 0.0, 7.0, 2.0, 1.0),
        };
        ui.outputs = {
            makePort(QStringLiteral("clock"), QStringLiteral("Clk"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("reset"), QStringLiteral("Rst"), SignalType::Trigger, false, 0.0, 10.0),
            makePort(QStringLiteral("run"), QStringLiteral("Run"), SignalType::Gate, false, 0.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("midi-clk");
        def.name = QStringLiteral("M-CLK");
        def.hp = 2;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("midi");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MidiClkModule>(ui, sr, bs); };
        out.append(def);
    }

    // MIDI-DRUM
    {
        UiContract ui;
        for (int p = 1; p <= 8; ++p)
            ui.leds.append(QStringLiteral("pad%1").arg(p));
        static constexpr int kDefaultNotes[8] = {36, 38, 42, 46, 41, 47, 39, 51};
        static const char *kLabels[8] = {"Kick", "Snr", "CHat", "OHat", "LTom", "MTom", "Clap", "Ride"};
        ui.knobs.append(makeKnob(QStringLiteral("channel"), QStringLiteral("Chan"), 0.0, 16.0, 0.0, 1.0, true));
        for (int p = 0; p < 8; ++p) {
            ui.knobs.append(makeKnob(QStringLiteral("note%1").arg(p + 1), QStringLiteral("N%1").arg(p + 1),
                                     0.0, 127.0, static_cast<double>(kDefaultNotes[p]), 1.0, true));
            ui.outputs.append(makePort(QStringLiteral("trig%1").arg(p + 1), QLatin1String(kLabels[p]),
                                       SignalType::Trigger, false, 0.0, 10.0));
        }
        ui.outputs.append(makePort(QStringLiteral("velocity"), QStringLiteral("Vel"), SignalType::Cv, false, 0.0, 10.0));

        ModuleDefinition def;
        def.id = QStringLiteral("midi-drum");
        def.name = QStringLiteral("MIDI-DRUM");
        def.hp = 4;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("midi");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MidiDrumModule>(ui, sr, bs); };
        out.append(def);
    }

    // MIDI OUT
    {
        UiContract ui;
        ui.leds = {QStringLiteral("gate")};
        ui.knobs = {
            makeKnob(QStringLiteral("channel"), QStringLiteral("Chan"), 1.0, 16.0, 1.0, 1.0),
        };
        ui.inputs = {
            makePort(QStringLiteral("pitch"), QStringLiteral("Pitch"), SignalType::Cv, true, -5.0, 5.58333333, 0.0),
            makePort(QStringLiteral("gate"), QStringLiteral("Gate"), SignalType::Gate, true, 0.0, 10.0, 0.0),
            makePort(QStringLiteral("velocity"), QStringLiteral("Vel"), SignalType::Cv, true, 0.0, 10.0, 10.0),
        };

        ModuleDefinition def;
        def.id = QStringLiteral("midi-out");
        def.name = QStringLiteral("MIDI OUT");
        def.hp = 3;
        def.colorToken = QStringLiteral("module-color-eleven");
        def.category = QStringLiteral("midi");
        def.ui = ui;
        def.createDsp = [ui](int sr, int bs) { return std::make_unique<MidiOutModule>(ui, sr, bs); };
        out.append(def);
    }
}

} // namespace eurorack
