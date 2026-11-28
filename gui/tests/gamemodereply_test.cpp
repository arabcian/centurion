// GameMode ListGames reply decoding over a real (private) session bus: a(io) as returned by GameMode 1.8.1,
// a(is), and rejected shapes. Run under `dbus-run-session --config-file=tests/dbus-session.conf` (ctest does).
#include "../src/gamemodereply.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusVirtualObject>
#include <QEventLoop>
#include <QTimer>
#include <cstdio>
#include <functional>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

/// Answers every method call with a reply built by `make`.
class Fake : public QDBusVirtualObject {
public:
    std::function<QVariantList()> make;
    QString introspect(const QString &) const override { return {}; }
    bool handleMessage(const QDBusMessage &m, const QDBusConnection &c) override {
        QDBusMessage r = m.createReply();
        r.setArguments(make());
        return c.send(r);
    }
};

static std::optional<QList<int>> ask(QDBusConnection &client, const char *service) {
    auto msg = QDBusMessage::createMethodCall(QString::fromLatin1(service), QStringLiteral("/com/feralinteractive/GameMode"),
                                              QStringLiteral("com.feralinteractive.GameMode"), QStringLiteral("ListGames"));
    QEventLoop loop;
    QDBusMessage reply;
    auto *w = new QDBusPendingCallWatcher(client.asyncCall(msg, 3000));
    QObject::connect(w, &QDBusPendingCallWatcher::finished, [&](QDBusPendingCallWatcher *d) { reply = d->reply(); loop.quit(); });
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    loop.exec();
    return gamemodereply::clientPids(reply);
}

struct IoRow { int pid; QDBusObjectPath path; };
struct IsRow { int pid; QString path; };
struct IiRow { int pid; int other; };
Q_DECLARE_METATYPE(IoRow) Q_DECLARE_METATYPE(QList<IoRow>)
Q_DECLARE_METATYPE(IsRow) Q_DECLARE_METATYPE(QList<IsRow>)
Q_DECLARE_METATYPE(IiRow) Q_DECLARE_METATYPE(QList<IiRow>)
QDBusArgument &operator<<(QDBusArgument &a, const IoRow &r) { a.beginStructure(); a << r.pid << r.path; a.endStructure(); return a; }
const QDBusArgument &operator>>(const QDBusArgument &a, IoRow &r) { a.beginStructure(); a >> r.pid >> r.path; a.endStructure(); return a; }
QDBusArgument &operator<<(QDBusArgument &a, const IsRow &r) { a.beginStructure(); a << r.pid << r.path; a.endStructure(); return a; }
const QDBusArgument &operator>>(const QDBusArgument &a, IsRow &r) { a.beginStructure(); a >> r.pid >> r.path; a.endStructure(); return a; }
QDBusArgument &operator<<(QDBusArgument &a, const IiRow &r) { a.beginStructure(); a << r.pid << r.other; a.endStructure(); return a; }
const QDBusArgument &operator>>(const QDBusArgument &a, IiRow &r) { a.beginStructure(); a >> r.pid >> r.other; a.endStructure(); return a; }

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    qDBusRegisterMetaType<IoRow>(); qDBusRegisterMetaType<QList<IoRow>>();
    qDBusRegisterMetaType<IsRow>(); qDBusRegisterMetaType<QList<IsRow>>();
    qDBusRegisterMetaType<IiRow>(); qDBusRegisterMetaType<QList<IiRow>>();
    auto server = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("server"));
    auto client = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("client"));
    CHECK(server.isConnected() && client.isConnected());
    const char *name = "org.centurion.test.GameMode";
    CHECK(server.registerService(QString::fromLatin1(name)));
    Fake fake;
    CHECK(server.registerVirtualObject(QStringLiteral("/com/feralinteractive/GameMode"), &fake, QDBusConnection::SingleNode));
    const QDBusObjectPath op(QStringLiteral("/com/feralinteractive/GameMode/Client1"));

    fake.make = [] { return QVariantList{QVariant::fromValue(QList<IoRow>{})}; };
    { auto r = ask(client, name); CHECK(r && r->isEmpty()); }                       // 1.8.1, no games: known-empty
    fake.make = [&] { return QVariantList{QVariant::fromValue(QList<IoRow>{{4242, op}, {77, op}})}; };
    { auto r = ask(client, name); CHECK(r && *r == QList<int>({4242, 77})); }       // a(io)
    fake.make = [] { return QVariantList{QVariant::fromValue(QList<IsRow>{{9001, QStringLiteral("/x")}})}; };
    { auto r = ask(client, name); CHECK(r && *r == QList<int>({9001})); }           // a(is)
    fake.make = [] { return QVariantList{QVariant::fromValue(QList<IiRow>{{1234, 5}})}; };
    CHECK(!ask(client, name));                                                       // unknown element type
    fake.make = [] { return QVariantList{QStringList{QStringLiteral("x")}}; };
    CHECK(!ask(client, name));                                                       // as
    fake.make = [&] { return QVariantList{QVariant::fromValue(QList<IoRow>{{1, op}})}; };
    CHECK(!ask(client, name));                                                       // pid 1 is never a game
    fake.make = [&] { return QVariantList{QVariant::fromValue(QList<IoRow>{{-5, op}})}; };
    CHECK(!ask(client, name));                                                       // negative pid
    fake.make = [] { return QVariantList{}; };
    CHECK(!ask(client, name));                                                       // no arguments
    fake.make = [&] { return QVariantList{QVariant::fromValue(QList<IoRow>{}), QVariant::fromValue(QList<IoRow>{})}; };
    CHECK(!ask(client, name));                                                       // two arguments
    return failures ? 1 : 0;
}
