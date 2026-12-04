#include "mprisservice.h"

#include "backend.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QQuickWindow>

namespace {
constexpr const char *kMprisPath = "/org/mpris/MediaPlayer2";
constexpr const char *kMprisPlayerInterface = "org.mpris.MediaPlayer2.Player";
constexpr const char *kBaseServiceName = "org.mpris.MediaPlayer2.eurorack";
}

MprisRootAdaptor::MprisRootAdaptor(QObject *parent)
    : QDBusAbstractAdaptor(parent) {}

void MprisRootAdaptor::Raise() {
    if (auto *svc = qobject_cast<MprisService *>(parent()))
        svc->raiseWindow();
}

void MprisRootAdaptor::Quit() {
    if (auto *svc = qobject_cast<MprisService *>(parent()))
        svc->quitApp();
}

MprisPlayerAdaptor::MprisPlayerAdaptor(Backend *backend, QObject *parent)
    : QDBusAbstractAdaptor(parent), m_backend(backend) {}

QString MprisPlayerAdaptor::playbackStatus() const {
    return (m_backend && m_backend->playing())
               ? QStringLiteral("Playing")
               : QStringLiteral("Stopped");
}

QVariantMap MprisPlayerAdaptor::metadata() const {
    QVariantMap meta;
    meta.insert(QStringLiteral("mpris:trackid"),
                QVariant::fromValue(QDBusObjectPath(QStringLiteral("/org/eurorack/patch"))));
    meta.insert(QStringLiteral("xesam:title"),
                m_backend ? m_backend->patchName() : QStringLiteral("Eurorack"));
    meta.insert(QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Eurorack")});
    return meta;
}

void MprisPlayerAdaptor::Play() {
    if (m_backend)
        m_backend->startAudio();
}

void MprisPlayerAdaptor::Pause() {
    if (m_backend)
        m_backend->stopAudio();
}

void MprisPlayerAdaptor::PlayPause() {
    if (m_backend)
        m_backend->togglePlayback();
}

void MprisPlayerAdaptor::Stop() {
    if (m_backend)
        m_backend->stopAudio();
}

MprisService::MprisService(Backend *backend, QQuickWindow *window, bool registerOnBus,
                           QObject *parent)
    : QObject(parent),
      m_backend(backend),
      m_window(window),
      m_rootAdaptor(new MprisRootAdaptor(this)),
      m_playerAdaptor(new MprisPlayerAdaptor(backend, this)) {
    if (m_backend) {
        connect(m_backend, &Backend::playingChanged, this, [this] {
            emitPropertiesChanged({{QStringLiteral("PlaybackStatus"), m_playerAdaptor->playbackStatus()}});
        });
        connect(m_backend, &Backend::patchMetaChanged, this, [this] {
            emitPropertiesChanged({{QStringLiteral("Metadata"), m_playerAdaptor->metadata()}});
        });
    }

    if (!registerOnBus)
        return;

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    if (!bus.registerObject(QLatin1String(kMprisPath), this))
        return;

    QString name = QLatin1String(kBaseServiceName);
    if (!bus.registerService(name)) {
        name = QStringLiteral("%1.instance%2")
                   .arg(QLatin1String(kBaseServiceName))
                   .arg(QCoreApplication::applicationPid());
        if (!bus.registerService(name)) {
            bus.unregisterObject(QLatin1String(kMprisPath));
            return;
        }
    }

    m_serviceName = name;
    m_registered = true;
}

MprisService::~MprisService() {
    if (!m_registered)
        return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        bus.unregisterService(m_serviceName);
        bus.unregisterObject(QLatin1String(kMprisPath));
    }
}

void MprisService::raiseWindow() {
    if (m_window) {
        m_window->show();
        m_window->raise();
        m_window->requestActivate();
    }
}

void MprisService::quitApp() {
    QCoreApplication::quit();
}

void MprisService::emitPropertiesChanged(const QVariantMap &changed) {
    if (!m_registered)
        return;
    QDBusMessage sig = QDBusMessage::createSignal(
        QLatin1String(kMprisPath),
        QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("PropertiesChanged"));
    sig << QLatin1String(kMprisPlayerInterface) << changed << QStringList{};
    QDBusConnection::sessionBus().send(sig);
}
