// Notifier (notify.h) against two fake org.freedesktop.Notifications servers on a private session bus:
// ownership moves between them while replies and signals of the old one are still on their way.
// Run under `dbus-run-session --config-file=tests/dbus-session.conf` (no activatable services).
// With --activation the bus config must activate this binary (--server) as the notification service.
#include "../src/notify.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusContext>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusReply>
#include <QElapsedTimer>
#include <QHash>
#include <QVariantMap>
#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static const QString SERVICE = QStringLiteral("org.freedesktop.Notifications");
static const QString PATH = QStringLiteral("/org/freedesktop/Notifications");

class FakeServer : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
public:
    enum Mode { Normal, Zero, Error };
    Mode mode = Normal;
    bool delay = false;   // hold replies until release()
    bool merge = false;   // identical summary+body → same id (dunst stack_duplicates)
    uint next = 0;        // a fresh server starts counting at 1, like Plasma after a restart
    QList<uint> closed;
    QStringList summaries;
    QList<QDBusMessage> held;
    QHash<QString, uint> byContent;

    void release(QDBusConnection &c) {
        for (const auto &m : std::as_const(held)) c.send(m);
        held.clear();
    }

public Q_SLOTS:
    uint Notify(const QString &, uint, const QString &, const QString &summary, const QString &body,
                const QStringList &, const QVariantMap &, int) {
        summaries << summary;
        if (mode == Error) { sendErrorReply(QDBusError::Failed, QStringLiteral("refused")); return 0; }
        if (mode == Zero) return 0;
        const QString key = summary + QLatin1Char('\n') + body;
        const uint id = merge && byContent.contains(key) ? byContent.value(key) : ++next;
        byContent.insert(key, id);
        if (delay) {
            setDelayedReply(true);
            held << message().createReply(QVariant::fromValue(id));
        }
        return id;
    }
    void CloseNotification(uint id) { closed << id; }
    QStringList GetCapabilities() { return {QStringLiteral("actions")}; }
    QString TestClosed() {
        QStringList ids;
        for (uint id : std::as_const(closed)) ids << QString::number(id);
        return ids.join(QLatin1Char(','));
    }
    void TestQuit() { QCoreApplication::quit(); }
};

