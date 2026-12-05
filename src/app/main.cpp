// eurorack — modular synthesizer and Eurorack emulator for Omarchy.

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QTimer>
#include <QUrl>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "backend.h"
#include "mcpserver.h"
#include "mprisservice.h"
#include "portalfilepicker.h"
#include "rackgraphics.h"
#include "theme.h"
#include "translator.h"

namespace {

constexpr const char *kAppVersion = "0.1.0";

void printUsage(QTextStream &out) {
    out << "Usage:\n"
        << "  eurorack [patch.json|patch.js]      Open the modular synthesizer window\n"
        << "  eurorack check <patch> [--json]     Validate a patch file without a display\n"
        << "  eurorack --mcp                      Run the stdio MCP bridge to a live window\n"
        << "  eurorack --version                  Print version and exit\n"
        << "  eurorack --help                     Show this help and exit\n";
}

int runCheckCommand(int argc, char *argv[], int startIndex) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("eurorack");
    app.setApplicationVersion(kAppVersion);

    QString filePath;
    bool jsonOutput = false;
    for (int i = startIndex; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("--json")) {
            jsonOutput = true;
        } else if (arg.startsWith(QLatin1Char('-'))) {
            QTextStream err(stderr);
            err << "Unknown option for check: " << arg << '\n';
            return 1;
        } else if (filePath.isEmpty()) {
            filePath = arg;
        } else {
            QTextStream err(stderr);
            err << "Unexpected argument: " << arg << '\n';
            return 1;
        }
    }

    if (filePath.isEmpty()) {
        QTextStream err(stderr);
        err << "Missing patch file path.\n";
        printUsage(err);
        return 1;
    }

    Backend backend(nullptr, true);
    const bool ok = backend.loadPatchFromFile(filePath);
    const QVariantList issues = backend.debugIssues();

    if (jsonOutput) {
        QJsonObject obj;
        obj.insert(QStringLiteral("ok"), ok);
        obj.insert(QStringLiteral("file"), QFileInfo(filePath).absoluteFilePath());
        if (ok) {
            obj.insert(QStringLiteral("patchName"), backend.patchName());
            obj.insert(QStringLiteral("modules"), backend.moduleCount());
            obj.insert(QStringLiteral("cables"), backend.cableCount());
            obj.insert(QStringLiteral("rows"), backend.rowCount());
            obj.insert(QStringLiteral("issues"), QJsonArray::fromVariantList(issues));
        } else {
            obj.insert(QStringLiteral("error"), backend.errorMessage());
        }
        QTextStream out(ok ? stdout : stderr);
        out << QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        return ok ? 0 : 1;
    }

    if (!ok) {
        QTextStream err(stderr);
        err << "Error: " << backend.errorMessage() << '\n';
        return 1;
    }

    QTextStream out(stdout);
    out << backend.patchName() << ": "
        << backend.moduleCount() << " modules, "
        << backend.cableCount() << " cables, "
        << backend.rowCount() << " rows";
    if (!issues.isEmpty())
        out << " (" << issues.size() << " connection warnings)";
    out << '\n';
    return 0;
}

} // namespace

int main(int argc, char *argv[]) {
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (qstrcmp(arg, "--help") == 0 || qstrcmp(arg, "-h") == 0) {
            QTextStream out(stdout);
            printUsage(out);
            return 0;
        }
        if (qstrcmp(arg, "--version") == 0 || qstrcmp(arg, "-v") == 0) {
            QTextStream out(stdout);
            out << "eurorack " << kAppVersion << '\n';
            return 0;
        }
        if (qstrcmp(arg, "--mcp") == 0) {
            QCoreApplication mcpApp(argc, argv);
            mcpApp.setApplicationName("eurorack");
            mcpApp.setApplicationVersion(kAppVersion);
            return McpServer::runStdioBridge();
        }
    }

    if (argc > 1 && qstrcmp(argv[1], "check") == 0)
        return runCheckCommand(argc, argv, 2);

    // Reject unknown flags before QGuiApplication aborts when no display exists.
    QString initialPatchPath;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QStringLiteral("open") && i == 1)
            continue;
        if (arg.startsWith(QLatin1Char('-'))) {
            QTextStream err(stderr);
            err << "Unknown option: " << arg << '\n';
            printUsage(err);
            return 1;
        }
        if (initialPatchPath.isEmpty())
            initialPatchPath = arg;
    }

    QSurfaceFormat surfaceFormat = QSurfaceFormat::defaultFormat();
    surfaceFormat.setSamples(4);
    QSurfaceFormat::setDefaultFormat(surfaceFormat);

    // Analytical GPU curve text rendering keeps scaled faceplate silkscreen
    // and UI fonts razor-sharp at every window size, rackScale, and HiDPI factor.
    QQuickWindow::setTextRenderType(QQuickWindow::CurveTextRendering);

    QGuiApplication app(argc, argv);
    app.setApplicationName("eurorack");
    app.setApplicationVersion(kAppVersion);

    // Matches the window to eurorack.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("eurorack");
    const auto applyWindowIcon = [&app]() {
        const QString themedIcon = QDir::homePath() + "/.local/state/omarchy/current/icons/eurorack.svg";
        if (QFileInfo::exists(themedIcon)) {
            app.setWindowIcon(QIcon(themedIcon));
            return;
        }
        app.setWindowIcon(QIcon::fromTheme("eurorack", QIcon(":/eurorack.svg")));
    };
    applyWindowIcon();

    QQuickStyle::setStyle("Material");
    eurorack::registerRackQmlTypes();

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    QObject::connect(&theme, &Theme::changed, &app, applyWindowIcon);
    PortalFilePicker filePicker;
    Backend backend(&filePicker);

    const auto syncPluginTranslations = [&translator, &backend](const QString &pluginId) {
        if (const eurorack::PluginManifest *plug = backend.pluginRegistry().plugin(pluginId))
            translator.registerPluginCatalog(plug->id, plug->translations, plug->translationDirectory);
    };
    for (const QString &pluginId : backend.pluginRegistry().pluginIds())
        syncPluginTranslations(pluginId);
    QObject::connect(&backend.pluginRegistry(), &eurorack::PluginRegistry::pluginRegistered, &translator,
                     [syncPluginTranslations](const QString &pluginId, const QStringList &) {
                         syncPluginTranslations(pluginId);
                     });
    QObject::connect(&backend.pluginRegistry(), &eurorack::PluginRegistry::pluginUnregistered, &translator,
                     [&translator](const QString &pluginId, const QStringList &) {
                         translator.unregisterPluginCatalog(pluginId);
                     });

    if (!initialPatchPath.isEmpty())
        backend.loadPatchFromFile(initialPatchPath);

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    QTimer postSwitchGcTimer;
    postSwitchGcTimer.setSingleShot(true);
    postSwitchGcTimer.setInterval(60);
    QObject::connect(&postSwitchGcTimer, &QTimer::timeout, &engine, [&engine]() {
        engine.collectGarbage();
#if defined(__GLIBC__)
        malloc_trim(0);
#endif
    });
    QObject::connect(&backend, &Backend::patchLoaded, &postSwitchGcTimer,
                     qOverload<>(&QTimer::start));
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;

    auto *mainWindow = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    const bool takingScreenshot = !qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT").isEmpty();
    MprisService mpris(&backend, mainWindow, !takingScreenshot);
    McpServer mcpServer(&backend);
    if (!takingScreenshot)
        mcpServer.startListening();

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
