// Notifier (notify.h) against a fake org.freedesktop.Notifications on a private session bus.
// Run under `dbus-run-session --config-file=tests/dbus-session.conf` (ctest does): that bus has no
// activatable services, so the "no service" case cannot start a real notification daemon.
#include "../src/notify.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QElapsedTimer>
#include <QImage>
#include <QSet>
#include <QVariantMap>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

struct Call { QString app; uint replaces; QString icon, summary, body; QStringList actions; QVariantMap hints; int timeout; };

class FakeServer : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
public:
    QList<Call> calls;
    QList<uint> closed;
    uint next = 41;
    /// Like Plasma: a notification keeps its id when replaced, and one that is "expired" (its popup timed out
    /// while it had buttons: kept in the history, no NotificationClosed sent) stays expired when replaced, so the
    /// replacement never pops up. `shown` lists the ids that got a popup.
    QSet<uint> expired;
    QList<uint> shown;
public Q_SLOTS:
    uint Notify(const QString &app, uint replaces, const QString &icon, const QString &summary, const QString &body,
                const QStringList &actions, const QVariantMap &hints, int timeout) {
        calls.append({app, replaces, icon, summary, body, actions, hints, timeout});
        const uint id = replaces ? replaces : ++next;
        if (!expired.contains(id)) shown.append(id);
        return id;
    }
    void CloseNotification(uint id) {
        closed.append(id);
        expired.remove(id);
    }
};