static bool waitFor(const std::function<bool()> &cond, int ms = 3000) {
    QElapsedTimer t;
    t.start();
    while (!cond() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return cond();
}

static void settle(int ms = 250) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

static void emitSignal(QDBusConnection &c, const char *name, const QVariantList &args) {
    QDBusMessage s = QDBusMessage::createSignal(PATH, SERVICE, QLatin1String(name));
    s.setArguments(args);
    c.send(s);
}

static QString owner() { return QDBusConnection::sessionBus().interface()->serviceOwner(SERVICE).value(); }

struct Server {
    QDBusConnection bus;
    FakeServer fake;
    explicit Server(const QString &name) : bus(QDBusConnection::connectToBus(QDBusConnection::SessionBus, name)) {
        CHECK(bus.registerObject(PATH, &fake, QDBusConnection::ExportAllSlots));
    }
    bool take(bool replace) {
        const auto r = bus.interface()->registerService(SERVICE,
            replace ? QDBusConnectionInterface::ReplaceExistingService : QDBusConnectionInterface::DontQueueService,
            QDBusConnectionInterface::AllowReplacement);
        return r.isValid() && r.value() == QDBusConnectionInterface::ServiceRegistered;
    }
};

static int runServer() {
    // Activated by the bus: own the name and serve until TestQuit.
    QDBusConnection bus = QDBusConnection::sessionBus();
    FakeServer fake;
    if (!bus.registerObject(PATH, &fake, QDBusConnection::ExportAllSlots) || !bus.registerService(SERVICE)) return 2;
    return QCoreApplication::exec();
}

static void activation() {
    // 1. First message ever, the service is not running: the bus starts it and queues the call.
    Notifier n;
    int fallbacks = 0, clicks = 0;
    n.notify("Fans", "Fans", "first", {{"Open", [&] { ++clicks; }}}, 2500, [&] { ++fallbacks; });
    n.notify("Fans", "Fans", "second", {}, 2500, [&] { ++fallbacks; });
    CHECK(waitFor([] { return !owner().isEmpty(); }, 8000));
    QDBusInterface remote(SERVICE, PATH, SERVICE);
    CHECK(waitFor([&] { return QDBusReply<QString>(remote.call("TestClosed")).value() == QLatin1String("1"); }, 8000));
    settle();
    CHECK(fallbacks == 0);
    n.notify("Fans", "Fans", "third", {}, 2500, [&] { ++fallbacks; });
    CHECK(waitFor([&] { return QDBusReply<QString>(remote.call("TestClosed")).value() == QLatin1String("1,2"); }));
    CHECK(fallbacks == 0);
    remote.call(QDBus::NoBlock, "TestQuit");
}

static void ownership() {
    Notifier n;
    int fans = 0, scene = 0, fallbacks = 0;
    auto fallback = [&] { ++fallbacks; };

    Server a(QStringLiteral("fake-a"));
    CHECK(a.take(false));
    n.notify("Fans", "Fans", "max", {{"Open", [&] { ++fans; }}}, 2500, fallback);
    CHECK(waitFor([&] { return a.fake.summaries.size() == 1; }));
    settle();

    // 2. A delayed reply of the old server, then the desktop service is replaced.
    a.fake.delay = true;
    n.notify("Late", "Late", "slow", {}, 2500, fallback);
    CHECK(waitFor([&] { return a.fake.held.size() == 1; }));
    Server b(QStringLiteral("fake-b"));
    CHECK(b.take(true));
    CHECK(waitFor([&] { return owner() == b.bus.baseService(); }));
    settle();

    // 3. The new server starts at id 1 again, for another topic with a button.
    n.notify("Scene", "Scene", "applied", {{"Details", [&] { ++scene; }}}, 2500, fallback);
    CHECK(waitFor([&] { return b.fake.summaries.size() == 1; }));
    settle();

    // 4. Late traffic of the old server: its reply, a button press and a close for the reused id.
    a.fake.release(a.bus);
    emitSignal(a.bus, "ActionInvoked", {QVariant::fromValue(1u), QStringLiteral("0")});
    emitSignal(a.bus, "NotificationClosed", {QVariant::fromValue(1u), QVariant::fromValue(2u)});
    settle();
    CHECK(fans == 0 && scene == 0);

    // 5. The new server's button still works and its notification is still tracked.
    emitSignal(b.bus, "ActionInvoked", {QVariant::fromValue(1u), QStringLiteral("0")});
    CHECK(waitFor([&] { return scene == 1; }));
    CHECK(fans == 0);

    // 6. A new message on the old server's topic closes nothing on the new server.
    n.notify("Fans", "Fans", "auto", {}, 2500, fallback);
    n.notify("Late", "Late", "fast", {}, 2500, fallback);
    CHECK(waitFor([&] { return b.fake.summaries.size() == 3; }));
    settle();
    CHECK(b.fake.closed.isEmpty());

    // 7. The next message on the new server's topic closes its own previous one.
    n.notify("Scene", "Scene", "again", {}, 2500, fallback);
    CHECK(waitFor([&] { return b.fake.closed == QList<uint>{1}; }));
    CHECK(fallbacks == 0);

    // 8. Zero id and an error reply fall back once each, for the newest call only.
    b.fake.mode = FakeServer::Zero;
    n.notify("Zero", "Zero", "a", {}, 2500, fallback);
    CHECK(waitFor([&] { return fallbacks == 1; }));
    b.fake.mode = FakeServer::Error;
    n.notify("Err", "Err", "b", {}, 2500, fallback);
    n.notify("Err", "Err", "c", {}, 2500, fallback);
    CHECK(waitFor([&] { return b.fake.summaries.size() == 7; }));
    settle();
    CHECK(fallbacks == 2);

    // 9. Two identical messages in flight on a merging server: the merged popup stays open.
    b.fake.mode = FakeServer::Normal;
    b.fake.merge = true;
    b.fake.closed.clear();
    n.notify("Dup", "Dup", "same", {}, 2500, fallback);
    n.notify("Dup", "Dup", "same", {}, 2500, fallback);
    CHECK(waitFor([&] { return b.fake.summaries.size() == 9; }));
    settle();
    CHECK(b.fake.closed.isEmpty());
    CHECK(fallbacks == 2);
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.contains(QStringLiteral("--server"))) return runServer();
    if (!QDBusConnection::sessionBus().isConnected()) { std::fputs("notifyowner: no session bus\n", stderr); return 1; }
    if (args.contains(QStringLiteral("--activation"))) activation();
    else ownership();
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::puts("notifyowner: all checks passed");
    return failures ? 1 : 0;
}

#include "notifyowner_test.moc"
