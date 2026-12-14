#include "../src/notify.h"
#include <QCoreApplication>
#include <QDBusMessage>
#include <cstdio>

// Only the transport is fake. Complete the actual Notifier callbacks in
// arbitrary order, including across restarts of the desktop service.
class FakeNotifier final : public Notifier {
public:
    using Completion = std::function<void(const QString &, uint)>;
    QList<Completion> replies;
    QList<uint> closed;
    int fallbacks = 0;
    int clicks = 0;

    void send(const QString &topic) {
        notify(topic, topic, "body", {{"Open", [this] { ++clicks; }}}, 2500, [this] { ++fallbacks; });
    }
    void click(uint id) {
        QMetaObject::invokeMethod(this, "onActionInvoked", Q_ARG(uint, id), Q_ARG(QString, QStringLiteral("0")));
    }

private:
    void post(const QDBusMessage &, Completion reply) override { replies.append(std::move(reply)); }
    void close(const QString &, uint id) override { closed.append(id); }
};

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (false)

int main(int argc, char **argv) {
    qputenv("DBUS_SESSION_BUS_ADDRESS", "disabled:"); // never use the desktop session
    QCoreApplication app(argc, argv);
    const QString first = ":1.10", second = ":1.20";
    {
        FakeNotifier n;
        n.send("Scene");
        n.send("Scene");
        n.replies[1](first, 12);
        n.replies[0](first, 11);
        CHECK(n.closed == QList<uint>{11});
        n.click(12);
        CHECK(n.clicks == 1);
        n.click(11);
        CHECK(n.clicks == 1);
    }
    {
        FakeNotifier n;
        n.send("Fans");
        n.replies[0](first, 1);
        // A new server starts its counter at 1 again, for another topic.
        n.send("Scene");
        n.replies[1](second, 1);
        n.send("Fans");
        n.replies[2](second, 2);
        CHECK(n.closed.isEmpty());
        n.click(1);
        CHECK(n.clicks == 1);
    }
    {
        FakeNotifier n;
        n.send("Fans");
        n.replies[0](first, 7);
        n.send("Scene");
        CHECK(QMetaObject::invokeMethod(&n, "ownerChanged",
              Q_ARG(QString, QStringLiteral("org.freedesktop.Notifications")),
              Q_ARG(QString, first), Q_ARG(QString, second)));
        n.click(7);
        CHECK(n.clicks == 0);
        n.send("Fans");
        n.replies[2](second, 9);
        n.replies[1](first, 9); // late old reply must not take ownership
        n.send("Scene");
        n.replies[3](second, 10);
        n.click(9);
        CHECK(n.closed.isEmpty() && n.clicks == 1);
    }
    {
        FakeNotifier n;
        n.send("Fans");
        n.send("Fans");
        n.replies[1](first, 5);
        n.replies[0](first, 5);
        CHECK(n.closed.isEmpty());
        n.send("Scene");
        n.send("Scene");
        n.replies[2]({}, 0);
        CHECK(n.fallbacks == 0);
        n.replies[3](first, 0);
        CHECK(n.fallbacks == 1);
    }
    {
        // A server that merges identical messages (dunst's stack_duplicates) answers both
        // in-flight calls with one id, in call order. That id is the visible notification.
        FakeNotifier n;
        n.send("Fans");
        n.send("Fans");
        n.replies[0](first, 5);
        n.replies[1](first, 5);
        CHECK(n.closed.isEmpty());
        n.click(5);
        CHECK(n.clicks == 1);
    }
    {
        // A reply that carries an id but no sender name: the server showed the popup,
        // so the tray balloon must not show it a second time.
        FakeNotifier n;
        n.send("Scene");
        n.replies[0]({}, 7);
        CHECK(n.fallbacks == 0);
        n.send("Scene");
        n.replies[1]({}, 8);
        CHECK(n.fallbacks == 0 && n.closed == QList<uint>{7});
        n.click(8);
        CHECK(n.clicks == 1);
    }
    {
        // The disconnected transport still reports failure to the caller.
        Notifier n;
        int fallbacks = 0;
        n.notify("Fans", "Fans", "body", {}, 2500, [&] { ++fallbacks; });
        CHECK(fallbacks == 1);
    }
    return failures ? 1 : 0;
}
