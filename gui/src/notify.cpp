#include "notify.h"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDebug>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QVariantMap>
#include <algorithm>

static const QString SERVICE = QStringLiteral("org.freedesktop.Notifications");
static const QString PATH = QStringLiteral("/org/freedesktop/Notifications");

/// The specification's (iiibiiay): width, height, row stride, alpha, bits per sample, channels, RGBA bytes.
struct ImageData { QImage image; };
Q_DECLARE_METATYPE(ImageData)

static QDBusArgument &operator<<(QDBusArgument &a, const ImageData &d) {
    const QImage &i = d.image;
    a.beginStructure();
    a << i.width() << i.height() << int(i.bytesPerLine()) << true << 8 << 4
      << QByteArray(reinterpret_cast<const char *>(i.constBits()), i.sizeInBytes());
    a.endStructure();
    return a;
}

static const QDBusArgument &operator>>(const QDBusArgument &a, ImageData &) { return a; }  // only sent, never read

Notifier::Notifier(QObject *parent) : QObject(parent) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    auto *watcher = new QDBusServiceWatcher(SERVICE, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, &Notifier::ownerChanged);
    bus.connect(SERVICE, PATH, SERVICE, QStringLiteral("ActionInvoked"), this, SLOT(onActionInvoked(uint, QString)));
    bus.connect(SERVICE, PATH, SERVICE, QStringLiteral("NotificationClosed"), this, SLOT(onClosed(uint, uint)));
}

void Notifier::ownerChanged(const QString &, const QString &, const QString &newOwner) {
    if (owner_ == newOwner && !newOwner.isEmpty()) return;
    // Notification IDs (including buttons) are local to a daemon instance.
    owner_ = newOwner;
    ownerBoundary_ = serial_;
    topicId_.clear();
    topicSerial_.clear();
    actions_.clear();
}

void Notifier::notify(const QString &topic, const QString &title, const QString &body, const QList<NotifyAction> &actions,
                      int timeoutMs, std::function<void()> fallback, const QImage &image) {
    QStringList keys;
    for (int i = 0; i < actions.size(); ++i) keys << QString::number(i) << actions[i].label;
    QVariantMap hints{{QStringLiteral("desktop-entry"), QStringLiteral("centurion")}};
    if (!image.isNull()) {
        static const auto type = qDBusRegisterMetaType<ImageData>();
        Q_UNUSED(type)
        hints.insert(QStringLiteral("image-data"), QVariant::fromValue(ImageData{image.convertToFormat(QImage::Format_RGBA8888)}));
    }
    QDBusMessage m = QDBusMessage::createMethodCall(SERVICE, PATH, SERVICE, QStringLiteral("Notify"));
    m << QStringLiteral("Centurion") << 0u << QStringLiteral("centurion") << title << body << keys
      << hints
      << (actions.isEmpty() ? timeoutMs : -1);  // buttons need time to be clicked: server default
    const auto serial = ++serial_;
    pending_.insert(topic, serial);
    post(m, [this, topic, actions, fallback, serial](const QString &sender, uint id) {
        const bool latest = pending_.value(topic) == serial;
        if (latest) pending_.remove(topic);
        // Only a missing id means the server did not show it. A reply without a
        // sender name was still shown: falling back would show it a second time.
        if (!id) {
            if (latest && fallback) fallback();
            return;
        }
        const QString owner = !sender.isEmpty() ? sender : !owner_.isEmpty() ? owner_ : SERVICE;
        // The owner signal and pending-call completions may be delivered in
        // different turns. Never switch back on a reply from the old server.
        if (owner != owner_) {
            if (serial <= ownerBoundary_) return;
            ownerChanged(SERVICE, owner_, owner);
            ownerBoundary_ = serial;
        }
        // Only an answer to an older call than the one shown is superseded. The newest
        // answer may carry the same id when the server merged both calls into one popup.
        if (serial < topicSerial_.value(topic)) {
            if (std::find(topicId_.cbegin(), topicId_.cend(), id) == topicId_.cend()) close(owner, id);
            return;
        }
        const uint previous = topicId_.value(topic);
        // A server may recycle an ID without sending NotificationClosed.
        onClosed(id, 0);
        topicId_.insert(topic, id);
        topicSerial_.insert(topic, serial);
        if (!actions.isEmpty()) actions_.insert(id, actions);
        if (previous && previous != id) {
            actions_.remove(previous);
            close(owner, previous);
        }
    });
}

void Notifier::post(const QDBusMessage &message, Reply reply) {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) { qWarning() << "Centurion notification: session D-Bus unavailable" << bus.lastError().message(); reply({}, 0); return; }
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(message), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [w, reply] {
        w->deleteLater();
        const QDBusPendingReply<uint> r = *w;
        if (r.isError()) qWarning() << "Centurion notification: Notify failed" << r.error().name() << r.error().message();
        reply(w->reply().service(), r.isError() ? 0u : r.value());
    });
}

void Notifier::close(const QString &owner, uint id) {
    QDBusConnection::sessionBus().asyncCall(
        QDBusMessage::createMethodCall(owner, PATH, SERVICE, QStringLiteral("CloseNotification")) << id);
}

void Notifier::onActionInvoked(uint id, const QString &key) {
    const auto it = actions_.constFind(id);
    if (it == actions_.cend()) return;  // not ours (the signal is broadcast to every client)
    bool ok = false;
    const int i = key.toInt(&ok);
    if (!ok || i < 0 || i >= it->size()) return;
    const auto run = (*it)[i].run;  // a modal action can process NotificationClosed
    if (run) run();
}

void Notifier::onClosed(uint id, uint) {
    actions_.remove(id);
    for (auto it = topicId_.begin(); it != topicId_.end();)
        it = it.value() == id ? topicId_.erase(it) : std::next(it);
}