static bool waitFor(const std::function<bool()> &cond) {
    QElapsedTimer t;
    t.start();
    while (!cond() && t.elapsed() < 3000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return cond();
}

/// Lets replies and signals already on the wire reach the client.
static void settle() {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 200) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

static void emitSignal(QDBusConnection &c, const char *name, const QVariantList &args) {
    QDBusMessage s = QDBusMessage::createSignal(QStringLiteral("/org/freedesktop/Notifications"),
                                                QStringLiteral("org.freedesktop.Notifications"), QLatin1String(name));
    s.setArguments(args);
    c.send(s);
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (!QDBusConnection::sessionBus().isConnected()) { std::fputs("notify: no session bus (run under dbus-run-session)\n", stderr); return 1; }
    Notifier n;

    // 1. No service on the bus → the fallback runs.
    bool fellBack = false;
    n.notify("t", "Title", "Body", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fellBack; }));

    // The fake server on its own connection, so calls really travel through the bus.
    QDBusConnection srv = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fake-notifications"));
    FakeServer fake;
    CHECK(srv.registerObject(QStringLiteral("/org/freedesktop/Notifications"), &fake, QDBusConnection::ExportAllSlots));
    CHECK(srv.registerService(QStringLiteral("org.freedesktop.Notifications")));

    // 2. Arguments of a plain notification.
    fellBack = false;
    n.notify("Fans", "Fans", "All fans to maximum…", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 1; }));
    if (fake.calls.size() == 1) {
        const Call &c = fake.calls[0];
        CHECK(c.app == QLatin1String("Centurion"));
        CHECK(c.replaces == 0);
        CHECK(c.icon == QLatin1String("centurion"));
        CHECK(c.summary == QLatin1String("Fans"));
        CHECK(c.body == QString::fromUtf8("All fans to maximum…"));
        CHECK(c.actions.isEmpty());
        CHECK(c.hints.value("desktop-entry").toString() == QLatin1String("centurion"));
        CHECK(!c.hints.contains("image-data"));
        CHECK(c.timeout == 2500);
    }

    settle();  // the reply (id) must be back before the same topic is used again

    // 3. Same topic again → a new notification, and the previous one of the topic is closed (no stack).
    n.notify("Fans", "Fans", "All fans back to Auto…", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 2; }));
    if (fake.calls.size() == 2) CHECK(fake.calls[1].replaces == 0);
    CHECK(waitFor([&] { return fake.closed == QList<uint>{42}; }));
    CHECK(fake.shown.contains(43));

    // 4. Actions: key/label pairs, server-default timeout; ActionInvoked runs the right one, only for our id.
    int undone = 0, other = 0;
    n.notify("GPU curve guard", "GPU curve guard", "Reset.", {{"Undo", [&] { ++undone; }}, {"Other", [&] { ++other; }}}, 2500,
             [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 3; }));
    uint id = 0;
    if (fake.calls.size() == 3) {
        CHECK(fake.calls[2].actions == QStringList({"0", "Undo", "1", "Other"}));
        CHECK(fake.calls[2].timeout == -1);
        CHECK(fake.calls[2].replaces == 0);
        id = fake.next;
    }
    settle();
    emitSignal(srv, "ActionInvoked", {QVariant::fromValue(id + 100), QStringLiteral("0")});  // someone else's
    emitSignal(srv, "ActionInvoked", {QVariant::fromValue(id), QStringLiteral("0")});
    CHECK(waitFor([&] { return undone == 1; }));
    CHECK(other == 0);

    // 5. Closed → the topic starts a new notification, and its old buttons are gone.
    emitSignal(srv, "NotificationClosed", {QVariant::fromValue(id), QVariant::fromValue(2u)});
    settle();
    emitSignal(srv, "ActionInvoked", {QVariant::fromValue(id), QStringLiteral("0")});
    n.notify("GPU curve guard", "GPU curve guard", "Again.", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 4; }));
    if (fake.calls.size() == 4) CHECK(fake.calls[3].replaces == 0);
    CHECK(undone == 1);
    settle();
    CHECK(!fake.closed.contains(id));  // closed already: not closed again
    CHECK(!fellBack);
    settle();

    // 6. Plasma: the popup of a notification with buttons times out. It stays in the history as expired and no
    //    NotificationClosed comes. A later message on the topic must still pop up: a new notification, not an
    //    update of the expired one; the expired one is closed.
    settle();
    int undoneAgain = 0;
    n.notify("Scene: Gaming", "Scene: Gaming", "Failed.", {{"Details", [&] { ++undoneAgain; }}}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 5; }));
    settle();
    const uint silent = fake.next;
    fake.expired.insert(silent);  // timed out: no signal to the client
    n.notify("Scene: Gaming", "Scene: Gaming", "Applied.", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 6; }));
    if (fake.calls.size() == 6) {
        CHECK(fake.calls[5].replaces == 0);
        CHECK(fake.calls[5].body == QLatin1String("Applied."));
    }
    CHECK(waitFor([&] { return fake.shown.contains(fake.next) && fake.next != silent; }));
    CHECK(waitFor([&] { return fake.closed.contains(silent); }));
    emitSignal(srv, "ActionInvoked", {QVariant::fromValue(silent), QStringLiteral("0")});  // its buttons are gone
    settle();
    CHECK(undoneAgain == 0);

    // 7. Two messages on a topic in flight at once (a scene's "Applying…" and "Applied."): both are posted, and
    //    once both are there only the newer one is left open.
    settle();
    fake.closed.clear();
    const uint before = fake.next;
    n.notify("Scene", "Scene", "First.", {}, 2500, [&] { fellBack = true; });
    n.notify("Scene", "Scene", "Second.", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.calls.size() == 8; }));
    settle();
    if (fake.calls.size() == 8) {
        CHECK(fake.calls[6].replaces == 0 && fake.calls[7].replaces == 0);
        CHECK(fake.calls[7].body == QLatin1String("Second."));
    }
    CHECK(fake.closed == QList<uint>{before + 1});
    n.notify("Scene", "Scene", "Third.", {}, 2500, [&] { fellBack = true; });
    CHECK(waitFor([&] { return fake.closed == (QList<uint>{before + 1, before + 2}); }));
    CHECK(!fellBack);

    // 8. A picture travels as image-data (iiibiiay): RGBA, not premultiplied.
    settle();
    QImage picture(3, 2, QImage::Format_ARGB32_Premultiplied);
    picture.fill(QColor(251, 73, 52, 128));
    n.notify("power", "Power mode: Performance", "", {}, 2500, [&] { fellBack = true; }, picture);
    CHECK(waitFor([&] { return fake.calls.size() == 10; }));
    if (fake.calls.size() == 10) {
        const auto data = fake.calls[9].hints.value("image-data").value<QDBusArgument>();
        CHECK(data.currentSignature() == QLatin1String("(iiibiiay)"));
        int width = 0, height = 0, stride = 0, bits = 0, channels = 0;
        bool alpha = false;
        QByteArray pixels;
        data.beginStructure();
        data >> width >> height >> stride >> alpha >> bits >> channels >> pixels;
        data.endStructure();
        CHECK(width == 3 && height == 2 && stride == 12 && alpha && bits == 8 && channels == 4 && pixels.size() == 24);
        CHECK(quint8(pixels[0]) >= 249 && quint8(pixels[3]) == 128);
    }
    CHECK(!fellBack);

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::puts("notify: all checks passed");
    return failures ? 1 : 0;
}

#include "notify_test.moc"
