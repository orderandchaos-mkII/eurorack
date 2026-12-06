#include <sndfile.h>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "mcpserver.h"
#include "mprisservice.h"
#include "patchscript.h"
#include "rackgraphics.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    QDirIterator dirIt(folder, {"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files, QDirIterator::Subdirectories);
    while (dirIt.hasNext()) {
        const QFileInfo info(dirIt.next());
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class EurorackTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        eurorack::registerRackQmlTypes();
    }

    void pluginRegistryValidatesContractsAtomically() {
        eurorack::PluginRegistry registry;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(registry, &err), qPrintable(err));
        QCOMPARE(registry.allModuleIds().size(), 94);
        QCOMPARE(registry.pluginForModule("vco"), QString("core"));
        QCOMPARE(registry.pluginForModule("midi-cv"), QString("core"));

        // Invalid plugin: second module has normal voltage outside [min, max].
        // Atomic registration must reject the entire plugin, leaving neither module registered.
        eurorack::PluginManifest bad;
        bad.id = QStringLiteral("bad-plugin");
        bad.name = QStringLiteral("Bad Plugin");
        bad.version = QStringLiteral("1.0.0");

        class DummyDsp : public eurorack::DspModule {
        public:
            DummyDsp(int sr, int bs) : DspModule(sr, bs), m_in(bs, 0.0f), m_out(bs, 0.0f) {}
            QString typeId() const override { return QStringLiteral("good-one"); }
            void process() override {}
            void reset() override {}
            void setParam(const QString &, double) override {}
            double param(const QString &) const override { return 0.0; }
            bool hasParam(const QString &) const override { return false; }
            QHash<QString, double> allParams() const override { return {}; }
            float *inputBuffer(const QString &p) override { return p == "in" ? m_in.data() : nullptr; }
            int inputBufferLength(const QString &p) const override { return p == "in" ? static_cast<int>(m_in.size()) : 0; }
            const float *outputBuffer(const QString &p) const override { return p == "out" ? m_out.data() : nullptr; }
            int outputBufferLength(const QString &p) const override { return p == "out" ? static_cast<int>(m_out.size()) : 0; }
            std::vector<float> m_in, m_out;
        };

        eurorack::ModuleDefinition goodMod;
        goodMod.id = QStringLiteral("good-one");
        goodMod.name = QStringLiteral("GOOD");
        goodMod.hp = 4;
        goodMod.category = QStringLiteral("utility");
        goodMod.ui.inputs = {{QStringLiteral("in"), QStringLiteral("In"), QStringLiteral("in"),
                              eurorack::SignalType::Audio, -5.0, 5.0, 0.0, true}};
        goodMod.ui.outputs = {{QStringLiteral("out"), QStringLiteral("Out"), QStringLiteral("out"),
                               eurorack::SignalType::Audio, -5.0, 5.0, 0.0, true}};
        goodMod.createDsp = [](int sr, int bs) { return std::make_unique<DummyDsp>(sr, bs); };

        eurorack::ModuleDefinition badMod = goodMod;
        badMod.id = QStringLiteral("bad-two");
        badMod.ui.inputs[0].normalVoltage = 9.0; // Exceeds maxVoltage 5.0

        bad.modules = {goodMod, badMod};
        QVERIFY(!registry.registerPlugin(bad, &err));
        QVERIFY(!registry.hasModule("good-one"));
        QVERIFY(!registry.hasModule("bad-two"));
        QVERIFY(!registry.plugin("bad-plugin"));
    }

    void customPluginRegistersProcessesAndUnregisters() {
        Backend backend(nullptr, false);

        class GainDsp : public eurorack::DspModule {
        public:
            GainDsp(int sr, int bs) : DspModule(sr, bs), m_in(bs, 0.0f), m_out(bs, 0.0f) {}
            QString typeId() const override { return QStringLiteral("boost"); }
            void process() override {
                for (int i = 0; i < m_blockSize; ++i)
                    m_out[static_cast<size_t>(i)] = static_cast<float>(eurorack::softLimitVoltage(m_in[static_cast<size_t>(i)] * m_drive, 5.0));
            }
            void reset() override {
                std::fill(m_in.begin(), m_in.end(), 0.0f);
                std::fill(m_out.begin(), m_out.end(), 0.0f);
            }
            void setParam(const QString &id, double v) override {
                if (id == QStringLiteral("drive"))
                    m_drive = eurorack::clampVal(v, 0.0, 2.0);
            }
            double param(const QString &id) const override { return id == QStringLiteral("drive") ? m_drive : 0.0; }
            bool hasParam(const QString &id) const override { return id == QStringLiteral("drive"); }
            QHash<QString, double> allParams() const override { return {{QStringLiteral("drive"), m_drive}}; }
            float *inputBuffer(const QString &p) override { return p == QStringLiteral("in") ? m_in.data() : nullptr; }
            int inputBufferLength(const QString &p) const override { return p == QStringLiteral("in") ? static_cast<int>(m_in.size()) : 0; }
            const float *outputBuffer(const QString &p) const override { return p == QStringLiteral("out") ? m_out.data() : nullptr; }
            int outputBufferLength(const QString &p) const override { return p == QStringLiteral("out") ? static_cast<int>(m_out.size()) : 0; }
            double m_drive = 1.5;
            std::vector<float> m_in, m_out;
        };

        eurorack::PluginManifest custom;
        custom.id = QStringLiteral("custom-fx");
        custom.name = QStringLiteral("Custom FX");
        custom.version = QStringLiteral("0.2.0");
        custom.patchVersion = 2;

        eurorack::ModuleDefinition boostDef;
        boostDef.id = QStringLiteral("boost");
        boostDef.name = QStringLiteral("BOOST");
        boostDef.hp = 2;
        boostDef.category = QStringLiteral("effect");
        boostDef.ui.knobs = {{QStringLiteral("drive"), QStringLiteral("Drive"), QStringLiteral("drive"),
                              eurorack::ControlKind::Knob, 0.0, 2.0, 1.5, 0.0, {}, {}, false}};
        boostDef.ui.inputs = {{QStringLiteral("in"), QStringLiteral("In"), QStringLiteral("in"),
                               eurorack::SignalType::Audio, -5.0, 5.0, 0.0, true}};
        boostDef.ui.outputs = {{QStringLiteral("out"), QStringLiteral("Out"), QStringLiteral("out"),
                                eurorack::SignalType::Audio, -5.0, 5.0, 0.0, true}};
        boostDef.createDsp = [](int sr, int bs) { return std::make_unique<GainDsp>(sr, bs); };
        custom.modules = {boostDef};

        QString err;
        QVERIFY2(backend.pluginRegistry().registerPlugin(custom, &err), qPrintable(err));
        QCOMPARE(backend.plugins().size(), 2);

        // Build patch with core VCO + custom BOOST + core OUT.
        QVERIFY(backend.loadFactoryPatch(4)); // Empty Rack (out_1)
        const QString vcoId = backend.addModule("vco");
        const QString boostId = backend.addModule("boost");
        QVERIFY(!vcoId.isEmpty() && !boostId.isEmpty());
        QVERIFY(backend.connectCable(vcoId, "triangle", boostId, "in"));
        QVERIFY(backend.connectCable(boostId, "out", "out_1", "L"));
        QVERIFY(backend.connectCable(boostId, "out", "out_1", "R"));

        // Verify audio renders cleanly through the custom plugin module.
        std::vector<float> stereo(512 * 2, 0.0f);
        backend.renderOfflineFrames(stereo.data(), 512);
        float maxAmp = 0.0f;
        for (float s : stereo) {
            QVERIFY(std::isfinite(s));
            QVERIFY(s >= -1.0f && s <= 1.0f);
            maxAmp = std::max(maxAmp, std::abs(s));
        }
        QVERIFY(maxAmp > 0.1f);

        // Verify Patch Schema v3 records both "core": 1 and "custom-fx": 2.
        const QJsonObject patchObj = QJsonDocument::fromJson(backend.serializePatchJson()).object();
        QCOMPARE(patchObj.value("version").toInt(), 3);
        const QJsonObject pluginsObj = patchObj.value("plugins").toObject();
        QCOMPARE(pluginsObj.value("core").toInt(), 1);
        QCOMPARE(pluginsObj.value("custom-fx").toInt(), 2);

        // Unregistering while boost is active must fail.
        QVERIFY(!backend.pluginRegistry().unregisterPlugin("custom-fx", {"vco", "boost", "out"}, &err));
        QVERIFY(backend.removeModule(boostId));
        QVERIFY2(backend.pluginRegistry().unregisterPlugin("custom-fx", {"vco", "out"}, &err), qPrintable(err));
        QCOMPARE(backend.plugins().size(), 1);
    }

    void dspModulesProduceExpectedAudioAndFeedbackIsSafe() {
        Backend backend(nullptr, false);
        QCOMPARE(backend.moduleCount(), 7);
        QCOMPARE(backend.cableCount(), 9);

        // Render enough frames (~370 ms at 44.1 kHz) for the ~4 Hz clock to trigger SEQ -> ADSR -> VCF/VCA -> OUT.
        std::vector<float> stereo(16384 * 2, 0.0f);
        backend.renderOfflineFrames(stereo.data(), 16384);
        backend.refreshTelemetryNow();

        float maxAmp = 0.0f;
        for (float s : stereo) {
            QVERIFY(std::isfinite(s));
            QVERIFY(s >= -1.0f && s <= 1.0f);
            maxAmp = std::max(maxAmp, std::abs(s));
        }
        QVERIFY2(maxAmp > 0.05f, "Default Sequenced Voice patch should produce audible signal");

        // Self-feedback (VCO triangle -> VCO fm) compiles cleanly with 1-block delay.
        QVERIFY(backend.connectCable("vco_1", "triangle", "vco_1", "fm"));
        std::vector<float> fbStereo(1024 * 2, 0.0f);
        backend.renderOfflineFrames(fbStereo.data(), 1024);
        for (float s : fbStereo)
            QVERIFY(std::isfinite(s));

        // Duplicate input connection is rejected without breaking the rack.
        QVERIFY(!backend.connectCable("vco_1", "pulse", "vcf_1", "audio"));
        QVERIFY(!backend.errorMessage().isEmpty());
    }

    void patchSchemaV3RoundTripAndDirtyTracking() {
        QTemporaryDir dir;
        Backend backend(nullptr, false);
        QVERIFY(!backend.dirty());

        // Edit a parameter -> dirty becomes true; undo -> dirty returns to false!
        QVERIFY(backend.setModuleParam("vcf_1", "cutoff", 0.72, true));
        QVERIFY(backend.dirty());
        QVERIFY(backend.canUndo());
        QVERIFY(backend.undo());
        QVERIFY(!backend.dirty());
        QVERIFY(backend.canRedo());
        QVERIFY(backend.redo());
        QVERIFY(backend.dirty());

        // Atomic QSaveFile save clears dirty and round-trips through loadPatchFromFile.
        const QString path = dir.filePath("test-patch.json");
        QVERIFY(backend.savePatchToFile(path));
        QVERIFY(!backend.dirty());

        Backend reloaded(nullptr, false);
        QVERIFY(reloaded.loadPatchFromFile(path));
        QCOMPARE(reloaded.moduleCount(), backend.moduleCount());
        QCOMPARE(reloaded.cableCount(), backend.cableCount());
        QVERIFY(!reloaded.dirty());

        // Invalid schema version or missing plugin rejects cleanly without altering the rack.
        const int beforeMods = reloaded.moduleCount();
        QString loadErr;
        QVERIFY(!reloaded.loadPatchJson(R"({"version": 2, "plugins": {"core": 1}, "modules": [], "params": {}, "cables": []})",
                                        {}, {}, &loadErr));
        QCOMPARE(reloaded.moduleCount(), beforeMods);
        QVERIFY(!reloaded.loadPatchJson(R"({"version": 3, "plugins": {"missing-pack": 1}, "modules": [], "params": {}, "cables": []})",
                                        {}, {}, &loadErr));
        QCOMPARE(reloaded.moduleCount(), beforeMods);
    }

    void patchScriptRoundTripsAndParsesEurorackJsCode() {
        Backend backend(nullptr, false);

        // Export current rack to canonical eurorack-js Patch Script code.
        const QString code = backend.patchCode();
        QVERIFY(code.startsWith("patch()\n"));
        QVERIFY(code.contains(".module(\"clk\", \"clk_1\""));
        QVERIFY(code.contains(".connect(\"clk_1.clock\", \"seq_1.clock\")"));

        // Re-apply the formatted script into a clean rack and verify exact state equivalence.
        Backend target(nullptr, false);
        QVERIFY(target.loadFactoryPatch(4)); // Empty Rack
        QCOMPARE(target.moduleCount(), 1);
        QVERIFY(target.applyPatchScript(code));
        QCOMPARE(target.moduleCount(), backend.moduleCount());
        QCOMPARE(target.cableCount(), backend.cableCount());
        QVERIFY(!target.scriptHasError());

        // Evaluate imperative eurorack-js Patch Script using add(), set(), port(), and row 2 placement.
        const QString browserScript = R"JS(
            const rack = patch();
            const clk = rack.add("clk", { rate: 0.42 }, { row: 1 });
            const vco = rack.add("vco", { coarse: 0.35 }, { row: 1 });
            const env = rack.add("adsr", {}, { row: 2 });
            rack.set(env, { attack: 0.05, release: 0.45 });
            const vca = rack.add("vca", { ch1Gain: 0.9 }, { row: 2 });
            const out = rack.add("out", { volume: 0.7 }, { row: 2 });
            rack.connect(rack.port(clk, "clock"), rack.port(env, "gate"));
            rack.connect(vco + ".ramp", vca + ".ch1In");
            rack.connect(env + ".env", vca + ".ch1CV");
            rack.connect(vca + ".ch1Out", out + ".L");
            rack.connect(vca + ".ch1Out", out + ".R");
        )JS";
        QVERIFY(target.applyPatchScript(browserScript));
        QCOMPARE(target.moduleCount(), 5);
        QCOMPARE(target.cableCount(), 5);
        QCOMPARE(target.rowCount(), 2);

        // Verify invalid script (unknown module or bad port) fails cleanly without breaking rack.
        QVERIFY(!target.applyPatchScript("patch().module('nonexistent', 'x')"));
        QVERIFY(target.scriptHasError());
        QCOMPARE(target.moduleCount(), 5);

        // Loading a .js patch script file directly works too.
        QTemporaryDir dir;
        const QString jsPath = dir.filePath("shared.js");
        QVERIFY(write(jsPath, browserScript.toUtf8()));
        QVERIFY(target.loadPatchFromFile(jsPath));
        QCOMPARE(target.moduleCount(), 5);
        QVERIFY(!target.dirty());
    }

    void midiCvDspAndMidiLearnWorkEndToEnd() {
        Backend backend(nullptr, false);
        // Load MIDI Synth factory patch (index 3: MIDI-CV -> VCO -> VCF -> VCA -> OUT + ADSR).
        QVERIFY(backend.loadFactoryPatch(3));
        QCOMPARE(backend.moduleCount(), 6);

        // Before any note is pressed, output is silent.
        std::vector<float> silentBuf(512 * 2, 0.0f);
        backend.renderOfflineFrames(silentBuf.data(), 512);
        float silentPeak = 0.0f;
        for (float s : silentBuf)
            silentPeak = std::max(silentPeak, std::abs(s));
        QVERIFY(silentPeak < 0.01f);

        // Trigger MIDI Note On (C4 = 60, vel 120) -> MIDI-CV gates ADSR & pitches VCO -> audible sound!
        backend.midiService().injectNoteOn(0, 60, 120);
        std::vector<float> activeBuf(2048 * 2, 0.0f);
        backend.renderOfflineFrames(activeBuf.data(), 2048);
        float activePeak = 0.0f;
        for (float s : activeBuf)
            activePeak = std::max(activePeak, std::abs(s));
        QVERIFY2(activePeak > 0.05f, "MIDI-CV NoteOn should trigger audible voice");

        // MIDI Learn: arm learning on vcf_1.cutoff, send CC 74 -> maps and updates cutoff live.
        backend.setMidiLearnActive(true);
        backend.setMidiLearnTarget("vcf_1.cutoff");
        backend.midiService().injectControlChange(0, 74, 127);
        QVERIFY(!backend.midiLearnActive());
        QVERIFY(backend.midiMappings().contains("0:74"));
        QCOMPARE(backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble(), 1.0);

        // Verify MIDI mapping persists through Patch Script export & re-import!
        const QString code = backend.patchCode();
        QVERIFY(code.contains(".midi(\"0:74\""));
        Backend restored(nullptr, false);
        QVERIFY(restored.applyPatchScript(code));
        QVERIFY(restored.midiMappings().contains("0:74"));
    }

    void dspGroundworkUtilitiesWork() {
        // Oversampler2x preserves DC unity gain after its 24-sample halfband FIR latency.
        eurorack::Oversampler2x os;
        double last = 0.0;
        for (int i = 0; i < 64; ++i) {
            const double even = os.up(1.0);
            last = os.down(even, os.odd);
        }
        QVERIFY2(std::abs(last - 1.0) < 1e-4, "Oversampler2x DC response should be unity");

        // Pcg32 is deterministic for identical seeds and respects bounded().
        eurorack::Pcg32 rngA(42);
        eurorack::Pcg32 rngB(42);
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(rngA.nextUint32(), rngB.nextUint32());
            const uint32_t bA = rngA.bounded(7);
            const uint32_t bB = rngB.bounded(7);
            QCOMPARE(bA, bB);
            QVERIFY(bA < 7u);
        }

        // linearCircularRead wraps cleanly across negative and past-end indices.
        const float ring[4] = {0.0f, 1.0f, 2.0f, 3.0f};
        QCOMPARE(eurorack::linearCircularRead(ring, 4, 1.5), 1.5);
        QCOMPARE(eurorack::linearCircularRead(ring, 4, 3.5), 1.5);
        QCOMPARE(eurorack::linearCircularRead(ring, 4, -0.5), 1.5);
    }

    void mprisPlayPauseControlsPlayback() {
        Backend backend(nullptr, false);
        MprisService mpris(&backend, nullptr, false);
        QVERIFY(mpris.playerAdaptor() != nullptr);
        QCOMPARE(mpris.playerAdaptor()->playbackStatus(), QStringLiteral("Stopped"));
        QCOMPARE(mpris.playerAdaptor()->metadata().value("xesam:title").toString(), backend.patchName());

        mpris.playerAdaptor()->PlayPause();
        QVERIFY(backend.playing());
        QCOMPARE(mpris.playerAdaptor()->playbackStatus(), QStringLiteral("Playing"));

        mpris.playerAdaptor()->PlayPause();
        QVERIFY(!backend.playing());
        QCOMPARE(mpris.playerAdaptor()->playbackStatus(), QStringLiteral("Stopped"));

        mpris.playerAdaptor()->Play();
        QVERIFY(backend.playing());
        mpris.playerAdaptor()->Stop();
        QVERIFY(!backend.playing());
    }

    void studioAudioHighAdsrDecayReleaseHasNoCrackles() {
        Backend backend(nullptr, false);
        QCOMPARE(backend.sampleRate(), 48000);

        auto verifySmoothAtRate = [&](int sr) {
            QVERIFY(backend.setSampleRate(sr));
            QCOMPARE(backend.sampleRate(), sr);

            // Sweep ADSR decay & release up toward 0.95 while continuously pushing lock-free
            // param edits every 128-sample block (simulating aggressive live knob dragging).
            const int totalBlocks = (sr * 2) / eurorack::kBlockSize;
            std::vector<float> block(static_cast<size_t>(eurorack::kBlockSize) * 2, 0.0f);
            float prevL = 0.0f;
            float maxAmp = 0.0f;
            float maxDelta = 0.0f;
            for (int b = 0; b < totalBlocks; ++b) {
                const double t = static_cast<double>(b) / static_cast<double>(totalBlocks);
                backend.setModuleParam("adsr_1", "decay", 0.35 + 0.60 * t, false);
                backend.setModuleParam("adsr_1", "release", 0.25 + 0.70 * t, false);
                backend.renderOfflineFrames(block.data(), eurorack::kBlockSize);
                for (int i = 0; i < eurorack::kBlockSize; ++i) {
                    const float l = block[static_cast<size_t>(i * 2)];
                    const float r = block[static_cast<size_t>(i * 2 + 1)];
                    QVERIFY(std::isfinite(l) && std::isfinite(r));
                    QVERIFY(l >= -1.0f && l <= 1.0f);
                    QVERIFY(r >= -1.0f && r <= 1.0f);
                    maxAmp = std::max(maxAmp, std::abs(l));
                    if (b > 0 || i > 0)
                        maxDelta = std::max(maxDelta, std::abs(l - prevL));
                    prevL = l;
                }
            }
            QVERIFY2(maxAmp > 0.1f, "Sustained ADSR voice must produce strong audible signal");
            QVERIFY2(maxDelta < 0.35f, qPrintable(QString("Detected abrupt sample discontinuity: %1").arg(maxDelta)));
        };

        verifySmoothAtRate(48000);
        verifySmoothAtRate(96000);
        QVERIFY(backend.setSampleRate(48000));
    }

    void diagnosticsSocketProbeAndAudioAnalysisWork() {
        Backend backend(nullptr, false);
        // Default Sequenced Voice patch is cleanly wired -> 0 connection issues.
        QCOMPARE(backend.debugIssueCount(), 0);

        // Adding an unwired VCO flags it as unconnected-module.
        const QString extraVco = backend.addModule("vco", 2);
        QVERIFY(!extraVco.isEmpty());
        QCOMPARE(backend.debugIssueCount(), 1);
        QCOMPARE(backend.debugIssues().first().toMap().value("code").toString(), QStringLiteral("unconnected-module"));
        QVERIFY(backend.removeModule(extraVco));
        QCOMPARE(backend.debugIssueCount(), 0);

        // Hover socket probe reports live voltages + RMS on vco_1.ramp after rendering audio.
        backend.setHoveredJack("vco_1", "ramp", true);
        QVERIFY(backend.socketProbeText().contains("vco_1.ramp"));
        std::vector<float> buf(512 * 2, 0.0f);
        backend.renderOfflineFrames(buf.data(), 512);
        backend.refreshTelemetryNow();
        QVERIFY2(backend.socketProbeText().contains("RMS"), qPrintable(backend.socketProbeText()));
        backend.clearHoveredJack();
        QVERIFY(backend.socketProbeText().isEmpty());

        // Native C++ Audio Analysis produces finite LUFS, peak, RMS, and FFT spectral metrics.
        const QVariantMap rep = backend.analyzeOfflineAudio(1.0);
        QCOMPARE(rep.value("sampleRate").toInt(), 48000);
        QCOMPARE(rep.value("frames").toInt(), 48000);
        QVERIFY(!rep.value("silent").toBool());
        QVERIFY(rep.value("peakDbfs").toDouble() > -30.0);
        QVERIFY(rep.value("integratedLufs").toDouble() > -60.0);
        QVERIFY(rep.value("spectralCentroidHz").toDouble() > 50.0);
        QVERIFY(!backend.analysisJson().isEmpty());
    }

    void mcpServerHandlesFullToolSuite() {
        QTemporaryDir dir;
        const QString sockPath = dir.filePath("eurorack-test.sock");
        Backend backend(nullptr, false);
        McpServer server(&backend, sockPath);
        QVERIFY(server.startListening());

        QLocalSocket client;
        client.connectToServer(sockPath);
        QVERIFY(client.waitForConnected(1000));

        auto rpc = [&](int id, const QString &method, const QJsonObject &params = {}) -> QJsonObject {
            QJsonObject req{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), id},
                {QStringLiteral("method"), method},
                {QStringLiteral("params"), params}
            };
            client.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + "\n");
            client.flush();
            QByteArray resp;
            QElapsedTimer t;
            t.start();
            while (!resp.contains('\n') && t.elapsed() < 3000) {
                QCoreApplication::processEvents();
                if (client.bytesAvailable() > 0)
                    resp.append(client.readAll());
                else
                    QTest::qWait(5);
            }
            return QJsonDocument::fromJson(resp.left(resp.indexOf('\n'))).object();
        };

        auto callTool = [&](int id, const QString &name, const QJsonObject &args = {}) -> QJsonObject {
            return rpc(id, QStringLiteral("tools/call"),
                       QJsonObject{{QStringLiteral("name"), name}, {QStringLiteral("arguments"), args}})
                .value(QStringLiteral("result"))
                .toObject()
                .value(QStringLiteral("structuredContent"))
                .toObject();
        };

        // 1. Initialize & tools/list
        const QJsonObject initResp = rpc(1, QStringLiteral("initialize"));
        QCOMPARE(initResp.value("result").toObject().value("serverInfo").toObject().value("name").toString(),
                 QStringLiteral("eurorack"));
        const QJsonArray tools = rpc(2, QStringLiteral("tools/list")).value("result").toObject().value("tools").toArray();
        QVERIFY(tools.size() >= 9);

        // 2. get_rack & describe_modules
        const QJsonObject rackInfo = callTool(3, QStringLiteral("get_rack"));
        const int rev = rackInfo.value("revision").toInt();
        QVERIFY(rev >= 1);
        QCOMPARE(rackInfo.value("rows").toArray().size(), 2);

        const QJsonObject desc = callTool(4, QStringLiteral("describe_modules"),
                                          QJsonObject{{QStringLiteral("types"), QJsonArray{QStringLiteral("vco"), QStringLiteral("vcf")}}});
        QCOMPARE(desc.value("modules").toArray().size(), 2);

        // 3. validate_script + apply_draft
        const QString script = R"JS(
            patch()
              .module("vco", "vco_1", { coarse: 0.45 })
              .module("vcf", "vcf_1", { cutoff: 0.5 })
              .module("out", "out_1", { volume: 0.7 })
              .connect("vco_1.ramp", "vcf_1.audio")
              .connect("vcf_1.lpf", "out_1.L")
              .connect("vcf_1.lpf", "out_1.R");
        )JS";
        const QJsonObject draft = callTool(5, QStringLiteral("validate_script"),
                                           QJsonObject{{QStringLiteral("source"), script},
                                                       {QStringLiteral("expectedRevision"), rev}});
        QVERIFY(draft.value("valid").toBool());
        const QString draftId = draft.value("draftId").toString();
        QVERIFY(!draftId.isEmpty());

        const QJsonObject applied = callTool(6, QStringLiteral("apply_draft"),
                                             QJsonObject{{QStringLiteral("draftId"), draftId},
                                                         {QStringLiteral("discardUnsavedChanges"), true}});
        QVERIFY(applied.value("applied").toBool());
        QCOMPARE(backend.moduleCount(), 3);
        const int rev2 = applied.value("revision").toInt();

        // 4. debug_rack, perform_controls, present_step, measure_audio
        const QJsonObject dbg = callTool(7, QStringLiteral("debug_rack"));
        QCOMPARE(dbg.value("issues").toArray().size(), 0);

        const QJsonObject perf = callTool(8, QStringLiteral("perform_controls"), QJsonObject{
            {QStringLiteral("expectedRevision"), rev2},
            {QStringLiteral("caption"), QStringLiteral("Opening filter cutoff")},
            {QStringLiteral("controls"), QJsonArray{
                QJsonObject{{QStringLiteral("moduleId"), QStringLiteral("vcf_1")},
                            {QStringLiteral("paramId"), QStringLiteral("cutoff")},
                            {QStringLiteral("value"), 0.82},
                            {QStringLiteral("durationSeconds"), 0.0}}
            }}
        });
        QCOMPARE(perf.value("scheduled").toInt(), 1);
        QCOMPARE(backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble(), 0.82);
        QCOMPARE(backend.agentCaption(), QStringLiteral("Opening filter cutoff"));

        const QJsonObject meas = callTool(9, QStringLiteral("measure_audio"), QJsonObject{
            {QStringLiteral("expectedRevision"), backend.rackRevision()},
            {QStringLiteral("durationSeconds"), 0.5}
        });
        QVERIFY(!meas.value("report").toObject().value("silent").toBool());
        QVERIFY(backend.agentActivity().size() >= 7);

        // 5. Real-user live-patching tools: new_rack, add_module, connect_cable, probe_socket,
        //    disconnect_cable, remove_module, edit_spacer, save_patch
        const QJsonObject nr = callTool(10, QStringLiteral("new_rack"), QJsonObject{
            {QStringLiteral("rows"), 3},
            {QStringLiteral("patchName"), QStringLiteral("Live Test")}
        });
        QCOMPARE(nr.value("rowCount").toInt(), 3);
        QCOMPARE(backend.moduleCount(), 0);

        const QJsonObject mVco = callTool(11, QStringLiteral("add_module"), QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("vco")},
            {QStringLiteral("row"), 1},
            {QStringLiteral("params"), QJsonObject{{QStringLiteral("coarse"), 0.5}}}
        });
        const QString vcoId = mVco.value("moduleId").toString();
        QVERIFY(!vcoId.isEmpty());

        const QJsonObject mOut = callTool(12, QStringLiteral("add_module"), QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("out")},
            {QStringLiteral("row"), 3},
            {QStringLiteral("params"), QJsonObject{{QStringLiteral("volume"), 0.7}}}
        });
        const QString outId = mOut.value("moduleId").toString();
        QVERIFY(!outId.isEmpty());

        const QJsonObject c1 = callTool(13, QStringLiteral("connect_cable"), QJsonObject{
            {QStringLiteral("fromModule"), vcoId},
            {QStringLiteral("fromPort"), QStringLiteral("triangle")},
            {QStringLiteral("toModule"), outId},
            {QStringLiteral("toPort"), QStringLiteral("L")}
        });
        QVERIFY(c1.value("connected").toBool());
        QCOMPARE(backend.cableCount(), 1);

        const QJsonObject probe = callTool(14, QStringLiteral("probe_socket"), QJsonObject{
            {QStringLiteral("moduleId"), vcoId},
            {QStringLiteral("portId"), QStringLiteral("triangle")},
            {QStringLiteral("isOutput"), true},
            {QStringLiteral("samples"), 512}
        });
        QVERIFY(probe.value("valid").toBool());
        QVERIFY(probe.value("rmsV").toDouble() > 0.5);
        QCOMPARE(probe.value("nonFiniteCount").toInt(), 0);

        const QString savedPath = dir.filePath("saved/live-test.json");
        const QJsonObject saved = callTool(15, QStringLiteral("save_patch"), QJsonObject{
            {QStringLiteral("filePath"), savedPath}
        });
        QVERIFY(saved.value("saved").toBool());
        QVERIFY(QFileInfo::exists(savedPath));

        const QJsonObject disc = callTool(16, QStringLiteral("disconnect_cable"), QJsonObject{
            {QStringLiteral("toModule"), outId},
            {QStringLiteral("toPort"), QStringLiteral("L")}
        });
        QVERIFY(disc.value("disconnected").toBool());
        QCOMPARE(backend.cableCount(), 0);

        const QJsonObject rem = callTool(17, QStringLiteral("remove_module"), QJsonObject{
            {QStringLiteral("moduleId"), vcoId}
        });
        QVERIFY(rem.value("removed").toBool());
        QCOMPARE(backend.moduleCount(), 1);

        const QJsonObject loaded = callTool(18, QStringLiteral("load_patch"), QJsonObject{
            {QStringLiteral("filePath"), savedPath}
        });
        QVERIFY(loaded.value("loaded").toBool());
        QCOMPARE(loaded.value("moduleCount").toInt(), 2);
        QCOMPARE(loaded.value("cableCount").toInt(), 1);

        const QJsonObject insp = callTool(19, QStringLiteral("inspect_modules"), QJsonObject{
            {QStringLiteral("durationSeconds"), 1.5},
            {QStringLiteral("windows"), 3}
        });
        QCOMPARE(insp.value("windowCount").toInt(), 3);
        QVERIFY(insp.value("portCount").toInt() >= 2);
        QCOMPARE(insp.value("nonFinitePorts").toArray().size(), 0);

        // Regression test: edit_gate_velocity must activate cells[step] > 0 AND persist across save/load!
        callTool(20, QStringLiteral("new_rack"), QJsonObject{{QStringLiteral("rows"), 2}});
        const QString clkId = callTool(21, QStringLiteral("add_module"), QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("clk")},
            {QStringLiteral("params"), QJsonObject{{QStringLiteral("rate"), 0.38}}}
        }).value("moduleId").toString();
        const QString gsId = callTool(22, QStringLiteral("add_module"), QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("gate-seq")}
        }).value("moduleId").toString();
        const QString bdId = callTool(23, QStringLiteral("add_module"), QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("bd9")}
        }).value("moduleId").toString();
        const QString out2Id = callTool(24, QStringLiteral("add_module"), QJsonObject{
            {QStringLiteral("typeId"), QStringLiteral("out")}
        }).value("moduleId").toString();
        callTool(25, QStringLiteral("connect_cable"), QJsonObject{
            {QStringLiteral("fromModule"), clkId}, {QStringLiteral("fromPort"), QStringLiteral("clock")},
            {QStringLiteral("toModule"), gsId}, {QStringLiteral("toPort"), QStringLiteral("clock")}
        });
        callTool(26, QStringLiteral("connect_cable"), QJsonObject{
            {QStringLiteral("fromModule"), gsId}, {QStringLiteral("fromPort"), QStringLiteral("a")},
            {QStringLiteral("toModule"), bdId}, {QStringLiteral("toPort"), QStringLiteral("trig")}
        });
        callTool(27, QStringLiteral("connect_cable"), QJsonObject{
            {QStringLiteral("fromModule"), bdId}, {QStringLiteral("fromPort"), QStringLiteral("out")},
            {QStringLiteral("toModule"), out2Id}, {QStringLiteral("toPort"), QStringLiteral("L")}
        });
        callTool(270, QStringLiteral("connect_cable"), QJsonObject{
            {QStringLiteral("fromModule"), bdId}, {QStringLiteral("fromPort"), QStringLiteral("out")},
            {QStringLiteral("toModule"), out2Id}, {QStringLiteral("toPort"), QStringLiteral("R")}
        });
        callTool(28, QStringLiteral("edit_gate_velocity"), QJsonObject{
            {QStringLiteral("expectedRevision"), backend.rackRevision()},
            {QStringLiteral("moduleId"), gsId},
            {QStringLiteral("track"), QStringLiteral("A")},
            {QStringLiteral("step"), 1},
            {QStringLiteral("velocity"), 9.5}
        });
        const QString gsPath = dir.filePath("saved/gate-seq-persist.json");
        callTool(29, QStringLiteral("save_patch"), QJsonObject{{QStringLiteral("filePath"), gsPath}});
        callTool(30, QStringLiteral("load_patch"), QJsonObject{{QStringLiteral("filePath"), gsPath}});
        const QJsonObject gsInsp = callTool(31, QStringLiteral("inspect_modules"), QJsonObject{
            {QStringLiteral("durationSeconds"), 2.0},
            {QStringLiteral("windows"), 2}
        });
        QCOMPARE(gsInsp.value("deadPorts").toArray().size(), 0);

        // Verify AudioAnalysisReport distinguishes tonal harmony from white noise!
        {
            constexpr int kN = 48000;
            std::vector<float> toneL(kN), toneR(kN), noiseL(kN), noiseR(kN);
            uint32_t rng = 0x12345678u;
            for (int i = 0; i < kN; ++i) {
                const double t = static_cast<double>(i) / 48000.0;
                const double env = 0.5 + 0.5 * std::sin(2.0 * 3.14159265358979323846 * 2.0 * t);
                const float s = static_cast<float>(0.4 * env * (std::sin(2.0 * 3.14159265358979323846 * 220.0 * t)
                                                                + 0.6 * std::sin(2.0 * 3.14159265358979323846 * 330.0 * t)));
                toneL[static_cast<size_t>(i)] = s;
                toneR[static_cast<size_t>(i)] = s;
                rng = rng * 1664525u + 1013904223u;
                const float n = static_cast<float>((static_cast<double>(rng) / 2147483648.0) - 1.0) * 0.4f;
                noiseL[static_cast<size_t>(i)] = n;
                noiseR[static_cast<size_t>(i)] = n;
            }
            const auto repTone = eurorack::analyzeStereoAudio(toneL.data(), toneR.data(), kN, 48000);
            const auto repNoise = eurorack::analyzeStereoAudio(noiseL.data(), noiseR.data(), kN, 48000);
            QVERIFY(repTone.spectralFlatness < 0.08);
            QVERIFY(repTone.tonalityScore > 0.70);
            QVERIFY(repTone.rhythmicPulse > 0.30);
            QVERIFY(repNoise.spectralFlatness > 0.45);
            QVERIFY(repNoise.tonalityScore < 0.40);
            QVERIFY(repNoise.airRatio > 0.35);
        }
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/resources.qrc")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void wave1ModulesAndOctoTrunkRoutingWork() {
        eurorack::PluginRegistry reg;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(reg, &err), qPrintable(err));

        // 8 foundational + 17 Wave 1 modules = 25 built-in core modules (skipping kaputt).
        const QStringList wave1Ids = {
            "lfo", "quad-lfo", "ochd", "rnd", "envf",
            "mix", "atten", "slew", "mult", "mutes", "sh", "logic",
            "pwm", "ring", "quant", "octo-send", "octo-receive"
        };
        QCOMPARE(reg.allModuleDefinitions().size(), 94);
        for (const QString &id : wave1Ids) {
            const auto *def = reg.moduleDefinition(id);
            QVERIFY2(def != nullptr, qPrintable("Missing Wave 1 module: " + id));
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(dsp != nullptr);
            dsp->process();
            for (const eurorack::PortDef &outPort : def->ui.outputs) {
                const float *buf = dsp->outputBuffer(outPort.port);
                QVERIFY(buf != nullptr);
                for (int i = 0; i < eurorack::kBlockSize; ++i)
                    QVERIFY(std::isfinite(buf[i]));
            }
        }

        // Strict octo-link port validation: only octo-link <-> octo-link is legal.
        QString cableErr;
        QVERIFY(reg.validateCablePorts("octo-send", "link", "octo-receive", "link", nullptr, &cableErr));
        QVERIFY(!reg.validateCablePorts("octo-send", "link", "vca", "ch1In", nullptr, &cableErr));
        QVERIFY(!reg.validateCablePorts("vco", "ramp", "octo-receive", "link", nullptr, &cableErr));

        // Verify QUANT quantizes continuous 1V/Oct CV to C Major (scale=1) + fires 5V change trigger.
        {
            const auto *qDef = reg.moduleDefinition("quant");
            auto quant = qDef->createDsp(48000, eurorack::kBlockSize);
            quant->setParam("scale", 1.0); // major: {0,2,4,5,7,9,11}
            float *inCv = quant->inputBuffer("cv");
            // 1.1 semitones -> snaps to 2 semitones (D = 2/12 V)
            std::fill(inCv, inCv + eurorack::kBlockSize, static_cast<float>(1.1 / 12.0));
            quant->process();
            const float *outCv = quant->outputBuffer("cv");
            const float *outTrig = quant->outputBuffer("trigger");
            QVERIFY(std::abs(outCv[0] - static_cast<float>(2.0 / 12.0)) < 1e-4f);
            QCOMPARE(outTrig[0], 5.0f);
        }

        // Verify MULT normaling (in1 -> out2a when in2 unconnected) and LOGIC normaling (andA -> orA).
        {
            const auto *mDef = reg.moduleDefinition("mult");
            auto mult = mDef->createDsp(48000, eurorack::kBlockSize);
            float *in1 = mult->inputBuffer("in1");
            std::fill(in1, in1 + eurorack::kBlockSize, 3.25f);
            mult->process();
            QCOMPARE(mult->outputBuffer("out1a")[0], 3.25f);
            QCOMPARE(mult->outputBuffer("out2c")[0], 3.25f);

            const auto *lDef = reg.moduleDefinition("logic");
            auto logic = lDef->createDsp(48000, eurorack::kBlockSize);
            std::fill(logic->inputBuffer("andA"), logic->inputBuffer("andA") + eurorack::kBlockSize, 5.0f);
            std::fill(logic->inputBuffer("andB"), logic->inputBuffer("andB") + eurorack::kBlockSize, 0.0f);
            logic->process();
            QCOMPARE(logic->outputBuffer("and")[0], 0.0f);
            QCOMPARE(logic->outputBuffer("or")[0], 5.0f);
        }

        // Verify OCTO SEND -> OCTO RECEIVE zero-latency 8-lane trunk routing in RackEngine.
        {
            eurorack::RackEngine engine(&reg, nullptr, 48000, eurorack::kBlockSize);
            eurorack::RackTopology topo;
            eurorack::ModulePlacement lfo;
            lfo.id = "lfo_1";
            lfo.type = "lfo";
            lfo.row = 1;
            lfo.index = 0;
            lfo.params.insert("rateKnob", 0.9);
            lfo.params.insert("range", 1.0);
            eurorack::ModulePlacement tx;
            tx.id = "tx_1";
            tx.type = "octo-send";
            tx.row = 1;
            tx.index = 1;
            eurorack::ModulePlacement rx;
            rx.id = "rx_1";
            rx.type = "octo-receive";
            rx.row = 2;
            rx.index = 0;
            eurorack::ModulePlacement out;
            out.id = "out_1";
            out.type = "out";
            out.row = 2;
            out.index = 1;
            out.params.insert("volume", 1.0);
            topo.modules = {lfo, tx, rx, out};
            topo.cables = {
                {"lfo_1", "primary", "tx_1", "in3"},
                {"tx_1", "link", "rx_1", "link"},
                {"rx_1", "out3", "out_1", "L"},
                {"rx_1", "out3", "out_1", "R"},
            };
            QVERIFY2(engine.applyTopology(topo, &err), qPrintable(err));

            std::vector<float> buf(eurorack::kBlockSize * 2, 0.0f);
            double maxAbs = 0.0;
            for (int b = 0; b < 8; ++b) {
                engine.renderInterleaved(buf.data(), eurorack::kBlockSize);
                for (float s : buf) {
                    QVERIFY(std::isfinite(s));
                    maxAbs = std::max(maxAbs, static_cast<double>(std::abs(s)));
                }
            }
            QVERIFY2(maxAbs > 0.05, "Expected LFO signal routed across OCTO lane 3 to reach OUT");
        }
    }

    void wave2SourcesFiltersAndComplexModWork() {
        eurorack::PluginRegistry reg;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(reg, &err), qPrintable(err));

        const QStringList wave2Ids = {
            "func", "chaos", "cmp2", "matrix",
            "nse", "wavetable", "complex-vco", "ensemble-vco", "pluck", "drone-voice",
            "analog-vcf", "dj-filter", "lpg", "formant", "resbank"
        };
        for (const QString &id : wave2Ids) {
            const auto *def = reg.moduleDefinition(id);
            QVERIFY2(def != nullptr, qPrintable("Missing Wave 1b/2 module: " + id));
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(dsp != nullptr);
            for (int b = 0; b < 4; ++b)
                dsp->process();
            for (const eurorack::PortDef &outPort : def->ui.outputs) {
                const float *buf = dsp->outputBuffer(outPort.port);
                QVERIFY(buf != nullptr);
                for (int i = 0; i < eurorack::kBlockSize; ++i)
                    QVERIFY(std::isfinite(buf[i]));
            }
        }

        // Verify PLUCK responds to a rising trigger with audible decaying energy.
        {
            auto pluck = reg.moduleDefinition("pluck")->createDsp(48000, eurorack::kBlockSize);
            float *trig = pluck->inputBuffer("trigger");
            trig[0] = 5.0f;
            pluck->process();
            trig[0] = 0.0f;
            double pk = 0.0;
            for (int b = 0; b < 8; ++b) {
                pluck->process();
                const float *o = pluck->outputBuffer("out");
                for (int i = 0; i < eurorack::kBlockSize; ++i)
                    pk = std::max(pk, std::abs(static_cast<double>(o[i])));
            }
            QVERIFY2(pk > 0.1, "Expected PLUCK strike to ring audibly");
        }

        // Verify RESBANK responds to strum trigger across odd/even/mix outputs.
        {
            auto res = reg.moduleDefinition("resbank")->createDsp(48000, eurorack::kBlockSize);
            float *strum = res->inputBuffer("strum");
            strum[0] = 5.0f;
            res->process();
            strum[0] = 0.0f;
            double pk = 0.0;
            for (int b = 0; b < 8; ++b) {
                res->process();
                const float *m = res->outputBuffer("mix");
                for (int i = 0; i < eurorack::kBlockSize; ++i)
                    pk = std::max(pk, std::abs(static_cast<double>(m[i])));
            }
            QVERIFY2(pk > 0.05, "Expected RESBANK strum to resonate");
        }

        // Verify CMP2 dual window comparator + logic outputs.
        {
            auto cmp = reg.moduleDefinition("cmp2")->createDsp(48000, eurorack::kBlockSize);
            cmp->setParam("shift1", 0.0);
            cmp->setParam("size1", 2.0); // [-1, +1]
            std::fill(cmp->inputBuffer("in1"), cmp->inputBuffer("in1") + eurorack::kBlockSize, 0.5f);
            cmp->process();
            QCOMPARE(cmp->outputBuffer("out1")[0], 10.0f);
            QCOMPARE(cmp->outputBuffer("not1")[0], 0.0f);
            QCOMPARE(cmp->outputBuffer("and")[0], 10.0f); // in2 normals to in1 -> inside [-2.5,+2.5]
        }
    }

    void wave3ClocksSequencersAndGateVelocityWork() {
        eurorack::PluginRegistry reg;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(reg, &err), qPrintable(err));
        QCOMPARE(reg.allModuleDefinitions().size(), 94);

        const QStringList wave3Ids = {
            "div", "swing", "burst", "gate-delay", "cascade",
            "arp", "euclid", "turing", "seq-switch", "prob-seq", "gate-seq", "changes", "refrain"
        };
        for (const QString &id : wave3Ids) {
            const auto *def = reg.moduleDefinition(id);
            QVERIFY2(def != nullptr, qPrintable("Missing Wave 3 module: " + id));
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(dsp != nullptr);
            for (int b = 0; b < 4; ++b)
                dsp->process();
            for (const eurorack::PortDef &outPort : def->ui.outputs) {
                const float *buf = dsp->outputBuffer(outPort.port);
                QVERIFY(buf != nullptr);
                for (int i = 0; i < eurorack::kBlockSize; ++i)
                    QVERIFY(std::isfinite(buf[i]));
            }
        }

        // Verify EUCLID produces exact 3 hits in 8 steps.
        {
            auto euc = reg.moduleDefinition("euclid")->createDsp(48000, eurorack::kBlockSize);
            euc->setParam("length", 8.0);
            euc->setParam("hits", 3.0);
            euc->setParam("rotate", 0.0);
            int hits = 0;
            for (int step = 0; step < 8; ++step) {
                float *clk = euc->inputBuffer("clock");
                std::fill(clk, clk + eurorack::kBlockSize, 0.0f);
                clk[0] = 10.0f;
                euc->process();
                if (euc->outputBuffer("trig")[0] > 5.0f)
                    ++hits;
                std::fill(clk, clk + eurorack::kBlockSize, 0.0f);
                for (int pad = 0; pad < 5; ++pad)
                    euc->process();
            }
            QCOMPARE(hits, 3);
        }

        // Verify GATE SEQ + MCP edit_gate_velocity updates live track velocity cleanly.
        {
            Backend backend(nullptr, false);
            const QString gsId = backend.addModule("gate-seq", 2);
            QVERIFY(!gsId.isEmpty());
            McpServer server(&backend, QString());
            QJsonObject req;
            req.insert("jsonrpc", "2.0");
            req.insert("id", 77);
            req.insert("method", "tools/call");
            req.insert("params", QJsonObject{
                {"name", "edit_gate_velocity"},
                {"arguments", QJsonObject{
                    {"expectedRevision", backend.rackRevision()},
                    {"moduleId", gsId},
                    {"track", "A"},
                    {"step", 1},
                    {"velocity", 6.5}
                }}
            });
            const QJsonObject resp = server.handleJsonRpc(req);
            const QJsonObject result = resp.value("result").toObject();
            QVERIFY(!result.value("isError").toBool());
            QCOMPARE(result.value("structuredContent").toObject().value("velocity").toDouble(), 6.5);
        }
    }

    void wave4DrumAndPercussionVoicesWork() {
        eurorack::PluginRegistry reg;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(reg, &err), qPrintable(err));
        QCOMPARE(reg.allModuleDefinitions().size(), 94);

        const QList<QPair<QString, QString>> drumTrigPorts = {
            {"kick", "trigger"}, {"bd9", "trig"}, {"snare", "trigger"}, {"snare-pro", "trig"},
            {"hat", "trigOpen"}, {"clap", "trig"}, {"anvil", "trig"}, {"fold-perc", "trigger"},
            {"slice-sampler", "trigA"}
        };
        for (const auto &pair : drumTrigPorts) {
            const auto *def = reg.moduleDefinition(pair.first);
            QVERIFY2(def != nullptr, qPrintable("Missing drum module: " + pair.first));
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(dsp != nullptr);
            float *trig = dsp->inputBuffer(pair.second);
            QVERIFY(trig != nullptr);
            trig[0] = 10.0f;
            dsp->process();
            trig[0] = 0.0f;
            double peak = 0.0;
            for (int b = 0; b < 6; ++b) {
                dsp->process();
                const float *outBuf = dsp->outputBuffer(def->ui.outputs.first().port);
                QVERIFY(outBuf != nullptr);
                for (int i = 0; i < eurorack::kBlockSize; ++i) {
                    QVERIFY(std::isfinite(outBuf[i]));
                    peak = std::max(peak, std::abs(static_cast<double>(outBuf[i])));
                }
            }
            QVERIFY2(peak > 0.05, qPrintable("Drum voice stayed silent on trigger: " + pair.first));
        }
    }

    void wave5EffectsAndDynamicsWork() {
        eurorack::PluginRegistry reg;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(reg, &err), qPrintable(err));
        QCOMPARE(reg.allModuleDefinitions().size(), 94);
        // Third-party kaputt remains intentionally absent from core.
        QVERIFY(reg.moduleDefinition("kaputt") == nullptr);

        const QStringList wave5Ids = {
            "fold", "sat", "warm", "crush", "strip", "tgate", "comp",
            "dly", "tape", "chorus", "phaser", "flanger", "verb", "shimmer", "loop", "granulita", "vocoder"
        };
        for (const QString &id : wave5Ids) {
            const auto *def = reg.moduleDefinition(id);
            QVERIFY2(def != nullptr, qPrintable("Missing Wave 5 module: " + id));
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(dsp != nullptr);

            // Feed a 440 Hz ±3V sine into audio inputs so effects process real signal.
            for (const eurorack::PortDef &inPort : def->ui.inputs) {
                if (inPort.signal == eurorack::SignalType::Audio) {
                    float *buf = dsp->inputBuffer(inPort.port);
                    for (int i = 0; i < eurorack::kBlockSize; ++i)
                        buf[i] = static_cast<float>(3.0 * std::sin(eurorack::kTwoPi * 440.0 * i / 48000.0));
                }
            }
            for (int b = 0; b < 6; ++b)
                dsp->process();

            double peak = 0.0;
            for (const eurorack::PortDef &outPort : def->ui.outputs) {
                const float *buf = dsp->outputBuffer(outPort.port);
                QVERIFY(buf != nullptr);
                for (int i = 0; i < eurorack::kBlockSize; ++i) {
                    QVERIFY(std::isfinite(buf[i]));
                    peak = std::max(peak, std::abs(static_cast<double>(buf[i])));
                }
            }
            if (id != "loop") // LOOP outputs dry/wet when mix < 1 or after recording
                QVERIFY2(peak > 0.01, qPrintable("Effect stayed silent: " + id));
        }
    }

    void wave6MidiAnalyzersDisplaysAndSpacerMcpWork() {
        eurorack::PluginRegistry reg;
        QString err;
        QVERIFY2(eurorack::registerCorePlugin(reg, &err), qPrintable(err));
        QCOMPARE(reg.allModuleDefinitions().size(), 94);
        QVERIFY(reg.moduleDefinition("kaputt") == nullptr);

        const QStringList wave6Ids = {
            "midi-4", "midi-cc", "midi-clk", "midi-drum", "midi-out",
            "db", "scope", "spectrum", "spectrogram", "plot",
            "pitch-track", "joystick", "cv-rec", "rec", "spacer"
        };
        for (const QString &id : wave6Ids) {
            const auto *def = reg.moduleDefinition(id);
            QVERIFY2(def != nullptr, qPrintable("Missing Wave 6 module: " + id));
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(dsp != nullptr);
            dsp->process();
            for (const eurorack::PortDef &outPort : def->ui.outputs) {
                const float *buf = dsp->outputBuffer(outPort.port);
                QVERIFY(buf != nullptr);
                for (int i = 0; i < eurorack::kBlockSize; ++i)
                    QVERIFY(std::isfinite(buf[i]));
            }
        }

        // Verify MIDI-4 polyphony, MIDI-CC, M-CLK, and MIDI-DRUM with live MidiService events.
        {
            eurorack::MidiService midi(false);
            auto m4 = reg.moduleDefinition("midi-4")->createDsp(48000, eurorack::kBlockSize);
            auto mcc = reg.moduleDefinition("midi-cc")->createDsp(48000, eurorack::kBlockSize);
            auto mclk = reg.moduleDefinition("midi-clk")->createDsp(48000, eurorack::kBlockSize);
            auto mdrum = reg.moduleDefinition("midi-drum")->createDsp(48000, eurorack::kBlockSize);
            m4->setMidiService(&midi);
            mcc->setMidiService(&midi);
            mclk->setMidiService(&midi);
            mdrum->setMidiService(&midi);

            midi.injectNoteOn(0, 60, 100);
            midi.injectNoteOn(0, 64, 100);
            midi.injectNoteOn(0, 36, 127); // Kick pad1
            midi.injectControlChange(0, 1, 127);
            midi.injectClockTransport(true, true);
            for (int t = 0; t < 6; ++t)
                midi.injectClockPulse();

            midi.beginBlock();
            m4->process();
            mcc->process();
            mclk->process();
            mdrum->process();
            midi.endBlock();

            QCOMPARE(m4->outputBuffer("gate1")[0], 10.0f);
            QCOMPARE(m4->outputBuffer("gate2")[0], 10.0f);
            QVERIFY(mcc->outputBuffer("cv1")[eurorack::kBlockSize - 1] > 1.0f);
            QCOMPARE(mclk->outputBuffer("run")[0], 10.0f);
            QCOMPARE(mclk->outputBuffer("clock")[0], 10.0f);
            QCOMPARE(mdrum->outputBuffer("trig1")[0], 10.0f);
        }

        // Verify SCOPE, SPECTRUM, and PITCH TRACK on a 440 Hz ±4V sine wave.
        {
            auto scope = reg.moduleDefinition("scope")->createDsp(48000, eurorack::kBlockSize);
            auto spec = reg.moduleDefinition("spectrum")->createDsp(48000, eurorack::kBlockSize);
            auto pt = reg.moduleDefinition("pitch-track")->createDsp(48000, eurorack::kBlockSize);
            pt->setParam("smooth", 0.0);

            int sampleIdx = 0;
            for (int b = 0; b < 12; ++b) {
                float *sIn = scope->inputBuffer("in1");
                float *spIn = spec->inputBuffer("audio");
                float *ptIn = pt->inputBuffer("audio");
                for (int i = 0; i < eurorack::kBlockSize; ++i) {
                    const float v = static_cast<float>(4.0 * std::sin(eurorack::kTwoPi * 440.0 * sampleIdx / 48000.0));
                    sIn[i] = v;
                    spIn[i] = v;
                    ptIn[i] = v;
                    ++sampleIdx;
                }
                scope->process();
                spec->process();
                pt->process();
            }

            std::array<float, 64> trace{};
            QCOMPARE(scope->copyDisplayTrace(trace.data(), 64), 64);
            double maxScope = 0.0;
            for (float v : trace)
                maxScope = std::max(maxScope, std::abs(static_cast<double>(v)));
            QVERIFY(maxScope > 0.2);

            std::array<float, 32> bins{};
            QCOMPARE(spec->copyDisplayTrace(bins.data(), 32), 32);
            double maxBin = 0.0;
            for (float v : bins)
                maxBin = std::max(maxBin, static_cast<double>(v));
            QVERIFY(maxBin > 0.1);

            QCOMPARE(pt->outputBuffer("gate")[eurorack::kBlockSize - 1], 10.0f);
            // 440 Hz is A4 = +9/12 = +0.75 V above C4 (261.63 Hz)
            QVERIFY(std::abs(pt->outputBuffer("pitch")[eurorack::kBlockSize - 1] - 0.75f) < 0.08f);
        }

        // Verify MCP edit_spacer (add fill, resize, restyle, remove).
        {
            Backend backend(nullptr, false);
            McpServer server(&backend, QString());
            auto call = [&](const QJsonObject &arguments) {
                QJsonObject req;
                req.insert("jsonrpc", "2.0");
                req.insert("id", 88);
                req.insert("method", "tools/call");
                req.insert("params", QJsonObject{{"name", "edit_spacer"}, {"arguments", arguments}});
                return server.handleJsonRpc(req).value("result").toObject();
            };

            const QJsonObject added = call(QJsonObject{
                {"expectedRevision", backend.rackRevision()},
                {"action", "add"},
                {"row", 2},
                {"hp", "fill"},
                {"style", "grid"}
            });
            QVERIFY(!added.value("isError").toBool());
            const QString spId = added.value("structuredContent").toObject().value("moduleId").toString();
            QVERIFY(!spId.isEmpty());
            QCOMPARE(added.value("structuredContent").toObject().value("hp").toInt(), 84);

            const QJsonObject resized = call(QJsonObject{
                {"expectedRevision", backend.rackRevision()},
                {"action", "resize"},
                {"moduleId", spId},
                {"hp", 12}
            });
            QVERIFY(!resized.value("isError").toBool());
            QCOMPARE(resized.value("structuredContent").toObject().value("hp").toInt(), 12);

            const QJsonObject removed = call(QJsonObject{
                {"expectedRevision", backend.rackRevision()},
                {"action", "remove"},
                {"moduleId", spId}
            });
            QVERIFY(!removed.value("isError").toBool());
        }
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(nullptr, false);

        QQmlApplicationEngine engine;
        QTimer postSwitchGcTimer;
        postSwitchGcTimer.setSingleShot(true);
        postSwitchGcTimer.setInterval(20);
        QObject::connect(&postSwitchGcTimer, &QTimer::timeout, &engine, [&engine]() {
            engine.collectGarbage();
        });
        QObject::connect(&backend, &Backend::patchLoaded, &postSwitchGcTimer,
                         qOverload<>(&QTimer::start));
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *moduleCountLabel = item(window->contentItem(), "moduleCountLabel");
        QVERIFY(moduleCountLabel);
        QCOMPARE(moduleCountLabel->property("text").toString(), QString("7 modules"));

        auto *cableCountLabel = item(window->contentItem(), "cableCountLabel");
        QVERIFY(cableCountLabel);
        QCOMPARE(cableCountLabel->property("text").toString(), QString("9 cables"));

        // Industrial primary Start button uses theme.accent background.
        auto *playButton = item(window->contentItem(), "playButton");
        QVERIFY(playButton);
        QCOMPARE(playButton->property("color").value<QColor>(), theme.accent());

        // Left module sidebar is visible.
        QVERIFY(item(window->contentItem(), "sidebar"));

        // Ctrl+` toggles the Patch Code workbench drawer.
        auto *codeWorkbench = item(window->contentItem(), "codeWorkbench");
        QVERIFY(codeWorkbench);
        QVERIFY(!codeWorkbench->property("visible").toBool());
        QTest::keyClick(window, '`', Qt::ControlModifier);
        QTRY_VERIFY(codeWorkbench->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!codeWorkbench->property("visible").toBool());

        // C toggles dimmed cables.
        QVERIFY(!backend.cablesDimmed());
        QTest::keyClick(window, 'c');
        QTRY_VERIFY(backend.cablesDimmed());
        QTest::keyClick(window, 'c');
        QTRY_VERIFY(!backend.cablesDimmed());

        // A opens the Add Module dialog; Escape closes it.
        auto *addDialog = window->findChild<QObject *>("addDialog");
        QVERIFY(addDialog);
        QTest::keyClick(window, 'a');
        QTRY_VERIFY(addDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!addDialog->property("visible").toBool());

        // G opens the Loaded Plugins dialog; Escape closes it.
        auto *pluginsDialog = window->findChild<QObject *>("pluginsDialog");
        QVERIFY(pluginsDialog);
        QTest::keyClick(window, 'g');
        QTRY_VERIFY(pluginsDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!pluginsDialog->property("visible").toBool());

        // Real knob drag test: drag vcf_1 cutoff knob upward 60px and verify smooth update & single undo.
        auto *cutoffKnob = item(window->contentItem(), "knob-vcf_1-cutoff");
        QVERIFY(cutoffKnob);
        const double beforeCutoff = backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble();
        const QPointF knobCenter = cutoffKnob->mapToScene(QPointF(cutoffKnob->width() * 0.5, cutoffKnob->height() * 0.4));
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, knobCenter.toPoint());
        QTest::mouseMove(window, QPoint(int(knobCenter.x()), int(knobCenter.y() - 30)));
        QTest::mouseMove(window, QPoint(int(knobCenter.x()), int(knobCenter.y() - 60)));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, QPoint(int(knobCenter.x()), int(knobCenter.y() - 60)));
        QTRY_VERIFY(backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble() > beforeCutoff + 0.25);
        // Single undo restores the pre-drag value cleanly.
        QVERIFY(backend.undo());
        QCOMPARE(backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble(), beforeCutoff);

        // Real cable drag-and-drop test: drag from vco_1.pulse (output) to vca_1.ch2In (unoccupied input).
        auto *srcJack = item(window->contentItem(), "jack-out-vco_1-pulse");
        auto *dstJack = item(window->contentItem(), "jack-in-vca_1-ch2In");
        QVERIFY(srcJack && dstJack);
        const QPoint srcPt = srcJack->mapToScene(QPointF(srcJack->width() * 0.5, srcJack->height() * 0.4)).toPoint();
        const QPoint dstPt = dstJack->mapToScene(QPointF(dstJack->width() * 0.5, dstJack->height() * 0.4)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, srcPt);
        QTest::mouseMove(window, QPoint((srcPt.x() + dstPt.x()) / 2, (srcPt.y() + dstPt.y()) / 2));
        QTest::mouseMove(window, dstPt);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, dstPt);
        QTRY_COMPARE(backend.cableCount(), 10);

        // Shift+Drag stacks a NEW cable from an already-connected output (vco_1.ramp -> vca_1.ch2CV).
        auto *busyOut = item(window->contentItem(), "jack-out-vco_1-ramp");
        auto *cv2In = item(window->contentItem(), "jack-in-vca_1-ch2CV");
        QVERIFY(busyOut && cv2In);
        const QPoint busyPt = busyOut->mapToScene(QPointF(busyOut->width() * 0.5, busyOut->height() * 0.4)).toPoint();
        const QPoint cv2Pt = cv2In->mapToScene(QPointF(cv2In->width() * 0.5, cv2In->height() * 0.4)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::ShiftModifier, busyPt);
        QTest::mouseMove(window, QPoint((busyPt.x() + cv2Pt.x()) / 2, (busyPt.y() + cv2Pt.y()) / 2));
        QTest::mouseMove(window, cv2Pt);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::ShiftModifier, cv2Pt);
        QTRY_COMPARE(backend.cableCount(), 11);

        // Real module drag-and-drop with rack-aligned shifting ghost:
        // Drag vco_1 header left past clk_1 -> ghost appears, drop moves vco_1 to index 0 in Row 1.
        auto *vcoPanel = item(window->contentItem(), "module-vco_1");
        auto *clkPanel = item(window->contentItem(), "module-clk_1");
        QVERIFY(vcoPanel && clkPanel);
        const QPoint vcoHeader = vcoPanel->mapToScene(QPointF(vcoPanel->width() * 0.5, 10.0)).toPoint();
        const QPoint leftOfClk = clkPanel->mapToScene(QPointF(8.0, 10.0)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, vcoHeader);
        QTest::mouseMove(window, QPoint((vcoHeader.x() + leftOfClk.x()) / 2, vcoHeader.y()));
        QTest::mouseMove(window, leftOfClk);
        QTRY_VERIFY(item(window->contentItem(), "module-ghost") != nullptr);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, leftOfClk);
        auto moduleRowAndIndex = [&](const QString &id) -> QPair<int, int> {
            for (const QVariant &v : backend.modules()) {
                const QVariantMap m = v.toMap();
                if (m.value("id").toString() == id)
                    return {m.value("row").toInt(), m.value("index").toInt()};
            }
            return {-1, -1};
        };
        QTRY_COMPARE(moduleRowAndIndex("vco_1"), qMakePair(1, 0));
        QVERIFY(backend.undo());
        QCOMPARE(moduleRowAndIndex("vco_1"), qMakePair(1, 2));

        // Cross-row module drag: drag vco_1 down into Row 2 and verify row==2 + undo.
        vcoPanel = item(window->contentItem(), "module-vco_1");
        QVERIFY(vcoPanel);
        const QPoint vcoHeader2 = vcoPanel->mapToScene(QPointF(vcoPanel->width() * 0.5, 10.0)).toPoint();
        const QPoint row2Target(vcoHeader2.x(), vcoHeader2.y() + 410);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, vcoHeader2);
        QTest::mouseMove(window, QPoint(vcoHeader2.x(), vcoHeader2.y() + 200));
        QTest::mouseMove(window, row2Target);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, row2Target);
        QTRY_COMPARE(moduleRowAndIndex("vco_1").first, 2);
        QVERIFY(backend.undo());
        QCOMPARE(moduleRowAndIndex("vco_1").first, 1);

        // Clicking rocker switches and toggle buttons toggles their live parameter state.
        auto *pauseSwitch = item(window->contentItem(), "switch-clk_1-pause");
        QVERIFY(pauseSwitch);
        QCOMPARE(backend.moduleParams().value("clk_1").toMap().value("pause").toDouble(), 0.0);
        const QPoint swPt = pauseSwitch->mapToScene(QPointF(pauseSwitch->width() * 0.5, pauseSwitch->height() * 0.5)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, swPt);
        QTRY_COMPARE(backend.moduleParams().value("clk_1").toMap().value("pause").toDouble(), 1.0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, swPt);
        QTRY_COMPARE(backend.moduleParams().value("clk_1").toMap().value("pause").toDouble(), 0.0);

        auto *gateBtn = item(window->contentItem(), "button-seq_1-gate1");
        QVERIFY(gateBtn);
        QCOMPARE(backend.moduleParams().value("seq_1").toMap().value("gate1").toDouble(), 1.0);
        const QPoint btnPt = gateBtn->mapToScene(QPointF(gateBtn->width() * 0.5, gateBtn->height() * 0.5)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, btnPt);
        QTRY_COMPARE(backend.moduleParams().value("seq_1").toMap().value("gate1").toDouble(), 0.0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, btnPt);
        QTRY_COMPARE(backend.moduleParams().value("seq_1").toMap().value("gate1").toDouble(), 1.0);

        // Multi-selection (Click, Ctrl+Click toggle, Shift+Click range, Shift+Ctrl+Click add range)
        // + click outside all modules to deselect + Ctrl+C / Ctrl+V copy-paste with internal cables!
        auto panelHeaderPt = [&](const QString &modId) -> QPoint {
            auto *p = item(window->contentItem(), "module-" + modId);
            return p ? p->mapToScene(QPointF(p->width() * 0.5, 10.0)).toPoint() : QPoint();
        };
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, panelHeaderPt("clk_1"));
        QTRY_COMPARE(backend.selectedModuleIds(), QStringList{"clk_1"});

        // Ctrl+Click adds vco_1 without clearing clk_1.
        QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, panelHeaderPt("vco_1"));
        QTRY_COMPARE(backend.selectedModuleIds().size(), 2);
        QVERIFY(backend.selectedModuleIds().contains("clk_1"));
        QVERIFY(backend.selectedModuleIds().contains("vco_1"));

        // Shift+Click from vco_1 to adsr_1 selects contiguous range vco_1..vcf_1..adsr_1.
        QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier, panelHeaderPt("adsr_1"));
        QTRY_COMPARE(backend.selectedModuleIds().size(), 3);
        QVERIFY(backend.selectedModuleIds().contains("vco_1"));
        QVERIFY(backend.selectedModuleIds().contains("vcf_1"));
        QVERIFY(backend.selectedModuleIds().contains("adsr_1"));

        // Shift+Ctrl+Click back to clk_1 adds clk_1..seq_1..vco_1 to the existing selection.
        QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier | Qt::ControlModifier, panelHeaderPt("clk_1"));
        QTRY_VERIFY(backend.selectedModuleIds().contains("clk_1"));
        QVERIFY(backend.selectedModuleIds().contains("seq_1"));
        QVERIFY(backend.selectedModuleIds().contains("adsr_1"));

        // Copy selected modules (vco_1 + vcf_1 + adsr_1) and paste into empty Row 2!
        backend.selectModule("vco_1", false, false);
        backend.selectModule("vcf_1", true, false); // Range: vco_1, vcf_1 (has internal cable vco_1.ramp -> vcf_1.audio!)
        QCOMPARE(backend.selectedModuleIds().size(), 2);
        const int beforeMods = backend.moduleCount();
        const int beforeCables = backend.cableCount();
        QVERIFY(backend.copySelectedModules());

        // Clicking empty space in Row 2 deselects all modules AND sets Row 2 as paste target.
        auto *row2 = item(window->contentItem(), "rack-row-2");
        QVERIFY(row2);
        const QPoint row2Empty = row2->mapToScene(QPointF(row2->width() * 0.5, row2->height() * 0.5)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, row2Empty);
        QTRY_VERIFY(backend.selectedModuleIds().isEmpty());
        QCOMPARE(backend.activePasteRow(), 2);

        // Paste places both copied modules into Row 2 WITH their internal cable preserved!
        QVERIFY(backend.pasteModules());
        QCOMPARE(backend.moduleCount(), beforeMods + 2);
        QCOMPARE(backend.cableCount(), beforeCables + 1);
        QCOMPARE(backend.selectedModuleIds().size(), 2);
        QVERIFY(backend.undo());
        QCOMPARE(backend.moduleCount(), beforeMods);
        QCOMPARE(backend.cableCount(), beforeCables);

        // Clicking into the sidebar module filter disables single-char shortcuts while typing,
        // and clicking the rack (or pressing Escape) immediately releases focus so shortcuts work again.
        auto *searchBox = item(window->contentItem(), "sidebarSearchInput");
        QVERIFY(searchBox);
        const QPoint searchPt = searchBox->mapToScene(QPointF(searchBox->width() * 0.5, searchBox->height() * 0.5)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, searchPt);
        QTRY_VERIFY(searchBox->hasActiveFocus());
        const bool dimmedBefore = backend.cablesDimmed();
        QTest::keyClick(window, 'c'); // types into filter, must NOT toggle cable dim
        QCOMPARE(backend.cablesDimmed(), dimmedBefore);
        QCOMPARE(searchBox->property("text").toString(), QStringLiteral("c"));

        // Clicking a module panel blurs the filter input so 'c' immediately toggles cable dim!
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, panelHeaderPt("clk_1"));
        QTRY_VERIFY(!searchBox->hasActiveFocus());
        QTest::keyClick(window, 'c');
        QTRY_COMPARE(backend.cablesDimmed(), !dimmedBefore);
        QTest::keyClick(window, 'c');
        QTRY_COMPARE(backend.cablesDimmed(), dimmedBefore);

        // Escape also blurs the sidebar filter input.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, searchPt);
        QTRY_VERIFY(searchBox->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!searchBox->hasActiveFocus());

        // M opens the MIDI Setup dialog; Escape closes it.
        auto *midiDialog = window->findChild<QObject *>("midiDialog");
        QVERIFY(midiDialog);
        QTest::keyClick(window, 'm');
        QTRY_VERIFY(midiDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!midiDialog->property("visible").toBool());

        // ? opens the shortcuts overlay; Escape closes it.
        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void structuredStateParamsAndProbSeqPatchScript() {
        using namespace eurorack;
        PluginRegistry registry(48000, kBlockSize);
        QVERIFY(registerCorePlugin(registry));

        const QString userPatch = QStringLiteral(R"JS(patch()
  .module("clk", "pulse", { "rate": 0.301 }, { row: 1, index: 0 })
  .module("seq", "roots", { "step1": 0.25, "step2": 0.417, "step3": 0.083, "step4": 0.667, "length": 4, "range": 0 }, { row: 1, index: 1 })
  .module("pluck", "bass", { "pitch": 0, "decay": 0.78, "damp": 0.48, "position": 0.43 }, { row: 1, index: 2 })
  .module("tape", "echo", { "time": 0.572, "feedback": 0.44, "mix": 0.36, "drive": 0.14, "age": 0.55, "lowCut": 0.35, "wow": 0.08, "crinkle": 0.02, "recordMode": 1, "headMode": 0 }, { row: 1, index: 3 })
  .module("mix", "balance", { "lvl1": 0.94, "lvl3": 0, "lvl4": 0 }, { row: 1, index: 4 })
  .module("verb", "space", { "time": 0.68, "damp": 0.56, "lowCut": 90, "preDelay": 14, "modDepth": 0.14, "mix": 0.3 }, { row: 1, index: 5 })
  .module("comp", "lift", { "ratio": 0, "makeup": 0.96 }, { row: 1, index: 6 })
  .module("out", "output", { "volume": 0.95 }, { row: 1, index: 7 })
  .module("div", "bars", { "rate1": 0.063, "rate2": 0.313 }, { row: 1, index: 8 })
  .module("seq", "melody", { "step1": 0.375, "step2": 0.083, "step3": 0.375, "step4": 0.5, "step5": 0.667, "step6": 0.708, "step7": 0.667, "length": 7 }, { row: 1, index: 9 })
  .module("prob-seq", "gaps", { "seed": 17429, "fallbackBpm": 192, "steps": [{ "enabled": 1, "ratchets": 1, "condition": 0, "probability": 100 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 80 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 100 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 55 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 100 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 75 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 100 }, { "enabled": 1, "ratchets": 1, "condition": 0, "probability": 40 }] }, { row: 1, index: 10 })
  .module("sh", "hold", {}, { row: 1, index: 11 })
  .module("pluck", "glass", { "pitch": 0.45, "decay": 0.64, "damp": 0.58, "position": 0.3 }, { row: 1, index: 12 })
  .module("ochd", "drift", { "rate": 0.22, "rateCvAmt": 0 }, { row: 1, index: 13 })
  .module("atten", "depth", { "atten1": 0.54, "atten2": 0.52 }, { row: 1, index: 14 })
  .connect("pulse.clock", "bars.clock")
  .connect("pulse.clock", "melody.clock")
  .connect("pulse.clock", "gaps.clock")
  .connect("melody.cv", "hold.in1")
  .connect("gaps.gate", "hold.trig1")
  .connect("gaps.gate", "glass.trigger")
  .connect("hold.out1", "glass.vOct")
  .connect("bars.out1", "roots.clock")
  .connect("roots.cv", "bass.vOct")
  .connect("roots.gate", "bass.trigger")
  .connect("drift.out4", "depth.in1")
  .connect("drift.out6", "depth.in2")
  .connect("depth.out1", "glass.positionCV")
  .connect("depth.out2", "glass.dampCV")
  .connect("glass.out", "echo.audio")
  .connect("echo.out", "balance.in1")
  .connect("bass.out", "balance.in2")
  .connect("balance.out", "space.audioL")
  .connect("space.outL", "lift.inL")
  .connect("space.outR", "lift.inR")
  .connect("lift.outL", "output.L")
  .connect("lift.outR", "output.R"))JS");

        const PatchScriptResult eval1 = evaluatePatchScript(userPatch, registry);
        QVERIFY2(eval1.ok, qPrintable(eval1.error));
        QCOMPARE(eval1.topology.modules.size(), 15);
        QCOMPARE(eval1.topology.cables.size(), 22);

        // Verify prob-seq structured `steps` survived parsing and round-trips through formatPatchScript.
        bool foundGaps = false;
        for (const ModulePlacement &m : eval1.topology.modules) {
            if (m.id == QStringLiteral("gaps")) {
                foundGaps = true;
                QVERIFY(m.stateParams.contains(QStringLiteral("steps")));
                QCOMPARE(m.stateParams.value(QStringLiteral("steps")).toArray().size(), 8);
                QCOMPARE(m.stateParams.value(QStringLiteral("steps")).toArray().at(7).toObject()
                             .value(QStringLiteral("probability")).toInt(), 40);
            }
        }
        QVERIFY(foundGaps);

        const QString formatted = formatPatchScript(eval1.topology, registry);
        QVERIFY(formatted.contains(QStringLiteral("\"steps\":")));
        const PatchScriptResult eval2 = evaluatePatchScript(formatted, registry);
        QVERIFY2(eval2.ok, qPrintable(eval2.error));
        QCOMPARE(eval2.topology.modules.size(), 15);
        QCOMPARE(eval2.topology.cables.size(), 22);

        // Apply topology and render 1.5s of studio audio: must produce clean, finite, audible plucks!
        RackEngine engine(&registry, nullptr, 48000, kBlockSize);
        QString err;
        QVERIFY2(engine.applyTopology(eval1.topology, &err), qPrintable(err));
        std::vector<float> buf(72000 * 2, 0.0f);
        engine.renderInterleaved(buf.data(), 72000);
        double peak = 0.0;
        for (float s : buf) {
            QVERIFY(std::isfinite(s));
            peak = std::max(peak, static_cast<double>(std::abs(s)));
        }
        QVERIFY2(peak > 0.02, qPrintable(QStringLiteral("Expected audible pluck output, got peak=%1").arg(peak)));

        // Verify Backend::applyPatchScript + JSON v3 save/load round-trip with structured stateParams!
        Backend backend(nullptr);
        QVERIFY2(backend.applyPatchScript(userPatch), qPrintable(backend.errorMessage()));
        QCOMPARE(backend.moduleCount(), 15);
        QCOMPARE(backend.cableCount(), 22);
        const QByteArray json = backend.serializePatchJson();
        QVERIFY(json.contains("\"steps\""));
        QVERIFY2(backend.loadPatchJson(json, QStringLiteral("Roundtrip")), qPrintable(backend.errorMessage()));
        QCOMPARE(backend.moduleCount(), 15);
        QCOMPARE(backend.cableCount(), 22);
    }

    void studioDspFidelityPass() {
        using namespace eurorack;
        PluginRegistry reg;
        QString err;
        QVERIFY2(registerCorePlugin(reg, &err), qPrintable(err));

        // 1. LPG mode enum order: 0=VCA, 1=Combo, 2=LP (and zero bleed when closed).
        {
            auto lpg = reg.moduleDefinition("lpg")->createDsp(48000, kBlockSize);
            lpg->setParam("mode", 0.0); // VCA
            lpg->setParam("offset", 0.0);
            std::fill(lpg->inputBuffer("audio"), lpg->inputBuffer("audio") + kBlockSize, 3.0f);
            std::fill(lpg->inputBuffer("cv"), lpg->inputBuffer("cv") + kBlockSize, 0.0f);
            for (int b = 0; b < 4; ++b) lpg->process();
            double bleed = 0.0;
            for (int i = 0; i < kBlockSize; ++i)
                bleed = std::max(bleed, std::abs(static_cast<double>(lpg->outputBuffer("out")[i])));
            QVERIFY2(bleed < 1e-4, "LPG VCA closed must not bleed");

            lpg->setParam("mode", 2.0); // LP passes signal even at low CV
            for (int b = 0; b < 6; ++b) lpg->process();
            double lpOut = 0.0;
            for (int i = 0; i < kBlockSize; ++i)
                lpOut = std::max(lpOut, std::abs(static_cast<double>(lpg->outputBuffer("out")[i])));
            QVERIFY2(lpOut > 0.5, "LPG LP mode should pass low-frequency DC signal");
        }

        // 2. CRUSH bit depth direction: bits=1.0 is 16-bit clean, bits=0.0 is 2-bit crushed.
        {
            auto crush = reg.moduleDefinition("crush")->createDsp(48000, kBlockSize);
            crush->setParam("rate", 0.0);
            crush->setParam("tone", 1.0);
            crush->setParam("mix", 1.0);
            crush->setParam("bits", 1.0);
            std::vector<float> sine(kBlockSize);
            for (int i = 0; i < kBlockSize; ++i)
                sine[static_cast<size_t>(i)] = static_cast<float>(2.0 * std::sin(kTwoPi * 440.0 * i / 48000.0));
            std::copy(sine.begin(), sine.end(), crush->inputBuffer("inL"));
            crush->process();
            double errClean = 0.0;
            for (int i = 0; i < kBlockSize; ++i)
                errClean += std::abs(crush->outputBuffer("outL")[i] - sine[static_cast<size_t>(i)]);

            crush->reset();
            crush->setParam("bits", 0.0);
            std::copy(sine.begin(), sine.end(), crush->inputBuffer("inL"));
            crush->process();
            double errCrushed = 0.0;
            for (int i = 0; i < kBlockSize; ++i)
                errCrushed += std::abs(crush->outputBuffer("outL")[i] - sine[static_cast<size_t>(i)]);
            QVERIFY2(errCrushed > errClean * 10.0, "CRUSH bits=0 must quantize far more than bits=1");
        }

        // 3. BD9 zero-velocity silence + audible hit with 4x ADAA1.
        {
            auto bd9 = reg.moduleDefinition("bd9")->createDsp(48000, kBlockSize);
            std::fill(bd9->inputBuffer("vel"), bd9->inputBuffer("vel") + kBlockSize, 0.0f);
            bd9->inputBuffer("trig")[0] = 10.0f;
            bd9->process();
            double silentPk = 0.0;
            for (int i = 0; i < kBlockSize; ++i)
                silentPk = std::max(silentPk, std::abs(static_cast<double>(bd9->outputBuffer("out")[i])));
            QVERIFY2(silentPk < 1e-4, "BD9 at 0V velocity must stay silent");

            bd9->reset();
            std::fill(bd9->inputBuffer("vel"), bd9->inputBuffer("vel") + kBlockSize, 10.0f);
            bd9->inputBuffer("trig")[0] = 10.0f;
            bd9->process();
            double hitPk = 0.0;
            for (int i = 0; i < kBlockSize; ++i)
                hitPk = std::max(hitPk, std::abs(static_cast<double>(bd9->outputBuffer("out")[i])));
            QVERIFY2(hitPk > 1.0 && hitPk <= 5.001, "BD9 at 10V velocity must punch within +-5V");
        }

        // 4. VOCODER dry path is modulator (NOT carrier) when mix=0.
        {
            auto voc = reg.moduleDefinition("vocoder")->createDsp(48000, kBlockSize);
            voc->setParam("mix", 0.0);
            std::fill(voc->inputBuffer("modulator"), voc->inputBuffer("modulator") + kBlockSize, 2.5f);
            std::fill(voc->inputBuffer("carrier"), voc->inputBuffer("carrier") + kBlockSize, -4.0f);
            voc->process();
            QVERIFY2(voc->outputBuffer("out")[kBlockSize - 1] > 2.0f,
                     "VOCODER dry signal (mix=0) must output modulator, not carrier");
        }

        // 5. SHIMMER 8-line FDN + GRANULITA 32-grain Freeverb produce clean finite stereo tails.
        {
            auto shim = reg.moduleDefinition("shimmer")->createDsp(48000, kBlockSize);
            shim->setParam("mix", 1.0);
            shim->setParam("shimmer", 0.6);
            shim->setParam("preDelay", 0.0);
            for (int b = 0; b < 24; ++b) {
                std::fill(shim->inputBuffer("inL"), shim->inputBuffer("inL") + kBlockSize, b < 2 ? 4.0f : 0.0f);
                shim->process();
            }
            double tail = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                QVERIFY(std::isfinite(shim->outputBuffer("outL")[i]));
                QVERIFY(std::isfinite(shim->outputBuffer("outR")[i]));
                tail = std::max(tail, std::abs(static_cast<double>(shim->outputBuffer("outL")[i])));
            }
            QVERIFY2(tail > 0.01, "SHIMMER 8-line FDN must sustain stereo tail");

            auto gran = reg.moduleDefinition("granulita")->createDsp(48000, kBlockSize);
            gran->setParam("blend", 1.0);
            gran->setParam("verb", 0.65);
            gran->setParam("count", 0.5);
            gran->setParam("length", 0.15);
            for (int b = 0; b < 24; ++b) {
                for (int i = 0; i < kBlockSize; ++i)
                    gran->inputBuffer("inL")[i] = static_cast<float>(3.0 * std::sin(kTwoPi * 330.0 * (b * kBlockSize + i) / 48000.0));
                gran->process();
            }
            double gPk = 0.0;
            for (int i = 0; i < kBlockSize; ++i) {
                QVERIFY(std::isfinite(gran->outputBuffer("outL")[i]));
                gPk = std::max(gPk, std::abs(static_cast<double>(gran->outputBuffer("outL")[i])));
            }
            QVERIFY2(gPk > 0.05, "GRANULITA 32-grain + Freeverb must produce granular cloud");
        }
    }

    void allModulesFitWithinProportionalHpBounds() {
        QTemporaryDir empty;
        Theme theme(empty.path(), nullptr, QStringLiteral("/nonexistent/hyprctl"));
        Backend backend(nullptr, false);

        Translator translator(empty.path(), QStringLiteral("en"));
        QCoreApplication::installTranslator(&translator);

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QStringList warnings;
        connect(&engine, &QQmlApplicationEngine::warnings, this, [&](const QList<QQmlError> &errs) {
            for (const QQmlError &e : errs)
                warnings << e.toString();
        });
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1440, 900);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        // 1. Verify Quick Add dialog opens on 'A' and closes on Escape.
        auto *addDialog = window->findChild<QObject *>(QStringLiteral("addDialog"));
        QVERIFY(addDialog);
        QTest::keyClick(window, 'a');
        QTRY_VERIFY(addDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!addDialog->property("visible").toBool());

        // 2. Verify New Rack clears the rack cleanly.
        backend.newRack();
        QCOMPARE(backend.moduleCount(), 0);
        QCOMPARE(backend.cableCount(), 0);
        QCOMPARE(backend.rowCount(), 2);
        QCOMPARE(backend.patchName(), QStringLiteral("Untitled"));
        QVERIFY(!backend.dirty());

        // 3. Audit EVERY registered module's rendered RackModulePanel geometry:
        //    - True proportional HP width == hp * 20
        //    - Every jack, knob, switch, and button fits strictly within [0, panelW] x [20, 380]
        const QVariantList catalog = backend.catalog();
        QVERIFY(catalog.size() >= 90);

        QStringList violations;
        int checkedControls = 0;
        std::function<void(QQuickItem *, QQuickItem *, const QString &, double, double)> checkControls;
        checkControls = [&](QQuickItem *node, QQuickItem *panel, const QString &modType, double pw, double ph) {
            if (!node || !node->isVisible())
                return;
            const QString nm = node->objectName();
            if (nm.startsWith(QLatin1String("jack-"))
                || nm.startsWith(QLatin1String("knob-"))
                || nm.startsWith(QLatin1String("switch-"))
                || nm.startsWith(QLatin1String("button-"))) {
                ++checkedControls;
                const QPointF tl = node->mapToItem(panel, QPointF(0, 0));
                const QPointF br = node->mapToItem(panel, QPointF(node->width(), node->height()));
                if (tl.x() < -1.5 || br.x() > pw + 1.5 || tl.y() < 18.0 || br.y() > ph + 1.5) {
                    violations << QStringLiteral("%1 (%2): x=[%3..%4] (pw=%5) y=[%6..%7] (ph=%8)")
                                      .arg(modType, nm)
                                      .arg(tl.x(), 0, 'f', 1)
                                      .arg(br.x(), 0, 'f', 1)
                                      .arg(pw, 0, 'f', 0)
                                      .arg(tl.y(), 0, 'f', 1)
                                      .arg(br.y(), 0, 'f', 1)
                                      .arg(ph, 0, 'f', 0);
                }
                return;
            }
            for (QQuickItem *c : node->childItems())
                checkControls(c, panel, modType, pw, ph);
        };

        int idx = 0;
        while (idx < catalog.size()) {
            backend.newRack();
            int usedHp = 0;
            QList<QPair<QString, int>> batch;
            while (idx < catalog.size()) {
                const QVariantMap entry = catalog.at(idx).toMap();
                const QString type = entry.value(QStringLiteral("id")).toString();
                const int hp = entry.value(QStringLiteral("hp")).toInt();
                if (!batch.isEmpty() && usedHp + hp > 84)
                    break;
                const QString modId = backend.addModule(type, 1);
                QVERIFY2(!modId.isEmpty(), qPrintable(QStringLiteral("Failed to add %1: %2").arg(type, backend.errorMessage())));
                batch.append({modId + QLatin1Char('|') + type, hp});
                usedHp += hp;
                ++idx;
            }
            QTest::qWait(40);
            for (const auto &pair : batch) {
                const QStringList parts = pair.first.split(QLatin1Char('|'));
                const QString modId = parts.at(0);
                const QString modType = parts.at(1);
                const int hp = pair.second;
                QQuickItem *panel = item(window->contentItem(), QStringLiteral("module-") + modId);
                QVERIFY2(panel != nullptr, qPrintable(QStringLiteral("Panel missing for %1 (%2)").arg(modType, modId)));
                const double expectedW = std::max(2, hp) * 20.0;
                if (modType != QLatin1String("spacer")) {
                    QCOMPARE(panel->width(), expectedW);
                }
                QCOMPARE(panel->height(), 380.0);
                checkControls(panel, panel, modType, panel->width(), panel->height());
            }
        }

        QVERIFY2(checkedControls > 800, qPrintable(QStringLiteral("Expected >800 controls audited, got %1").arg(checkedControls)));
        if (!violations.isEmpty()) {
            qWarning().noquote() << "Layout violations (" << violations.size() << "):\n" << violations.join(QLatin1Char('\n'));
        }
        QVERIFY2(violations.isEmpty(), qPrintable(QStringLiteral("%1 layout violations found (first: %2)")
                                                      .arg(violations.size())
                                                      .arg(violations.isEmpty() ? QString() : violations.first())));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void allFactoryPatchesLoadAndRenderCleanly() {
        Backend backend(nullptr, false);
        const QVariantList patches = backend.factoryPatches();
        // 6 built-in starter patches + all 93 non-kaputt eurorack-js patches = 99 total.
        QCOMPARE(patches.size(), 99);

        bool sawIntroduction = false;
        std::vector<float> buf(eurorack::kBlockSize * 4 * 2, 0.0f);
        for (int i = 0; i < patches.size(); ++i) {
            const QVariantMap entry = patches.at(i).toMap();
            const QString name = entry.value(QStringLiteral("name")).toString();
            const QString modTypes = entry.value(QStringLiteral("moduleTypes")).toString();
            QVERIFY2(!name.contains(QStringLiteral("KAPUTT"), Qt::CaseInsensitive), qPrintable(name));
            QVERIFY2(!modTypes.contains(QStringLiteral("kaputt"), Qt::CaseInsensitive), qPrintable(name));
            if (name == QStringLiteral("Introduction"))
                sawIntroduction = true;

            QVERIFY2(backend.loadFactoryPatch(i),
                     qPrintable(QStringLiteral("Failed to load factory patch #%1 (%2): %3")
                                    .arg(i).arg(name, backend.errorMessage())));
            QVERIFY2(backend.errorMessage().isEmpty(),
                     qPrintable(QStringLiteral("Unexpected error on patch %1: %2").arg(name, backend.errorMessage())));

            std::fill(buf.begin(), buf.end(), 0.0f);
            backend.engine().renderInterleaved(buf.data(), eurorack::kBlockSize * 4);
            for (float s : buf) {
                QVERIFY2(std::isfinite(s), qPrintable(QStringLiteral("Non-finite audio in factory patch %1").arg(name)));
            }
        }
        QVERIFY(sawIntroduction);
    }

    void deletingModuleRemovesItsCablesAndReadjustsRemainingCables() {
        QTemporaryDir empty;
        Theme theme(empty.path(), nullptr, QStringLiteral("/nonexistent/hyprctl"));
        Backend backend(nullptr, false);

        Translator translator(empty.path(), QStringLiteral("en"));
        QCoreApplication::installTranslator(&translator);

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QStringList warnings;
        connect(&engine, &QQmlApplicationEngine::warnings, this, [&](const QList<QQmlError> &errs) {
            for (const QQmlError &e : errs)
                warnings << e.toString();
        });
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1440, 900);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QTest::qWait(160);

        // Default Sequenced Voice patch has 7 modules and 9 cables.
        QCOMPARE(backend.moduleCount(), 7);
        QCOMPARE(backend.cableCount(), 9);

        auto *cableOverlay = qobject_cast<eurorack::CableOverlayItem *>(
            item(window->contentItem(), QStringLiteral("cableOverlay")));
        QVERIFY(cableOverlay);

        QVariantMap ep = cableOverlay->cableEndpoints(QStringLiteral("vca_1"), QStringLiteral("ch1Out"),
                                                      QStringLiteral("out_1"), QStringLiteral("L"));
        QVERIFY(ep.value(QStringLiteral("valid")).toBool());
        const double x1Before = ep.value(QStringLiteral("x1")).toDouble();
        const double x2Before = ep.value(QStringLiteral("x2")).toDouble();
        QVERIFY(x1Before > 100.0);
        QVERIFY(x2Before > x1Before);

        // Delete clk_1 (2HP = 40px, has 1 attached cable clk_1.clock -> seq_1.clock).
        QVERIFY(backend.removeModule(QStringLiteral("clk_1")));
        QCOMPARE(backend.moduleCount(), 6);
        QCOMPARE(backend.cableCount(), 8);
        QTest::qWait(160);

        // Attached cable to clk_1 must be gone from CableOverlay.
        QVERIFY(!cableOverlay->cableEndpoints(QStringLiteral("clk_1"), QStringLiteral("clock"),
                                              QStringLiteral("seq_1"), QStringLiteral("clock"))
                     .value(QStringLiteral("valid")).toBool());

        // Surviving cable vca_1.ch1Out -> out_1.L must have shifted left by clk_1's width (40px)!
        ep = cableOverlay->cableEndpoints(QStringLiteral("vca_1"), QStringLiteral("ch1Out"),
                                          QStringLiteral("out_1"), QStringLiteral("L"));
        QVERIFY(ep.value(QStringLiteral("valid")).toBool());
        const double x1AfterClk = ep.value(QStringLiteral("x1")).toDouble();
        const double x2AfterClk = ep.value(QStringLiteral("x2")).toDouble();
        QVERIFY2(std::abs((x1Before - x1AfterClk) - 40.0) < 2.0,
                 qPrintable(QStringLiteral("Expected x1 shift -40px, got %1 -> %2").arg(x1Before).arg(x1AfterClk)));
        QVERIFY2(std::abs((x2Before - x2AfterClk) - 40.0) < 2.0,
                 qPrintable(QStringLiteral("Expected x2 shift -40px, got %1 -> %2").arg(x2Before).arg(x2AfterClk)));

        // Delete vco_1 (3HP = 60px, has 2 attached cables).
        QVERIFY(backend.removeModule(QStringLiteral("vco_1")));
        QCOMPARE(backend.moduleCount(), 5);
        QCOMPARE(backend.cableCount(), 6);
        QTest::qWait(160);

        QVERIFY(!cableOverlay->cableEndpoints(QStringLiteral("seq_1"), QStringLiteral("cv"),
                                              QStringLiteral("vco_1"), QStringLiteral("vOct"))
                     .value(QStringLiteral("valid")).toBool());
        QVERIFY(!cableOverlay->cableEndpoints(QStringLiteral("vco_1"), QStringLiteral("ramp"),
                                              QStringLiteral("vcf_1"), QStringLiteral("audio"))
                     .value(QStringLiteral("valid")).toBool());

        ep = cableOverlay->cableEndpoints(QStringLiteral("vca_1"), QStringLiteral("ch1Out"),
                                          QStringLiteral("out_1"), QStringLiteral("L"));
        QVERIFY(ep.value(QStringLiteral("valid")).toBool());
        const double x1AfterVco = ep.value(QStringLiteral("x1")).toDouble();
        const double x2AfterVco = ep.value(QStringLiteral("x2")).toDouble();
        QVERIFY2(std::abs((x1AfterClk - x1AfterVco) - 60.0) < 2.0,
                 qPrintable(QStringLiteral("Expected x1 shift -60px, got %1 -> %2").arg(x1AfterClk).arg(x1AfterVco)));
        QVERIFY2(std::abs((x2AfterClk - x2AfterVco) - 60.0) < 2.0,
                 qPrintable(QStringLiteral("Expected x2 shift -60px, got %1 -> %2").arg(x2AfterClk).arg(x2AfterVco)));

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void realUserExercisesEveryControl() {
        QTemporaryDir empty;
        Theme theme(empty.path(), nullptr, QStringLiteral("/nonexistent/hyprctl"));
        Backend backend(nullptr, false);

        Translator translator(empty.path(), QStringLiteral("en"));
        QCoreApplication::installTranslator(&translator);

        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QStringList warnings;
        connect(&engine, &QQmlApplicationEngine::warnings, this, [&](const QList<QQmlError> &errs) {
            for (const QQmlError &e : errs)
                warnings << e.toString();
        });
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1440, 900);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QTest::qWait(160);

        auto typeText = [&](const QString &str) {
            for (const QChar &ch : str)
                QTest::keyClick(window, ch.toLatin1());
        };
        auto centerOf = [](QQuickItem *it) -> QPoint {
            return it ? it->mapToScene(QPointF(it->width() * 0.5, it->height() * 0.5)).toPoint() : QPoint();
        };
        auto clickItem = [&](const QString &objName, Qt::MouseButton btn = Qt::LeftButton, Qt::KeyboardModifiers mods = Qt::NoModifier) -> bool {
            QQuickItem *it = item(window->contentItem(), objName);
            if (!it || !it->isVisible())
                return false;
            QTest::mouseClick(window, btn, mods, centerOf(it));
            return true;
        };

        // --- 1. Toolbar controls: Patch name editing, +Row/-Row, Dim Cables, Drawers, Dialogs ---
        QVERIFY(clickItem(QStringLiteral("patchNameInput")));
        QQuickItem *nameInput = item(window->contentItem(), QStringLiteral("patchNameInput"));
        QVERIFY(nameInput && nameInput->hasActiveFocus());
        nameInput->setProperty("text", QStringLiteral("Live Session"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.patchName(), QStringLiteral("Live Session"));
        QTRY_VERIFY(!nameInput->hasActiveFocus());

        // + Row adds Row 3, - Row removes empty Row 3.
        QCOMPARE(backend.rowCount(), 2);
        QVERIFY(clickItem(QStringLiteral("addRowButton")));
        QTRY_COMPARE(backend.rowCount(), 3);
        QVERIFY(clickItem(QStringLiteral("removeRowButton")));
        QTRY_COMPARE(backend.rowCount(), 2);

        // Dim cables toolbar button + 'C' keyboard shortcut.
        QVERIFY(!backend.cablesDimmed());
        QVERIFY(clickItem(QStringLiteral("dimCablesButton")));
        QTRY_VERIFY(backend.cablesDimmed());
        QTest::keyClick(window, 'c');
        QTRY_VERIFY(!backend.cablesDimmed());

        // Debug drawer ('D') & Analysis drawer ('I') are mutually exclusive; Escape closes them.
        QVERIFY(clickItem(QStringLiteral("debugButton")));
        QQuickItem *debugDrawer = item(window->contentItem(), QStringLiteral("debugDrawer"));
        QQuickItem *analysisDrawer = item(window->contentItem(), QStringLiteral("analysisDrawer"));
        QVERIFY(debugDrawer && analysisDrawer);
        QTRY_VERIFY(debugDrawer->isVisible());
        QVERIFY(!analysisDrawer->isVisible());

        QVERIFY(clickItem(QStringLiteral("analysisButton")));
        QTRY_VERIFY(analysisDrawer->isVisible());
        QTRY_VERIFY(!debugDrawer->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!analysisDrawer->isVisible());

        // Code workbench drawer (toolbar button + Escape).
        QQuickItem *codeWorkbench = item(window->contentItem(), QStringLiteral("codeWorkbench"));
        QVERIFY(codeWorkbench);
        QVERIFY(clickItem(QStringLiteral("codeButton")));
        QTRY_VERIFY(codeWorkbench->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!codeWorkbench->isVisible());

        // Plugins dialog ('G') & Shortcuts overlay ('?').
        QObject *pluginsDialog = window->findChild<QObject *>(QStringLiteral("pluginsDialog"));
        QVERIFY(pluginsDialog);
        QTest::keyClick(window, 'g');
        QTRY_VERIFY(pluginsDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!pluginsDialog->property("visible").toBool());

        // --- 2. Standard module controls: Knob drag + double-click reset + wheel, Switch, Button ---
        QQuickItem *cutoffKnob = item(window->contentItem(), QStringLiteral("knob-vcf_1-cutoff"));
        QVERIFY(cutoffKnob);
        const double origCutoff = backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble();
        const QPoint knobPt = cutoffKnob->mapToScene(QPointF(cutoffKnob->width() * 0.5, cutoffKnob->height() * 0.4)).toPoint();
        // Drag up
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, knobPt);
        QTest::mouseMove(window, QPoint(knobPt.x(), knobPt.y() - 50));
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, QPoint(knobPt.x(), knobPt.y() - 50));
        QTRY_VERIFY(backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble() > origCutoff + 0.15);
        // Double-click resets cutoff to default (0.5)
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, knobPt);
        QTRY_VERIFY(std::abs(backend.moduleParams().value("vcf_1").toMap().value("cutoff").toDouble() - 0.5) < 0.02);

        // Rocker switch (clk_1.pause) toggles 0 -> 1 -> 0
        QCOMPARE(backend.moduleParams().value("clk_1").toMap().value("pause").toDouble(), 0.0);
        QVERIFY(clickItem(QStringLiteral("switch-clk_1-pause")));
        QTRY_COMPARE(backend.moduleParams().value("clk_1").toMap().value("pause").toDouble(), 1.0);
        QVERIFY(clickItem(QStringLiteral("switch-clk_1-pause")));
        QTRY_COMPARE(backend.moduleParams().value("clk_1").toMap().value("pause").toDouble(), 0.0);

        // MIDI Learn mode button -> click knob maps target -> toggle Learn off.
        QVERIFY(clickItem(QStringLiteral("midiLearnButton")));
        QTRY_VERIFY(backend.midiLearnActive());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, knobPt);
        QTRY_COMPARE(backend.midiLearnTarget(), QStringLiteral("vcf_1.cutoff"));
        QVERIFY(clickItem(QStringLiteral("midiLearnButton")));
        QTRY_VERIFY(!backend.midiLearnActive());

        // --- 3. Click-to-patch (verifying other cables dim while patching!), right-click unplug, occupied-input Error Toast + dismiss ---
        const int cablesStart = backend.cableCount();
        auto *cableOverlay = qobject_cast<eurorack::CableOverlayItem *>(
            item(window->contentItem(), QStringLiteral("cableOverlay")));
        QVERIFY(cableOverlay);
        QVERIFY(cableOverlay->cableEndpoints(QStringLiteral("vca_1"), QStringLiteral("ch1Out"),
                                             QStringLiteral("out_1"), QStringLiteral("L"))
                    .value(QStringLiteral("valid")).toBool());
        QCOMPARE(cableOverlay->cableOpacity(), 1.0);
        QVERIFY(clickItem(QStringLiteral("jack-out-vco_1-pulse")));
        QTRY_VERIFY(cableOverlay->cableOpacity() < 0.35); // Other cables dim while patching/dragging!
        QVERIFY(clickItem(QStringLiteral("jack-in-vca_1-ch2In")));
        QTRY_COMPARE(backend.cableCount(), cablesStart + 1);
        QTRY_VERIFY(cableOverlay->cableOpacity() > 0.9); // Cables return to full opacity after connect!

        // Right-click unplugs that cable.
        QVERIFY(clickItem(QStringLiteral("jack-in-vca_1-ch2In"), Qt::RightButton));
        QTRY_COMPARE(backend.cableCount(), cablesStart);

        // Trying to patch onto an already-occupied input (vcf_1.audio) displays the floating Error Toast!
        QVERIFY(clickItem(QStringLiteral("jack-out-vco_1-pulse")));
        QVERIFY(clickItem(QStringLiteral("jack-in-vcf_1-audio")));
        QQuickItem *toast = item(window->contentItem(), QStringLiteral("errorToast"));
        QVERIFY(toast);
        QTRY_VERIFY(toast->isVisible());
        QVERIFY(!backend.errorMessage().isEmpty());
        QVERIFY(clickItem(QStringLiteral("dismissErrorButton")));
        QTRY_VERIFY(!toast->isVisible());

        // Clear Cables + Undo restores all cables.
        QVERIFY(clickItem(QStringLiteral("clearCablesButton")));
        QTRY_COMPARE(backend.cableCount(), 0);
        QTest::keyClick(window, 'z', Qt::ControlModifier);
        QTRY_COMPARE(backend.cableCount(), cablesStart);

        // --- 4. Quick Add ('A') typing + Enter, and Patches browser ('P') search + Enter ---
        QObject *addDialog = window->findChild<QObject *>(QStringLiteral("addDialog"));
        QVERIFY(addDialog);
        const int modsBeforeAdd = backend.moduleCount();
        QTest::keyClick(window, 'a');
        QTRY_VERIFY(addDialog->property("opened").toBool());
        typeText(QStringLiteral("pluck"));
        QTest::qWait(40);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.moduleCount(), modsBeforeAdd + 1);
        QTRY_VERIFY(!addDialog->property("visible").toBool());
        bool addedPluck = false;
        for (const QVariant &v : backend.modules()) {
            if (v.toMap().value(QStringLiteral("type")).toString() == QStringLiteral("pluck"))
                addedPluck = true;
        }
        QVERIFY(addedPluck);

        // Patches browser ('P'): search "introduction" + Enter loads 18-module, 31-cable Introduction!
        QObject *patchDialog = window->findChild<QObject *>(QStringLiteral("patchDialog"));
        QVERIFY(patchDialog);
        QTest::keyClick(window, 'p');
        QTRY_VERIFY(patchDialog->property("opened").toBool());
        typeText(QStringLiteral("introduction"));
        QTest::qWait(40);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.patchName(), QStringLiteral("Introduction"));
        QCOMPARE(backend.moduleCount(), 18);
        QCOMPARE(backend.cableCount(), 31);
        QTRY_VERIFY(!patchDialog->property("visible").toBool());

        // --- 5. Custom interactive module widgets: GATE SEQ, PROB SEQ, JOYSTICK, SPACER ---
        backend.newRack();
        const QString gateSeqId = backend.addModule(QStringLiteral("gate-seq"), 1);
        const QString probSeqId = backend.addModule(QStringLiteral("prob-seq"), 1);
        const QString joyId = backend.addModule(QStringLiteral("joystick"), 1);
        const QString spacerId = backend.addModule(QStringLiteral("spacer"), 1);
        QVERIFY(!gateSeqId.isEmpty() && !probSeqId.isEmpty() && !joyId.isEmpty() && !spacerId.isEmpty());
        QTest::qWait(120);

        // GATE SEQ: click step cell (track 0, step 1) -> toggles cells[1] in pattern state & supports Undo!
        auto gateCellVal = [&]() -> double {
            const QVariantList pat = backend.moduleParams().value(gateSeqId).toMap().value(QStringLiteral("pattern")).toList();
            if (pat.isEmpty()) return -999.0;
            const QVariantList cells = pat.at(0).toMap().value(QStringLiteral("cells")).toList();
            return cells.size() > 1 ? cells.at(1).toDouble() : -999.0;
        };
        const double beforeCell = gateCellVal();
        QVERIFY(clickItem(QStringLiteral("gateseq-cell-") + gateSeqId + QStringLiteral("-0-1")));
        QTRY_VERIFY((gateCellVal() > 0.0) != (beforeCell > 0.0));
        QVERIFY(backend.undo());
        QCOMPARE(gateCellVal() > 0.0, beforeCell > 0.0);

        // GATE SEQ momentary FILL button: press -> 1.0, release -> 0.0!
        QQuickItem *fillBtn = item(window->contentItem(), QStringLiteral("button-") + gateSeqId + QStringLiteral("-fill"));
        QVERIFY(fillBtn);
        const QPoint fillPt = centerOf(fillBtn);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, fillPt);
        QTRY_COMPARE(backend.moduleParams().value(gateSeqId).toMap().value("fill").toDouble(), 1.0);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, fillPt);
        QTRY_COMPARE(backend.moduleParams().value(gateSeqId).toMap().value("fill").toDouble(), 0.0);

        // PROB SEQ: click enable toggle (step 0), probability bar (step 1), and ratchet cycler (step 2)!
        auto probStepField = [&](int stepIdx, const QString &field) -> int {
            const QVariantList steps = backend.moduleParams().value(probSeqId).toMap().value(QStringLiteral("steps")).toList();
            return stepIdx < steps.size() ? steps.at(stepIdx).toMap().value(field).toInt() : -1;
        };
        const int beforeEn = probStepField(0, QStringLiteral("enabled"));
        QVERIFY(clickItem(QStringLiteral("probseq-enable-") + probSeqId + QStringLiteral("-0")));
        QTRY_COMPARE(probStepField(0, QStringLiteral("enabled")), beforeEn ? 0 : 1);

        const int beforeRatch = probStepField(2, QStringLiteral("ratchets"));
        QVERIFY(clickItem(QStringLiteral("probseq-ratchet-") + probSeqId + QStringLiteral("-2")));
        QTRY_COMPARE(probStepField(2, QStringLiteral("ratchets")), (beforeRatch % 8) + 1);

        QQuickItem *probBar = item(window->contentItem(), QStringLiteral("probseq-prob-") + probSeqId + QStringLiteral("-1"));
        QVERIFY(probBar);
        // Click near bottom (75% down -> ~25% probability)
        const QPoint barClickPt = probBar->mapToScene(QPointF(probBar->width() * 0.5, probBar->height() * 0.75)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, barClickPt);
        QTRY_VERIFY(probStepField(1, QStringLiteral("probability")) <= 40);

        // JOYSTICK: drag 2D X/Y puck to top-right quadrant -> x > 0.3 and y > 0.3!
        QQuickItem *joyPad = item(window->contentItem(), QStringLiteral("joypad-") + joyId);
        QVERIFY(joyPad);
        const QPoint joyMid = centerOf(joyPad);
        const QPoint joyTopRight = joyPad->mapToScene(QPointF(joyPad->width() * 0.85, joyPad->height() * 0.15)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, joyMid);
        QTest::mouseMove(window, joyTopRight);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, joyTopRight);
        QTRY_VERIFY(backend.moduleParams().value(joyId).toMap().value("x").toDouble() > 0.3);
        QTRY_VERIFY(backend.moduleParams().value(joyId).toMap().value("y").toDouble() > 0.3);

        // SPACER: click bottom legend cycles artwork 0 -> 1 -> 2, scroll wheel resizes HP width live!
        QCOMPARE(backend.moduleParams().value(spacerId).toMap().value("style").toDouble(), 0.0);
        QVERIFY(clickItem(QStringLiteral("spacer-legend-") + spacerId));
        QTRY_COMPARE(backend.moduleParams().value(spacerId).toMap().value("style").toDouble(), 1.0);
        QVERIFY(clickItem(QStringLiteral("spacer-legend-") + spacerId));
        QTRY_COMPARE(backend.moduleParams().value(spacerId).toMap().value("style").toDouble(), 2.0);

        QQuickItem *spacerPanel = item(window->contentItem(), QStringLiteral("module-") + spacerId);
        QVERIFY(spacerPanel);
        QCOMPARE(spacerPanel->width(), 80.0); // 4HP * 20
        backend.setModuleParam(spacerId, QStringLiteral("hp"), 6.0, true);
        QTRY_COMPARE(spacerPanel->width(), 120.0); // 6HP * 20

        // --- 6. New Rack confirmation flow when dirty (Cancel -> stays, Discard & New -> clears) ---
        QVERIFY(backend.dirty());
        QObject *newRackDialog = window->findChild<QObject *>(QStringLiteral("newRackDialog"));
        QVERIFY(newRackDialog);
        QVERIFY(clickItem(QStringLiteral("newRackButton")));
        QTRY_VERIFY(newRackDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!newRackDialog->property("visible").toBool());
        QCOMPARE(backend.moduleCount(), 4); // Still intact after Cancel/Esc

        // Delete selected module via keyboard Delete key + Ctrl+Z undo
        backend.selectModule(joyId, false, false);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_COMPARE(backend.moduleCount(), 3);
        QTest::keyClick(window, 'z', Qt::ControlModifier);
        QTRY_COMPARE(backend.moduleCount(), 4);

        // Optional visual capture of custom widgets + rack when EURORACK_UI_SCREENSHOTS=1
        if (qEnvironmentVariableIntValue("EURORACK_UI_SCREENSHOTS") == 1) {
            QTest::qWait(80);
            window->grabWindow().save(QStringLiteral("/tmp/ui_test_custom_widgets.png"));
        }

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void patchLibraryDirectoriesScanPersistAndLoad() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString settingsFile = tempDir.filePath(QStringLiteral("settings.json"));
        const QString libDir = tempDir.filePath(QStringLiteral("My Patches"));
        const QString nestedDir = libDir + QStringLiteral("/ambient");
        QVERIFY(QDir().mkpath(nestedDir));

        // Write a real Patch Schema v3 JSON patch, a Patch Script .js file, and an index.json (must be ignored).
        {
            Backend seed(nullptr, false);
            seed.setPatchName(QStringLiteral("Library JSON Test"));
            QVERIFY(seed.savePatchToFile(libDir + QStringLiteral("/alpha.json")));
        }
        {
            QFile jsFile(nestedDir + QStringLiteral("/beta.js"));
            QVERIFY(jsFile.open(QIODevice::WriteOnly));
            jsFile.write("patch()\n"
                         "  .module('vco', 'vco1')\n"
                         "  .module('out', 'out1')\n"
                         "  .connect('vco1.ramp', 'out1.L')\n");
            jsFile.close();
        }
        {
            QFile indexFile(libDir + QStringLiteral("/index.json"));
            QVERIFY(indexFile.open(QIODevice::WriteOnly));
            indexFile.write("{\"patches\": [\"alpha.json\"]}");
            indexFile.close();
        }

        // First backend registers the directory via addPatchLibraryDir and persists atomically.
        {
            Backend backend(nullptr, false, nullptr, settingsFile);
            const int baseFactoryCount = backend.factoryPatches().size();
            QCOMPARE(backend.patchLibraryDirs().size(), 0);
            QCOMPARE(backend.allPatches().size(), baseFactoryCount);

            QVERIFY(!backend.addPatchLibraryDir(tempDir.filePath(QStringLiteral("missing-dir"))));
            QVERIFY(backend.addPatchLibraryDir(libDir));
            QCOMPARE(backend.patchLibraryDirs().size(), 1);
            QCOMPARE(backend.patchLibraryDirs().first().toMap().value(QStringLiteral("patchCount")).toInt(), 2);
            QCOMPARE(backend.allPatches().size(), baseFactoryCount + 2);
            QVERIFY(QFileInfo::exists(settingsFile));

            // Load both user patches directly from allPatches metadata.
            bool loadedJson = false;
            bool loadedJs = false;
            for (const QVariant &v : backend.allPatches()) {
                const QVariantMap item = v.toMap();
                if (item.value(QStringLiteral("source")).toString() != QStringLiteral("library"))
                    continue;
                const QString fp = item.value(QStringLiteral("filePath")).toString();
                if (fp.endsWith(QStringLiteral("alpha.json"))) {
                    QVERIFY(backend.loadPatchFromFile(fp));
                    loadedJson = true;
                } else if (fp.endsWith(QStringLiteral("beta.js"))) {
                    QVERIFY(backend.loadPatchFromFile(fp));
                    QCOMPARE(backend.moduleCount(), 2);
                    loadedJs = true;
                }
            }
            QVERIFY(loadedJson);
            QVERIFY(loadedJs);
        }

        // Second backend reloads settings.json automatically and removes the folder cleanly.
        {
            Backend reloaded(nullptr, false, nullptr, settingsFile);
            QCOMPARE(reloaded.patchLibraryDirs().size(), 1);
            const QString savedPath = reloaded.patchLibraryDirs().first().toMap().value(QStringLiteral("path")).toString();
            QVERIFY(reloaded.removePatchLibraryDir(savedPath));
            QCOMPARE(reloaded.patchLibraryDirs().size(), 0);
            QCOMPARE(reloaded.allPatches().size(), reloaded.factoryPatches().size());
        }
    }

    void orchestraExternalPluginLoadsAuditionsAndFitsProportionalHp() {
        const QString pluginDir = QCoreApplication::applicationDirPath() + QStringLiteral("/plugins");
        QVERIFY2(QDir(pluginDir).exists(), qPrintable(QStringLiteral("Missing built plugin dir: ") + pluginDir));

        eurorack::PluginRegistry reg;
        QString coreErr;
        QVERIFY2(eurorack::registerCorePlugin(reg, &coreErr), qPrintable(coreErr));

        QStringList loadErrors;
        const int loaded = reg.loadPluginsFromDirectory(pluginDir, &loadErrors);
        QVERIFY2(loadErrors.isEmpty(), qPrintable(loadErrors.join(QStringLiteral("; "))));
        QCOMPARE(loaded, 1);
        QVERIFY(reg.plugin(QStringLiteral("orchestra")) != nullptr);
        QCOMPARE(reg.plugin(QStringLiteral("orchestra"))->version, QStringLiteral("1.0.0"));

        const QStringList expectedIds = {
            QStringLiteral("orch-strings"), QStringLiteral("orch-brass"), QStringLiteral("orch-winds"),
            QStringLiteral("orch-timpani"), QStringLiteral("orch-harp"),  QStringLiteral("orch-choir"),
            QStringLiteral("orch-hall"),
        };
        for (const QString &id : expectedIds) {
            const eurorack::ModuleDefinition *def = reg.moduleDefinition(id);
            QVERIFY2(def != nullptr, qPrintable(QStringLiteral("Missing Orchestra module: ") + id));
            const QString expectedCat = (id == QStringLiteral("orch-hall")) ? QStringLiteral("effect") : QStringLiteral("voice");
            QCOMPARE(def->category, expectedCat);
            QCOMPARE(reg.pluginForModule(id), QStringLiteral("orchestra"));
        }

        // Verify external plugin translation catalog integrates live with Translator!
        {
            QTemporaryDir i18nDir;
            QVERIFY(i18nDir.isValid());
            const QString langFile = i18nDir.filePath(QStringLiteral("language"));
            {
                QFile f(langFile);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("da\n");
            }
            Translator plugTr(langFile);
            const eurorack::PluginManifest *orch = reg.plugin(QStringLiteral("orchestra"));
            QVERIFY(orch != nullptr);
            QVERIFY(!orch->translations.isEmpty());
            plugTr.registerPluginCatalog(orch->id, orch->translations, orch->translationDirectory);
            QCOMPARE(plugTr.translateDynamic(QStringLiteral("Orchestra")), QStringLiteral("Orkester"));
            QCOMPARE(plugTr.translateDynamic(QStringLiteral("STRINGS")), QStringLiteral("STRYGERE"));
            QCOMPARE(plugTr.translateDynamic(QStringLiteral("HALL")), QStringLiteral("KONCERTSAL"));
            plugTr.unregisterPluginCatalog(orch->id);
            QCOMPARE(plugTr.translateDynamic(QStringLiteral("STRINGS")), QStringLiteral("STRINGS"));
        }

        // Verify DSP invariants across 44.1 / 48 / 96 kHz for every Orchestra module.
        auto measureRmsPeak = [](const float *buf, int n, double *peakOut) {
            double sumSq = 0.0;
            double peak = 0.0;
            for (int i = 0; i < n; ++i) {
                if (!std::isfinite(buf[i]))
                    return -1.0;
                const double a = std::abs(static_cast<double>(buf[i]));
                peak = std::max(peak, a);
                sumSq += a * a;
            }
            if (peakOut)
                *peakOut = peak;
            return std::sqrt(sumSq / std::max(1, n));
        };

        for (int sr : {44100, 48000, 96000}) {
            constexpr int bs = 128;
            // 1. STRINGS: silent idle, audible stereo on gate, stereo decorrelation, reset
            {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-strings"))->createDsp(sr, bs);
                mod->process();
                double idlePeak = 0.0;
                QVERIFY(measureRmsPeak(mod->outputBuffer(QStringLiteral("outL")), bs, &idlePeak) >= 0.0);
                QCOMPARE(idlePeak, 0.0);

                float *gate = mod->inputBuffer(QStringLiteral("gate"));
                std::fill(gate, gate + bs, 10.0f);
                double peakL = 0.0, peakR = 0.0, rmsL = 0.0, diff = 0.0;
                for (int b = 0; b < 45; ++b) {
                    mod->process();
                    rmsL = measureRmsPeak(mod->outputBuffer(QStringLiteral("outL")), bs, &peakL);
                    QVERIFY(rmsL >= 0.0 && peakL <= 5.01);
                    QVERIFY(measureRmsPeak(mod->outputBuffer(QStringLiteral("outR")), bs, &peakR) >= 0.0 && peakR <= 5.01);
                }
                QVERIFY2(rmsL > 0.08, qPrintable(QStringLiteral("STRINGS too quiet: %1").arg(rmsL)));
                const float *oL = mod->outputBuffer(QStringLiteral("outL"));
                const float *oR = mod->outputBuffer(QStringLiteral("outR"));
                for (int i = 0; i < bs; ++i)
                    diff += std::abs(oL[i] - oR[i]);
                QVERIFY(diff > 1e-3);
                mod->reset();
                mod->process();
                QCOMPARE(mod->outputBuffer(QStringLiteral("outL"))[0], 0.0f);
            }

            // 2. BRASS: audible stereo bloom on gate, bounded ±5V
            {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-brass"))->createDsp(sr, bs);
                float *gate = mod->inputBuffer(QStringLiteral("gate"));
                std::fill(gate, gate + bs, 10.0f);
                double peak = 0.0, rms = 0.0;
                for (int b = 0; b < 45; ++b) {
                    mod->process();
                    rms = measureRmsPeak(mod->outputBuffer(QStringLiteral("outL")), bs, &peak);
                    QVERIFY(rms >= 0.0 && peak <= 5.01);
                }
                QVERIFY(rms > 0.08);
            }

            // 3. WINDS: all 3 bore modes (FLT/CLR/OBO) audible and bounded
            for (double bore : {0.0, 1.0, 2.0}) {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-winds"))->createDsp(sr, bs);
                mod->setParam(QStringLiteral("bore"), bore);
                float *gate = mod->inputBuffer(QStringLiteral("gate"));
                std::fill(gate, gate + bs, 10.0f);
                double peak = 0.0, rms = 0.0;
                for (int b = 0; b < 30; ++b) {
                    mod->process();
                    rms = measureRmsPeak(mod->outputBuffer(QStringLiteral("out")), bs, &peak);
                    QVERIFY(rms >= 0.0 && peak <= 5.01);
                }
                QVERIFY(rms > 0.08);
            }

            // 4. TIMPANI: trigger strike rings, damp gate silences rapidly
            {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-timpani"))->createDsp(sr, bs);
                float *trig = mod->inputBuffer(QStringLiteral("trig"));
                float *damp = mod->inputBuffer(QStringLiteral("damp"));
                std::fill(trig, trig + bs, 10.0f);
                mod->process();
                std::fill(trig, trig + bs, 0.0f);
                double ringPeak = 0.0;
                for (int b = 0; b < 12; ++b) {
                    mod->process();
                    double p = 0.0;
                    QVERIFY(measureRmsPeak(mod->outputBuffer(QStringLiteral("out")), bs, &p) >= 0.0 && p <= 5.01);
                    ringPeak = std::max(ringPeak, p);
                }
                QVERIFY(ringPeak > 0.3);

                std::fill(damp, damp + bs, 10.0f);
                double dampedRms = 1.0;
                const int dampBlocks = static_cast<int>((0.35 * sr) / bs);
                for (int b = 0; b < dampBlocks; ++b) {
                    mod->process();
                    double p = 0.0;
                    dampedRms = measureRmsPeak(mod->outputBuffer(QStringLiteral("out")), bs, &p);
                    QVERIFY(dampedRms >= 0.0 && p <= 5.01);
                }
                QVERIFY(dampedRms < 0.05);
            }

            // 5. HARP: 4-voice polyphonic pluck rings in stereo
            {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-harp"))->createDsp(sr, bs);
                float *trig = mod->inputBuffer(QStringLiteral("trig"));
                float *voct = mod->inputBuffer(QStringLiteral("vOct"));
                double peak = 0.0;
                for (int n = 0; n < 4; ++n) {
                    std::fill(voct, voct + bs, static_cast<float>(n * 0.25));
                    std::fill(trig, trig + bs, 10.0f);
                    mod->process();
                    std::fill(trig, trig + bs, 0.0f);
                    for (int b = 0; b < 6; ++b) {
                        mod->process();
                        double p = 0.0;
                        QVERIFY(measureRmsPeak(mod->outputBuffer(QStringLiteral("outL")), bs, &p) >= 0.0 && p <= 5.01);
                        peak = std::max(peak, p);
                    }
                }
                QVERIFY(peak > 0.15);
            }

            // 6. CHOIR: audible stereo vowel formants across SOP/BAS
            for (double v : {0.0, 3.0}) {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-choir"))->createDsp(sr, bs);
                mod->setParam(QStringLiteral("voice"), v);
                mod->setParam(QStringLiteral("vowel"), v > 1.0 ? 0.85 : 0.15);
                float *gate = mod->inputBuffer(QStringLiteral("gate"));
                std::fill(gate, gate + bs, 10.0f);
                double peak = 0.0, rms = 0.0;
                const int choirBlocks = std::max(60, static_cast<int>((0.35 * sr) / bs));
                for (int b = 0; b < choirBlocks; ++b) {
                    mod->process();
                    rms = measureRmsPeak(mod->outputBuffer(QStringLiteral("outL")), bs, &peak);
                    QVERIFY(rms >= 0.0 && peak <= 5.01);
                }
                QVERIFY(rms > 0.05);
            }

            // 7. HALL: mono-in produces stereo wet tail, finite at decay=1.0, reset clears tail
            {
                auto mod = reg.moduleDefinition(QStringLiteral("orch-hall"))->createDsp(sr, bs);
                mod->setParam(QStringLiteral("decay"), 1.0);
                mod->setParam(QStringLiteral("mix"), 1.0);
                float *inL = mod->inputBuffer(QStringLiteral("inL"));
                std::fill(inL, inL + bs, 3.0f);
                mod->process();
                std::fill(inL, inL + bs, 0.0f);
                double tailRmsL = 0.0, tailRmsR = 0.0, peak = 0.0;
                for (int b = 0; b < 35; ++b) {
                    mod->process();
                    tailRmsL = measureRmsPeak(mod->outputBuffer(QStringLiteral("outL")), bs, &peak);
                    QVERIFY(tailRmsL >= 0.0 && peak <= 5.01);
                    tailRmsR = measureRmsPeak(mod->outputBuffer(QStringLiteral("outR")), bs, &peak);
                    QVERIFY(tailRmsR >= 0.0 && peak <= 5.01);
                }
                QVERIFY(tailRmsL > 0.01 && tailRmsR > 0.01);
                mod->reset();
                mod->process();
                QCOMPARE(mod->outputBuffer(QStringLiteral("outL"))[0], 0.0f);
            }
        }

        // Verify live Backend plugin discovery, Patch Schema v3 dependency tracking, and full Orchestra audio render!
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        Backend backend(nullptr, true, nullptr, tempDir.filePath(QStringLiteral("settings.json")));
        QVERIFY(backend.pluginRegistry().plugin(QStringLiteral("orchestra")) != nullptr);

        backend.newRack();
        const QString clk = backend.addModule(QStringLiteral("clk"), 1);
        const QString str = backend.addModule(QStringLiteral("orch-strings"), 1);
        const QString brs = backend.addModule(QStringLiteral("orch-brass"), 1);
        const QString tmp = backend.addModule(QStringLiteral("orch-timpani"), 1);
        const QString hrp = backend.addModule(QStringLiteral("orch-harp"), 1);
        const QString mix = backend.addModule(QStringLiteral("mix"), 1);
        const QString hall = backend.addModule(QStringLiteral("orch-hall"), 1);
        const QString out = backend.addModule(QStringLiteral("out"), 1);
        QVERIFY(!str.isEmpty() && !brs.isEmpty() && !tmp.isEmpty() && !hrp.isEmpty() && !hall.isEmpty());

        QVERIFY(backend.connectCable(clk, QStringLiteral("clock"), str, QStringLiteral("gate")));
        QVERIFY(backend.connectCable(clk, QStringLiteral("clock"), brs, QStringLiteral("gate")));
        QVERIFY(backend.connectCable(clk, QStringLiteral("clock"), tmp, QStringLiteral("trig")));
        QVERIFY(backend.connectCable(clk, QStringLiteral("clock"), hrp, QStringLiteral("trig")));
        QVERIFY(backend.connectCable(str, QStringLiteral("outL"), mix, QStringLiteral("in1")));
        QVERIFY(backend.connectCable(brs, QStringLiteral("outL"), mix, QStringLiteral("in2")));
        QVERIFY(backend.connectCable(tmp, QStringLiteral("out"), mix, QStringLiteral("in3")));
        QVERIFY(backend.connectCable(hrp, QStringLiteral("outL"), mix, QStringLiteral("in4")));
        QVERIFY(backend.connectCable(mix, QStringLiteral("out"), hall, QStringLiteral("inL")));
        QVERIFY(backend.connectCable(hall, QStringLiteral("outL"), out, QStringLiteral("L")));
        QVERIFY(backend.connectCable(hall, QStringLiteral("outR"), out, QStringLiteral("R")));

        // Patch Schema v3 must declare both core and orchestra plugins and round-trip cleanly.
        const QByteArray json = backend.serializePatchJson();
        const QJsonObject root = QJsonDocument::fromJson(json).object();
        const QJsonObject stateObj = root.contains(QStringLiteral("state")) ? root.value(QStringLiteral("state")).toObject() : root;
        const QJsonObject pluginsObj = stateObj.value(QStringLiteral("plugins")).toObject();
        QCOMPARE(pluginsObj.value(QStringLiteral("core")).toInt(), 1);
        QCOMPARE(pluginsObj.value(QStringLiteral("orchestra")).toInt(), 1);
        QVERIFY(backend.loadPatchJson(json, QStringLiteral("Orchestra Ensemble")));

        std::vector<float> stereo(48000 * 2, 0.0f);
        backend.renderOfflineFrames(stereo.data(), 48000);
        double orchPeak = 0.0;
        for (float s : stereo) {
            QVERIFY(std::isfinite(s));
            orchPeak = std::max(orchPeak, std::abs(static_cast<double>(s)));
        }
        QVERIFY2(orchPeak > 0.05, qPrintable(QStringLiteral("Orchestra rack rendered silent: %1").arg(orchPeak)));

        // Verify all 7 Orchestra panels fit strictly inside their proportional HP bounds in QML!
        QTemporaryDir langDir;
        QVERIFY(langDir.isValid());
        Theme theme(langDir.path(), nullptr, QStringLiteral("/nonexistent/hyprctl"));
        Translator translator(langDir.filePath(QStringLiteral("language")));
        QCoreApplication::installTranslator(&translator);

        QQmlApplicationEngine engine;
        QTimer postSwitchGcTimer;
        postSwitchGcTimer.setSingleShot(true);
        postSwitchGcTimer.setInterval(20);
        QObject::connect(&postSwitchGcTimer, &QTimer::timeout, &engine, [&engine]() {
            engine.collectGarbage();
        });
        QObject::connect(&backend, &Backend::patchLoaded, &postSwitchGcTimer,
                         qOverload<>(&QTimer::start));
        QStringList warnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &errs) {
            for (const QQmlError &e : errs)
                warnings.append(e.toString());
        });
        engine.rootContext()->setContextProperty(QStringLiteral("translator"), &translator);
        engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1440, 900);
        QTest::qWait(80);

        backend.newRack();
        for (const QString &id : expectedIds)
            QVERIFY(!backend.addModule(id, 1).isEmpty());
        QTest::qWait(80);

        QList<QQuickItem *> panels;
        std::function<void(QQuickItem *)> collectPanels = [&](QQuickItem *n) {
            if (!n) return;
            if (n->objectName().startsWith(QStringLiteral("module-")))
                panels.append(n);
            for (QQuickItem *c : n->childItems())
                collectPanels(c);
        };
        collectPanels(window->contentItem());
        QCOMPARE(panels.size(), expectedIds.size());
        for (QQuickItem *panel : panels) {
            QList<QQuickItem *> jacks;
            std::function<void(QQuickItem *)> collectJacks = [&](QQuickItem *n) {
                if (!n) return;
                if (n->objectName().startsWith(QStringLiteral("jack-")))
                    jacks.append(n);
                for (QQuickItem *c : n->childItems())
                    collectJacks(c);
            };
            collectJacks(panel);
            for (QQuickItem *j : jacks) {
                const QPointF br = j->mapToItem(panel, QPointF(j->width(), j->height()));
                QVERIFY2(br.x() <= panel->width() + 2.0 && br.y() <= panel->height() + 2.0,
                         qPrintable(QStringLiteral("Cropped jack %1 in %2").arg(j->objectName(), panel->objectName())));
            }
        }
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void livePatchSwitchingWhileAudioPlayingNeverCrashes() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        Backend backend(nullptr, true, nullptr, tempDir.filePath(QStringLiteral("settings.json")));

        Theme theme(tempDir.path(), nullptr, QStringLiteral("/nonexistent/hyprctl"));
        Translator translator(tempDir.filePath(QStringLiteral("language")));
        QCoreApplication::installTranslator(&translator);

        QQmlApplicationEngine engine;
        QTimer postSwitchGcTimer;
        postSwitchGcTimer.setSingleShot(true);
        postSwitchGcTimer.setInterval(20);
        QObject::connect(&postSwitchGcTimer, &QTimer::timeout, &engine, [&engine]() {
            engine.collectGarbage();
        });
        QObject::connect(&backend, &Backend::patchLoaded, &postSwitchGcTimer,
                         qOverload<>(&QTimer::start));
        QStringList warnings;
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &errs) {
            for (const QQmlError &e : errs)
                warnings.append(e.toString());
        });
        engine.rootContext()->setContextProperty(QStringLiteral("translator"), &translator);
        engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
        QVERIFY(window);
        window->resize(1280, 800);
        QTest::qWait(50);

        // Simulate PipeWire's real-time audio thread rendering continuously during rapid patch switches.
        std::atomic<bool> stopAudio{false};
        std::atomic<int> blocksRendered{0};
        std::atomic<int> nonFiniteCount{0};
        std::thread audioThread([&]() {
            std::array<float, 512> stereo{};
            while (!stopAudio.load(std::memory_order_acquire)) {
                backend.engine().renderInterleaved(stereo.data(), 256);
                for (float s : stereo) {
                    if (!std::isfinite(s))
                        nonFiniteCount.fetch_add(1, std::memory_order_relaxed);
                }
                blocksRendered.fetch_add(1, std::memory_order_relaxed);
                QThread::usleep(600);
            }
        });

        const int totalFactory = backend.factoryPatches().size();
        const QList<int> switchSeq = {0, 5, 6, 2, 1, 4, 3, 5, 0, totalFactory > 20 ? 20 : 0, 5, 0};
        for (int idx : switchSeq) {
            if (idx < 0 || idx >= totalFactory)
                continue;
            QVERIFY(backend.loadFactoryPatch(idx));
            backend.refreshTelemetryNow();
            const QVariantList mods = backend.modules();
            if (!mods.isEmpty()) {
                const QString firstId = mods.first().toMap().value(QStringLiteral("id")).toString();
                backend.setHoveredJack(firstId, QStringLiteral("out"), true);
                backend.refreshTelemetryNow();
            }
            QTest::qWait(25);
        }

        // Also stress-switch across real user library patches if present locally (including huge 100+ module patches).
        const QString userPatchesDir = QDir::homePath() + QStringLiteral("/Music/Eurorack/Patches");
        if (QDir(userPatchesDir).exists()) {
            auto readRssMb = []() -> double {
                QFile f(QStringLiteral("/proc/self/status"));
                if (!f.open(QIODevice::ReadOnly)) return 0.0;
                const QList<QByteArray> lines = f.readAll().split('\n');
                for (const QByteArray &line : lines) {
                    if (line.startsWith("VmRSS:")) {
                        const QList<QByteArray> parts = line.simplified().split(' ');
                        if (parts.size() >= 2)
                            return parts[1].toDouble() / 1024.0;
                    }
                }
                return 0.0;
            };
            const QStringList files = QDir(userPatchesDir).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
            int checked = 0;
            for (const QString &fn : files) {
                if (checked >= 15)
                    break;
                QElapsedTimer t;
                t.start();
                const bool ok = backend.loadPatchFromFile(userPatchesDir + QLatin1Char('/') + fn);
                const qint64 loadMs = t.elapsed();
                t.restart();
                QTest::qWait(50);
                const qint64 uiMs = t.elapsed();
                backend.refreshTelemetryNow();
                if (qEnvironmentVariableIntValue("EURORACK_PROFILE_SWITCH") == 1) {
                    std::function<int(QQuickItem *)> countVisual = [&](QQuickItem *n) {
                        int c = 1;
                        for (QQuickItem *ch : n->childItems())
                            c += countVisual(ch);
                        return c;
                    };
                    const int itemCount = countVisual(window->contentItem());
                    qInfo().noquote() << QStringLiteral("[%1] %2 ok=%3 mods=%4 cables=%5 load=%6ms ui=%7ms items=%8 rss=%9MB")
                        .arg(checked).arg(fn).arg(ok).arg(backend.moduleCount()).arg(backend.cableCount())
                        .arg(loadMs).arg(uiMs).arg(itemCount).arg(readRssMb(), 0, 'f', 1);
                }
                ++checked;
            }
        }

        stopAudio.store(true, std::memory_order_release);
        audioThread.join();

        QVERIFY(blocksRendered.load() > 20);
        QCOMPARE(nonFiniteCount.load(), 0);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void everyModuleHasBoundedBlock0Latency() {
        // Guards against lazy first-block table initialization on PipeWire's RT thread,
        // which would trip Linux rtkit's RLIMIT_RTTIME (200 ms SIGKILL).
        Backend backend(nullptr, true);
        const auto defs = backend.pluginRegistry().allModuleDefinitions();
        QVERIFY(defs.size() >= 94);

        for (const eurorack::ModuleDefinition *def : defs) {
            auto dsp = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY2(dsp != nullptr, qPrintable(def->id));
            for (const eurorack::PortDef &p : def->ui.inputs) {
                if (float *buf = dsp->inputBuffer(p.port)) {
                    for (int i = 0; i < eurorack::kBlockSize; ++i)
                        buf[i] = static_cast<float>(2.0 * std::sin(0.11 * i));
                }
            }
            QElapsedTimer t;
            t.start();
            dsp->process();
            const qint64 elapsedUs = t.nsecsElapsed() / 1000;
            QVERIFY2(elapsedUs < 5000,
                     qPrintable(QStringLiteral("Module %1 Block-0 took %2 us (must stay < 5000 us for RT safety)")
                                    .arg(def->id)
                                    .arg(elapsedUs)));
        }
    }

    void audioAnalysisCoversWasmParityAndMasteringForensics() {
        constexpr int sr = 48000;

        // 1. 4x oversampled true-peak catches intersample peak on 45-deg shifted fs/4 sine.
        {
            constexpr int n = 4096;
            std::vector<float> sig(n);
            const double amp = 1.0 / std::sqrt(2.0);
            for (int i = 0; i < n; ++i)
                sig[static_cast<size_t>(i)] = static_cast<float>(
                    std::sin(eurorack::kPi * 0.5 * i + eurorack::kPi * 0.25));
            const auto rep = eurorack::analyzeStereoAudio(sig.data(), sig.data(), n, sr);
            QCOMPARE(rep.schemaVersion, 2);
            QVERIFY2(std::abs(rep.peakL - amp) < 0.01, qPrintable(QString::number(rep.peakL)));
            QVERIFY2(rep.truePeakL > 0.97 && rep.truePeakL < 1.03,
                     qPrintable(QStringLiteral("Expected intersample truePeak ~1.0, got %1").arg(rep.truePeakL)));
            QVERIFY(rep.truePeakDbtp > rep.peakDbfs + 2.5);
        }

        // 2. Calibrated 1 kHz stereo sine -> EBU R128 gated M/S/I LUFS + LRA.
        {
            constexpr int n = sr * 4; // 4 s so 3 s short-term window activates
            std::vector<float> sig(n);
            const double peak = std::pow(10.0, -15.0 / 20.0); // RMS ~ -18 dBFS
            for (int i = 0; i < n; ++i)
                sig[static_cast<size_t>(i)] = static_cast<float>(peak * std::sin(eurorack::kTwoPi * 1000.0 * i / sr));
            const auto rep = eurorack::analyzeStereoAudio(sig.data(), sig.data(), n, sr);
            QVERIFY2(rep.integratedLufs > -16.5 && rep.integratedLufs < -13.5,
                     qPrintable(QString::number(rep.integratedLufs)));
            QVERIFY(std::abs(rep.momentaryLufsMax - rep.integratedLufs) < 0.8);
            QVERIFY(std::abs(rep.shortTermLufsMax - rep.integratedLufs) < 0.8);
            QVERIFY(rep.loudnessRangeLu < 0.5);
            QCOMPARE(rep.clickCount, 0);
            QVERIFY(rep.silenceRatio < 0.01);
        }

        // 3. Asymmetric L (220 Hz sine) vs R (white noise) -> independent per-channel spectra & M/S.
        {
            constexpr int n = sr * 2;
            std::vector<float> l(n), r(n);
            uint32_t rng = 0x12345678u;
            for (int i = 0; i < n; ++i) {
                rng = rng * 1664525u + 1013904223u;
                const double noise = (static_cast<double>(rng) / 2147483648.0 - 1.0) * 0.35;
                l[static_cast<size_t>(i)] = static_cast<float>(0.35 * std::sin(eurorack::kTwoPi * 220.0 * i / sr));
                r[static_cast<size_t>(i)] = static_cast<float>(noise);
            }
            const auto rep = eurorack::analyzeStereoAudio(l.data(), r.data(), n, sr);
            QVERIFY(rep.spectralCentroidRHz > rep.spectralCentroidLHz * 5.0);
            QVERIFY(rep.spectralFlatnessL < 0.05);
            QVERIFY(rep.spectralFlatnessR > 0.45);
            QVERIFY(rep.midRms > 0.05 && rep.sideRms > 0.05);
            QVERIFY(rep.sideToMidRatio > 0.5 && rep.sideToMidRatio < 1.8);
        }

        // 4. Opposite-polarity 100 Hz sine -> sub correlation ~ -1 and severe mono-sum loss.
        {
            constexpr int n = sr;
            std::vector<float> l(n), r(n);
            for (int i = 0; i < n; ++i) {
                const float s = static_cast<float>(0.4 * std::sin(eurorack::kTwoPi * 100.0 * i / sr));
                l[static_cast<size_t>(i)] = s;
                r[static_cast<size_t>(i)] = -s;
            }
            const auto rep = eurorack::analyzeStereoAudio(l.data(), r.data(), n, sr);
            QVERIFY(rep.correlation < -0.99);
            QVERIFY(rep.lowEndCorrelation < -0.98);
            QVERIFY(rep.monoSumLossDb > 30.0);
        }

        // 5. Abrupt step discontinuity triggers clickCount >= 1.
        {
            constexpr int n = sr / 2;
            std::vector<float> sig(n, 0.0f);
            for (int i = 0; i < n; ++i)
                sig[static_cast<size_t>(i)] = static_cast<float>(0.15 * std::sin(eurorack::kTwoPi * 120.0 * i / sr));
            sig[n / 2] += 0.85f;
            const auto rep = eurorack::analyzeStereoAudio(sig.data(), sig.data(), n, sr);
            QVERIFY2(rep.clickCount >= 1, qPrintable(QString::number(rep.clickCount)));
        }

        // 6. D minor triad -> high tonality, D minor key estimate, 12-bin chroma.
        {
            constexpr int n = sr * 2;
            std::vector<float> sig(n);
            for (int i = 0; i < n; ++i) {
                const double t = static_cast<double>(i) / sr;
                const double v = 0.22 * std::sin(eurorack::kTwoPi * 293.665 * t)  // D4
                                 + 0.18 * std::sin(eurorack::kTwoPi * 349.228 * t) // F4
                                 + 0.20 * std::sin(eurorack::kTwoPi * 440.0 * t)   // A4
                                 + 0.12 * std::sin(eurorack::kTwoPi * 146.832 * t); // D3
                sig[static_cast<size_t>(i)] = static_cast<float>(v);
            }
            const auto rep = eurorack::analyzeStereoAudio(sig.data(), sig.data(), n, sr);
            QCOMPARE(static_cast<int>(rep.chromaEnergy.size()), 12);
            QVERIFY(rep.tonalityScore > 0.70);
            QVERIFY(rep.spectralFlatness < 0.05);
            QCOMPARE(rep.estimatedKey, QStringLiteral("D minor"));
            QVERIFY(rep.keyConfidence > 0.45);
            QVERIFY(rep.spectralContrastDb > 12.0);
            QVERIFY2(std::abs(rep.tuningOffsetCents) < 4.0, qPrintable(QString::number(rep.tuningOffsetCents)));
            QVERIFY2(rep.intonationErrorCents < 4.0, qPrintable(QString::number(rep.intonationErrorCents)));
            QVERIFY(rep.inTuneRatio > 0.95);
            QVERIFY(rep.scaleFitRatio > 0.95);
        }

        // 7. Out-of-tune dual-oscillator test (+35 cents global & clashing detuned pair).
        {
            constexpr int n = sr * 2;
            std::vector<float> sharp(n), clash(n);
            const double fA_sharp = 440.0 * std::pow(2.0, 35.0 / 1200.0);
            const double fE_sharp = 659.255 * std::pow(2.0, 35.0 / 1200.0);
            const double fClash = 440.0 * std::pow(2.0, 40.0 / 1200.0);
            for (int i = 0; i < n; ++i) {
                const double t = static_cast<double>(i) / sr;
                sharp[static_cast<size_t>(i)] = static_cast<float>(
                    0.3 * std::sin(eurorack::kTwoPi * fA_sharp * t)
                    + 0.25 * std::sin(eurorack::kTwoPi * fE_sharp * t));
                clash[static_cast<size_t>(i)] = static_cast<float>(
                    0.3 * std::sin(eurorack::kTwoPi * 261.626 * t)
                    + 0.3 * std::sin(eurorack::kTwoPi * fClash * t));
            }
            const auto repS = eurorack::analyzeStereoAudio(sharp.data(), sharp.data(), n, sr);
            QVERIFY2(repS.tuningOffsetCents > 28.0 && repS.tuningOffsetCents < 42.0,
                     qPrintable(QString::number(repS.tuningOffsetCents)));
            QVERIFY(repS.inTuneRatio < 0.15);

            const auto repC = eurorack::analyzeStereoAudio(clash.data(), clash.data(), n, sr);
            QVERIFY2(repC.intonationErrorCents > 14.0, qPrintable(QString::number(repC.intonationErrorCents)));
        }
    }

    void socketInspectionCatchesInOutClippingAndUnroutedAudio() {
        Backend backend(nullptr, true);

        // Clean patch: single raw vco -> vca (0.6 gain) -> out (zero false-positive clips on nominal VCO!).
        backend.newRack();
        const QString vco1 = backend.addModule(QStringLiteral("vco"), 1);
        const QString vca1 = backend.addModule(QStringLiteral("vca"), 1);
        const QString out1 = backend.addModule(QStringLiteral("out"), 1);
        QVERIFY(backend.setModuleParam(vca1, QStringLiteral("ch1Gain"), 0.6));
        QVERIFY(backend.connectCable(vco1, QStringLiteral("ramp"), vca1, QStringLiteral("ch1In")));
        QVERIFY(backend.connectCable(vca1, QStringLiteral("ch1Out"), out1, QStringLiteral("L")));
        QVERIFY(backend.connectCable(vca1, QStringLiteral("ch1Out"), out1, QStringLiteral("R")));

        const QJsonObject cleanRep = eurorack::RackEngine::inspectAllModules(
            &backend.pluginRegistry(), nullptr, backend.topology(), 48000, 1.0, 2);
        QVERIFY(cleanRep.value(QStringLiteral("inputPortCount")).toInt() >= 3);
        QVERIFY(cleanRep.value(QStringLiteral("outputPortCount")).toInt() >= 2);
        QCOMPARE(cleanRep.value(QStringLiteral("clippedPortCount")).toInt(), 0);
        QCOMPARE(cleanRep.value(QStringLiteral("unroutedOutputs")).toArray().size(), 0);

        // Overdriven patch: 3 hot oscillators summed at lvl=1.0 in mix -> vcf.audio & out.L + 1 uncabled vco.
        backend.newRack();
        const QString o1 = backend.addModule(QStringLiteral("vco"), 1);
        const QString o2 = backend.addModule(QStringLiteral("vco"), 1);
        const QString o3 = backend.addModule(QStringLiteral("vco"), 1);
        const QString orphan = backend.addModule(QStringLiteral("vco"), 1);
        const QString mix = backend.addModule(QStringLiteral("mix"), 1);
        const QString vcf = backend.addModule(QStringLiteral("vcf"), 1);
        const QString out = backend.addModule(QStringLiteral("out"), 1);
        QVERIFY(backend.setModuleParam(mix, QStringLiteral("lvl1"), 1.0));
        QVERIFY(backend.setModuleParam(mix, QStringLiteral("lvl2"), 1.0));
        QVERIFY(backend.setModuleParam(mix, QStringLiteral("lvl3"), 1.0));
        QVERIFY(backend.connectCable(o1, QStringLiteral("ramp"), mix, QStringLiteral("in1")));
        QVERIFY(backend.connectCable(o2, QStringLiteral("ramp"), mix, QStringLiteral("in2")));
        QVERIFY(backend.connectCable(o3, QStringLiteral("ramp"), mix, QStringLiteral("in3")));
        QVERIFY(backend.connectCable(mix, QStringLiteral("out"), vcf, QStringLiteral("audio")));
        QVERIFY(backend.connectCable(mix, QStringLiteral("out"), out, QStringLiteral("L")));
        QVERIFY(backend.connectCable(vcf, QStringLiteral("lpf"), out, QStringLiteral("R")));

        const QJsonObject hotRep = eurorack::RackEngine::inspectAllModules(
            &backend.pluginRegistry(), nullptr, backend.topology(), 48000, 1.0, 2);
        const QJsonArray clipped = hotRep.value(QStringLiteral("clippedPorts")).toArray();
        QVERIFY2(clipped.size() >= 2, qPrintable(QString::number(clipped.size())));
        bool sawVcfInOverrun = false;
        bool sawOutLOverrun = false;
        for (const QJsonValue &v : clipped) {
            const QJsonObject c = v.toObject();
            if (c.value(QStringLiteral("port")).toString() == vcf + QStringLiteral(".audio")
                && c.value(QStringLiteral("direction")).toString() == QStringLiteral("in")
                && c.value(QStringLiteral("reason")).toString() == QStringLiteral("rail-overrun")) {
                sawVcfInOverrun = true;
            }
            if (c.value(QStringLiteral("port")).toString() == out + QStringLiteral(".L")
                && c.value(QStringLiteral("direction")).toString() == QStringLiteral("in")) {
                sawOutLOverrun = true;
            }
        }
        QVERIFY(sawVcfInOverrun);
        QVERIFY(sawOutLOverrun);

        const QJsonArray unrouted = hotRep.value(QStringLiteral("unroutedOutputs")).toArray();
        QVERIFY(!unrouted.isEmpty());
        QCOMPARE(unrouted.first().toObject().value(QStringLiteral("moduleId")).toString(), orphan);

        // Backend diagnostics model converts report into structured Code-panel rows.
        backend.applySocketInspectionReport(hotRep);
        QVERIFY(backend.socketClippedCount() >= 2);
        QVERIFY(backend.socketDiagnosticCount() >= 3);

        // Wait-free RT hover probe captures rail overrun across multi-block render.
        backend.engine().setHoverProbe(vcf, QStringLiteral("audio"), false);
        std::vector<float> tmp(4096 * 2, 0.0f);
        backend.renderOfflineFrames(tmp.data(), 4096);
        const eurorack::SocketProbeReading pr = backend.engine().hoverProbeReading();
        QVERIFY(pr.valid);
        QVERIFY(pr.clipped);
        QVERIFY(pr.overrunSamples > 0);
        QCOMPARE(pr.clipReason, QStringLiteral("rail-overrun"));
        QVERIFY(pr.headroomDb < 0.0);
    }

    void testMcpAsyncOfflineToolsKeepEventLoopResponsive() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath(QStringLiteral("mcp-async.sock"));

        Backend backend(nullptr, false);
        McpServer server(&backend, sockPath);
        QVERIFY(server.startListening());

        QLocalSocket client;
        client.connectToServer(sockPath);
        QVERIFY(client.waitForConnected(2000));

        QList<QJsonObject> responses;
        QByteArray rxBuf;
        QObject::connect(&client, &QLocalSocket::readyRead, &client, [&]() {
            rxBuf.append(client.readAll());
            while (true) {
                const qsizetype nl = rxBuf.indexOf('\n');
                if (nl < 0)
                    break;
                const QByteArray line = rxBuf.left(nl).trimmed();
                rxBuf.remove(0, nl + 1);
                if (!line.isEmpty())
                    responses.append(QJsonDocument::fromJson(line).object());
            }
        });

        int timerTicks = 0;
        QTimer heartbeat;
        heartbeat.setInterval(5);
        QObject::connect(&heartbeat, &QTimer::timeout, &heartbeat, [&]() { ++timerTicks; });
        heartbeat.start();

        // Pipeline heavy offline inspect_modules + follow-up ping + measure_audio to verify
        // both non-blocking worker offload and strict per-socket FIFO ordering.
        const int rev = backend.rackRevision();
        const QJsonObject reqInspect{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("tools/call")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("inspect_modules")},
                {QStringLiteral("arguments"), QJsonObject{
                    {QStringLiteral("durationSeconds"), 4.0},
                    {QStringLiteral("windows"), 2}
                }}
            }}
        };
        const QJsonObject reqPing{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 2},
            {QStringLiteral("method"), QStringLiteral("ping")}
        };
        const QJsonObject reqMeasure{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 3},
            {QStringLiteral("method"), QStringLiteral("tools/call")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("name"), QStringLiteral("measure_audio")},
                {QStringLiteral("arguments"), QJsonObject{
                    {QStringLiteral("expectedRevision"), rev},
                    {QStringLiteral("durationSeconds"), 1.0}
                }}
            }}
        };

        client.write(QJsonDocument(reqInspect).toJson(QJsonDocument::Compact) + "\n"
                     + QJsonDocument(reqPing).toJson(QJsonDocument::Compact) + "\n"
                     + QJsonDocument(reqMeasure).toJson(QJsonDocument::Compact) + "\n");
        client.flush();

        QTRY_VERIFY_WITH_TIMEOUT(responses.size() == 3, 15000);
        heartbeat.stop();

        // Strict FIFO order preserved across async worker replies.
        QCOMPARE(responses[0].value(QStringLiteral("id")).toInt(), 1);
        QCOMPARE(responses[1].value(QStringLiteral("id")).toInt(), 2);
        QCOMPARE(responses[2].value(QStringLiteral("id")).toInt(), 3);

        const QJsonObject inspectSc =
            responses[0].value(QStringLiteral("result")).toObject().value(QStringLiteral("structuredContent")).toObject();
        QVERIFY(!inspectSc.contains(QStringLiteral("error")));
        QCOMPARE(inspectSc.value(QStringLiteral("revision")).toInt(), rev);
        QVERIFY(inspectSc.contains(QStringLiteral("fullReport")));

        const QJsonObject measureSc =
            responses[2].value(QStringLiteral("result")).toObject().value(QStringLiteral("structuredContent")).toObject();
        QVERIFY(!measureSc.contains(QStringLiteral("error")));
        QCOMPARE(measureSc.value(QStringLiteral("revision")).toInt(), rev);
        QVERIFY(measureSc.contains(QStringLiteral("report")));

        // Main event loop stayed responsive during the offline worker renders.
        QVERIFY2(timerTicks >= 2, qPrintable(QStringLiteral("Expected heartbeat ticks during async render, got %1").arg(timerTicks)));
    }

    void recModuleRecordsLosslessSeparatedTakesAndFlushesSafely() {
        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QByteArray prevRecDir = qgetenv("EURORACK_REC_DIR");
        qputenv("EURORACK_REC_DIR", tmpDir.path().toUtf8());
        auto restoreEnv = qScopeGuard([&]() {
            if (prevRecDir.isEmpty())
                qunsetenv("EURORACK_REC_DIR");
            else
                qputenv("EURORACK_REC_DIR", prevRecDir);
        });

        auto readWav = [](const QString &path, SF_INFO &info) -> std::vector<float> {
            info = {};
            SNDFILE *sf = sf_open(path.toUtf8().constData(), SFM_READ, &info);
            if (!sf)
                return {};
            std::vector<float> data(static_cast<size_t>(info.frames * info.channels), 0.0f);
            const sf_count_t got = sf_readf_float(sf, data.data(), info.frames);
            sf_close(sf);
            data.resize(static_cast<size_t>(got * info.channels));
            return data;
        };

        // 1. Offline stereo render exceeding RecModule's ring capacity (zero dropped frames, exact 24-bit WAV).
        {
            Backend backend(nullptr, true);
            const QByteArray patch = R"json({
              "version": 3,
              "plugins": {"core": 1},
              "modules": [
                {"id": "vco_l", "type": "vco", "row": 1, "index": 0},
                {"id": "vco_r", "type": "vco", "row": 1, "index": 1},
                {"id": "rec_1", "type": "rec", "row": 1, "index": 2},
                {"id": "out_1", "type": "out", "row": 1, "index": 3}
              ],
              "cables": [
                {"fromModule": "vco_l", "fromPort": "triangle", "toModule": "rec_1", "toPort": "L"},
                {"fromModule": "vco_r", "fromPort": "ramp", "toModule": "rec_1", "toPort": "R"},
                {"fromModule": "rec_1", "fromPort": "outL", "toModule": "out_1", "toPort": "L"},
                {"fromModule": "rec_1", "fromPort": "outR", "toModule": "out_1", "toPort": "R"}
              ],
              "params": {
                "vco_l": {"coarse": 0.45},
                "vco_r": {"coarse": 0.62},
                "rec_1": {"record": 1.0},
                "out_1": {"volume": 1.0}
              }
            })json";
            QString err;
            QVERIFY2(backend.loadPatchJson(patch, QStringLiteral("RecTest"), {}, &err), qPrintable(err));
            const QString outPath = tmpDir.filePath(QStringLiteral("stereo_long.wav"));
            QVERIFY(backend.setRecorderOutputPath(QStringLiteral("rec_1"), outPath));

            // 300,032 frames (> 262,144 ring size) must stream losslessly with zero drops.
            constexpr int kFrames = 300032; // multiple of 128 block size
            std::vector<float> buf(static_cast<size_t>(kFrames) * 2, 0.0f);
            backend.renderOfflineFrames(buf.data(), kFrames);

            // Toggling record=0 while paused (!m_playing) must finalize & close the WAV immediately.
            QVERIFY(backend.setModuleParam(QStringLiteral("rec_1"), QStringLiteral("record"), 0.0, false));
            QVERIFY(QFileInfo::exists(outPath));

            SF_INFO info{};
            const std::vector<float> wav = readWav(outPath, info);
            QCOMPARE(info.samplerate, 48000);
            QCOMPARE(info.channels, 2);
            QCOMPARE(info.format, SF_FORMAT_WAV | SF_FORMAT_PCM_24);
            QCOMPARE(info.frames, static_cast<sf_count_t>(kFrames));

            double maxErr = 0.0;
            double diffLR = 0.0;
            // Skip block 0 (out_1 ramps lastVolume 0.8 -> 1.0) and > 0.97 soft-knee limiter region.
            for (size_t i = static_cast<size_t>(eurorack::kBlockSize) * 2; i < wav.size(); i += 2) {
                if (std::abs(wav[i]) < 0.97f)
                    maxErr = std::max(maxErr, std::abs(double(wav[i]) - double(buf[i])));
                if (std::abs(wav[i + 1]) < 0.97f)
                    maxErr = std::max(maxErr, std::abs(double(wav[i + 1]) - double(buf[i + 1])));
                diffLR = std::max(diffLR, std::abs(double(wav[i]) - double(wav[i + 1])));
            }
            QVERIFY2(maxErr < 1e-6, qPrintable(QString::number(maxErr)));
            QVERIFY2(diffLR > 0.2, "Expected distinct stereo L/R channels");
        }

        // 2. Two takes within the same second using default timestamp naming + mono normalization
        //    + verify inspectAllModules never creates stray WAV files when record=1.
        {
            const QString takesDir = tmpDir.filePath(QStringLiteral("takes"));
            qputenv("EURORACK_REC_DIR", takesDir.toUtf8());

            Backend backend(nullptr, true);
            const QByteArray patch = R"json({
              "version": 3,
              "plugins": {"core": 1},
              "modules": [
                {"id": "vco_1", "type": "vco", "row": 1, "index": 0},
                {"id": "rec_1", "type": "rec", "row": 1, "index": 1},
                {"id": "out_1", "type": "out", "row": 1, "index": 2}
              ],
              "cables": [
                {"fromModule": "vco_1", "fromPort": "triangle", "toModule": "rec_1", "toPort": "L"},
                {"fromModule": "rec_1", "fromPort": "outL", "toModule": "out_1", "toPort": "L"}
              ],
              "params": {
                "vco_1": {"coarse": 0.50},
                "rec_1": {"record": 1.0},
                "out_1": {"volume": 1.0}
              }
            })json";
            QString err;
            QVERIFY2(backend.loadPatchJson(patch, QStringLiteral("MonoTakes"), {}, &err), qPrintable(err));

            // Temporary inspectAllModules must NOT create stray WAV files even when record=1.
            const QJsonObject insp = eurorack::RackEngine::inspectAllModules(
                &backend.pluginRegistry(), nullptr, backend.topology(), 48000, 0.2, 1);
            QVERIFY(insp.contains(QStringLiteral("fullReport")));
            QVERIFY(!QDir(takesDir).exists() || QDir(takesDir).entryList({QStringLiteral("*.wav")}, QDir::Files).isEmpty());

            std::vector<float> tmp(1024 * 2, 0.0f);
            backend.renderOfflineFrames(tmp.data(), 1024);
            QVERIFY(backend.setModuleParam(QStringLiteral("rec_1"), QStringLiteral("record"), 0.0, false));
            backend.renderOfflineFrames(tmp.data(), 256);
            QVERIFY(backend.setModuleParam(QStringLiteral("rec_1"), QStringLiteral("record"), 1.0, false));
            backend.renderOfflineFrames(tmp.data(), 512);
            QVERIFY(backend.setModuleParam(QStringLiteral("rec_1"), QStringLiteral("record"), 0.0, false));

            const QStringList wavs = QDir(takesDir).entryList({QStringLiteral("*.wav")}, QDir::Files, QDir::Name);
            QCOMPARE(wavs.size(), 2);

            SF_INFO i1{}, i2{};
            const auto d1 = readWav(takesDir + QLatin1Char('/') + wavs[0], i1);
            const auto d2 = readWav(takesDir + QLatin1Char('/') + wavs[1], i2);
            QCOMPARE(i1.frames, sf_count_t(1024));
            QCOMPARE(i2.frames, sf_count_t(512));
            for (size_t k = 0; k < d1.size(); k += 2)
                QCOMPARE(d1[k], d1[k + 1]);
        }

        // 3. Direct DSP check: reset() discards stale unread ring samples, rapid sub-flush 1->0->1->0
        //    splits cleanly into two separate WAVs, and destructor drains remaining active take frames.
        {
            const QString subDir = tmpDir.filePath(QStringLiteral("subflush"));
            qputenv("EURORACK_REC_DIR", subDir.toUtf8());

            Backend backend(nullptr, true);
            auto def = backend.pluginRegistry().moduleDefinition(QStringLiteral("rec"));
            QVERIFY(def != nullptr);
            auto rec = def->createDsp(48000, eurorack::kBlockSize);
            QVERIFY(rec != nullptr);
            float *inL = rec->inputBuffer(QStringLiteral("L"));

            // Stale samples before reset must never leak into the next take.
            const QString stalePath = tmpDir.filePath(QStringLiteral("after_reset.wav"));
            rec->setStateParam(QStringLiteral("outputPath"), stalePath);
            rec->setParam(QStringLiteral("record"), 1.0);
            std::fill(inL, inL + eurorack::kBlockSize, 4.0f); // +0.8 FS stale signal
            rec->process();
            rec->reset();

            std::fill(inL, inL + eurorack::kBlockSize, -2.5f); // -0.5 FS fresh signal
            rec->setParam(QStringLiteral("record"), 1.0);
            rec->process();
            rec->flushBackgroundIo();
            // Queue one more block and destroy via reset/close vs destructor test below.
            std::fill(inL, inL + eurorack::kBlockSize, 1.5f); // +0.3 FS tail
            rec->process();
            rec.reset(); // ~RecModule must drain the buffered tail into open file!

            SF_INFO info{};
            const auto d = readWav(stalePath, info);
            QCOMPARE(info.frames, sf_count_t(eurorack::kBlockSize * 2));
            QVERIFY2(std::abs(d[0] - (-0.5f)) < 1e-4f, qPrintable(QString::number(d[0])));
            QVERIFY2(std::abs(d[eurorack::kBlockSize * 2] - 0.3f) < 1e-4f,
                     qPrintable(QString::number(d[eurorack::kBlockSize * 2])));

            // Rapid sub-flush 1->0->1->0 inside a single flush interval.
            auto rec2 = def->createDsp(96000, eurorack::kBlockSize);
            float *inL2 = rec2->inputBuffer(QStringLiteral("L"));
            std::fill(inL2, inL2 + eurorack::kBlockSize, 2.0f); // +0.4 FS
            rec2->setParam(QStringLiteral("record"), 1.0);
            rec2->process();
            rec2->setParam(QStringLiteral("record"), 0.0);
            rec2->process();
            std::fill(inL2, inL2 + eurorack::kBlockSize, -3.5f); // -0.7 FS
            rec2->setParam(QStringLiteral("record"), 1.0);
            rec2->process();
            rec2->process();
            rec2->setParam(QStringLiteral("record"), 0.0);
            rec2->process();
            rec2->flushBackgroundIo();

            const QStringList sw = QDir(subDir).entryList({QStringLiteral("*.wav")}, QDir::Files, QDir::Name);
            QCOMPARE(sw.size(), 2);
            SF_INFO s1{}, s2{};
            const auto sd1 = readWav(subDir + QLatin1Char('/') + sw[0], s1);
            const auto sd2 = readWav(subDir + QLatin1Char('/') + sw[1], s2);
            QCOMPARE(s1.samplerate, 96000);
            QCOMPARE(s2.samplerate, 96000);
            QCOMPARE(s1.frames, sf_count_t(eurorack::kBlockSize));
            QCOMPARE(s2.frames, sf_count_t(eurorack::kBlockSize * 2));
            QVERIFY(std::abs(sd1[0] - 0.4f) < 1e-4f);
            QVERIFY(std::abs(sd2[0] - (-0.7f)) < 1e-4f);
        }
    }
};

QTEST_MAIN(EurorackTests)
#include "eurorack_tests.moc"
