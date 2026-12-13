#include "notify.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QVariantMap>

static const QString SERVICE = QStringLiteral("org.freedesktop.Notifications");
static const QString PATH = QStringLiteral("/org/freedesktop/Notifications");

Notifier::Notifier(QObject *parent) : QObject(parent) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.connect(SERVICE, PATH, SERVICE, QStringLiteral("ActionInvoked"), this, SLOT(onActionInvoked(uint, QString)));
    bus.connect(SERVICE, PATH, SERVICE, QStringLiteral("NotificationClosed"), this, SLOT(onClosed(uint, uint)));
}

void Notifier::notify(const QString &topic, const QString &title, const QString &body, const QList<NotifyAction> &actions,
                      int timeoutMs, std::function<void()> fallback) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) { fallback(); return; }
    QStringList keys;
    for (int i = 0; i < actions.size(); ++i) keys << QString::number(i) << actions[i].label;
    const uint replaces = topicId_.value(topic, 0u);
    const quint64 seq = ++topicSeq_[topic];
    if (replaces) ++pending_[replaces];
    QDBusMessage m = QDBusMessage::createMethodCall(SERVICE, PATH, SERVICE, QStringLiteral("Notify"));
    m << QStringLiteral("Centurion") << replaces << QStringLiteral("centurion") << title << body << keys
      << QVariantMap{{QStringLiteral("desktop-entry"), QStringLiteral("centurion")}}
      << (actions.isEmpty() ? timeoutMs : -1);  // buttons need time to be clicked: server default
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, w, topic, title, body, actions, timeoutMs, fallback, replaces, seq] {
        w->deleteLater();
        bool stale = false, last = true;
        if (replaces) {
            stale = closedPending_.contains(replaces);
            last = --pending_[replaces] == 0;
            if (last) { pending_.remove(replaces); closedPending_.remove(replaces); }
        }
        const QDBusPendingReply<uint> r = *w;
        if (r.isError()) { fallback(); return; }
        const uint id = r.value();
        if (stale && id == replaces) {
            // The notification timed out while this replacement was on its way, so the server "replaced" a closed
            // one: Plasma keeps it expired (history only, no popup), and no NotificationClosed comes for it again,
            // so the topic would stay on that id and every later message on it would vanish the same way.
            // Drop it and post the text anew — once, from the newest of the calls that raced.
            QDBusConnection::sessionBus().asyncCall(
                QDBusMessage::createMethodCall(SERVICE, PATH, SERVICE, QStringLiteral("CloseNotification")) << id);
            // Only while no later call on the topic exists: one sent after the close (no id to replace) already
            // carries newer text, and re-posting this one put the older text up after it.
            if (last && topicSeq_.value(topic) == seq) notify(topic, title, body, actions, timeoutMs, fallback);
            return;
        }
        topicId_.insert(topic, id);
        if (actions.isEmpty()) actions_.remove(id);
        else actions_.insert(id, actions);
    });
}

void Notifier::onActionInvoked(uint id, const QString &key) {
    const auto it = actions_.constFind(id);
    if (it == actions_.cend()) return;  // not ours (the signal is broadcast to every client)
    bool ok = false;
    const int i = key.toInt(&ok);
    if (ok && i >= 0 && i < it->size() && (*it)[i].run) (*it)[i].run();
}

void Notifier::onClosed(uint id, uint) {
    actions_.remove(id);
    if (pending_.contains(id)) closedPending_.insert(id);
    for (auto it = topicId_.begin(); it != topicId_.end();)
        it = it.value() == id ? topicId_.erase(it) : std::next(it);
}
