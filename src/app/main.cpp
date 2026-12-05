// eurorack — modular synthesizer and Eurorack emulator for Omarchy.

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "mcpserver.h"
#include "mprisservice.h"
#include "portalfilepicker.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (qstrcmp(argv[i], "--mcp") == 0) {
            QCoreApplication mcpApp(argc, argv);
            mcpApp.setApplicationName("eurorack");
            return McpServer::runStdioBridge();
        }
    }

    QSurfaceFormat surfaceFormat = QSurfaceFormat::defaultFormat();
    surfaceFormat.setSamples(4);
    QSurfaceFormat::setDefaultFormat(surfaceFormat);

    // Analytical GPU curve text rendering keeps scaled faceplate silkscreen
    // and UI fonts razor-sharp at every window size, rackScale, and HiDPI factor.
    QQuickWindow::setTextRenderType(QQuickWindow::CurveTextRendering);

    QGuiApplication app(argc, argv);
    app.setApplicationName("eurorack");
    app.setApplicationVersion("0.1.0");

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

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    QObject::connect(&theme, &Theme::changed, &app, applyWindowIcon);
    PortalFilePicker filePicker;
    Backend backend(&filePicker);

    const QStringList args = app.arguments();
    if (args.size() > 1 && QFileInfo::exists(args.at(1)))
        backend.loadPatchFromFile(args.at(1));

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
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
