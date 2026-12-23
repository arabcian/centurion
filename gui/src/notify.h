#pragma once
// Desktop notifications through org.freedesktop.Notifications (KDE, GNOME, most panels), with
// action buttons. One notification per topic: a new message on the same topic is posted as a new
// notification and the topic's previous one is closed, so they do not stack. When the service is
// missing or the call fails, `fallback` runs (the tray's plain showMessage), so nothing is lost on a
// bare WM.
//
// The previous notification is not updated in place (replaces_id): Plasma keeps one that timed out
// with action buttons in its history as "expired" without telling the sender (no
// NotificationClosed), and a replacement takes over that state. It went to the history without a
// popup, and so did every later message on the topic. Post a fresh notification and respect the desktop popup policy.
//
// `image` (a scene or power mode picture) travels in the call itself, as the "image-data" hint; without one the
// server shows the application's icon.
//
// Actions only do their work; they never raise the window (the "Details" action does that itself).
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QString>
#include <functional>

class QDBusMessage;

struct NotifyAction {
    QString label;
    std::function<void()> run;
};

class Notifier : public QObject {
    Q_OBJECT
public:
    explicit Notifier(QObject *parent = nullptr);
    void notify(const QString &topic, const QString &title, const QString &body, const QList<NotifyAction> &actions,
                int timeoutMs, std::function<void()> fallback, const QImage &image = {});

private Q_SLOTS:
    void ownerChanged(const QString &service, const QString &oldOwner, const QString &newOwner);
    void onActionInvoked(uint id, const QString &key);
    void onClosed(uint id, uint reason);

private:
    using Reply = std::function<void(const QString &owner, uint id)>;
    virtual void post(const QDBusMessage &message, Reply reply);
    virtual void close(const QString &owner, uint id);
    QString owner_;
    quint64 serial_ = 0;
    quint64 ownerBoundary_ = 0;
    QHash<QString, quint64> pending_;             // latest outstanding request per topic
    QHash<QString, uint> topicId_;                // topic → id of its newest notification
    QHash<QString, quint64> topicSerial_;         // topic → call that produced topicId_
    QHash<uint, QList<NotifyAction>> actions_;    // id → its buttons
};
