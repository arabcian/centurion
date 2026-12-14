// ScreenPortal (screenportal.h) against a fake org.freedesktop.portal.Desktop on a private session bus and
// fake gst-launch-1.0 / gst-inspect-1.0 scripts. Run under `dbus-run-session --config-file=tests/dbus-session.conf`
// (ctest does): that bus has no activatable services, so the "no portal" case cannot start a real one.
#include "../src/screenportal.h"

#include <QCoreApplication>
#include <QDBusAbstractAdaptor>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusUnixFileDescriptor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimer>
#include <cerrno>
#include <optional>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static bool waitFor(const std::function<bool()> &cond, int ms = 5000) {
    QElapsedTimer t;
    t.start();
    while (!cond() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return cond();
}

/// Lets replies and signals already on the wire reach the client.
static void settle(int ms = 200) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

static void script(const QString &path, const QByteArray &body) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(body) != body.size()
        || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) {
        std::fprintf(stderr, "cannot write %s\n", qPrintable(path));
        std::exit(1);
    }
}

static QString readToken() {
    QFile file(ScreenPortal::tokenPath());
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}

static void writeToken(const QString &token) {
    QDir().mkpath(QFileInfo(ScreenPortal::tokenPath()).absolutePath());
    QFile file(ScreenPortal::tokenPath());
    CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(token.toUtf8());
}

struct FakeStream {
    uint node = 0;
    QVariantMap props;
};
Q_DECLARE_METATYPE(FakeStream)

QDBusArgument &operator<<(QDBusArgument &a, const FakeStream &s) {
    a.beginStructure();
    a << s.node << s.props;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, FakeStream &s) {
    a.beginStructure();
    a >> s.node >> s.props;
    a.endStructure();
    return a;
}

/// What a portal does for the calls of ScreenPortal. The fake answers on a connection of its own, so every
/// call really travels through the bus. Like xdg-desktop-portal it settles a connection's app id at the
/// connection's first portal call: Register's id when Register comes first, otherwise the detected one
/// (none here, as for a program started from a terminal); a later Register is refused.
class FakePortal;

class FakeSession : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Session")
public:
    explicit FakeSession(FakePortal *portal) : portal_(portal) {}
public Q_SLOTS:
    void Close();
private:
    FakePortal *portal_;
};

class FakePortal : public QObject, protected QDBusContext {
    Q_OBJECT
public:
    explicit FakePortal(QDBusConnection bus) : bus_(bus), session_(this) {}

    // What the next Start does.
    uint startCode = 0;
    QString grantToken;
    // What was asked. `appId` is the app id the last screen-cast session was created under.
    QString appId;
    QHash<QString, QString> idOf;  // caller's unique name → its app id
    QStringList calls;
    QHash<QString, QVariantMap> options;
    QString startParent;
    int closed = 0;

    /// The caller, as the portal puts it into request and session paths.
    QString sender() const { return message().service().mid(1).replace('.', '_'); }

    /// The app id of the calling connection, settled at its first portal call.
    QString callerId() {
        const QString caller = message().service();
        if (!idOf.contains(caller)) idOf.insert(caller, QString());
        return idOf.value(caller);
    }

    void registerApp(const QString &id) {
        if (idOf.contains(message().service())) {
            sendErrorReply(QStringLiteral("org.freedesktop.portal.Error.Failed"),
                           QStringLiteral("Connection already associated with an application ID"));
            return;
        }
        idOf.insert(message().service(), id);
    }

    /// Any other portal call of the caller (Qt reading the colour scheme, for one).
    void touch() { callerId(); }

    QDBusObjectPath createSession(const QVariantMap &o) {
        appId = callerId();
        const QString path = QStringLiteral("/org/freedesktop/portal/desktop/session/") + sender() + '/'
            + o.value(QStringLiteral("session_handle_token")).toString();
        if (!sessionPath_.isEmpty()) bus_.unregisterObject(sessionPath_);
        sessionPath_ = path;
        bus_.registerObject(path, &session_, QDBusConnection::ExportAllSlots);
        return respond(QStringLiteral("CreateSession"), o, 0, {{QStringLiteral("session_handle"), path}});
    }
    QDBusObjectPath selectSources(const QVariantMap &o) {
        callerId();
        return respond(QStringLiteral("SelectSources"), o, 0, {});
    }
    QDBusObjectPath start(const QString &parent, const QVariantMap &o) {
        startParent = parent;
        QVariantMap results;
        if (startCode == 0) {
            results.insert(QStringLiteral("streams"), QVariant::fromValue(QList<FakeStream>{FakeStream{42, {}}}));
            if (!grantToken.isEmpty()) results.insert(QStringLiteral("restore_token"), grantToken);
        }
        return respond(QStringLiteral("Start"), o, startCode, results);
    }
    QDBusUnixFileDescriptor openRemote() {
        calls << QStringLiteral("OpenPipeWireRemote");
        const int fd = ::open("/dev/null", O_RDONLY);
        const QDBusUnixFileDescriptor remote(fd);  // duplicates it
        ::close(fd);
        return remote;
    }

private:
    /// The reply carries the request path; the Response signal follows on it, like the real portal's.
    QDBusObjectPath respond(const QString &method, const QVariantMap &o, uint code, const QVariantMap &results) {
        calls << method;
        options.insert(method, o);
        const QString path = QStringLiteral("/org/freedesktop/portal/desktop/request/") + sender() + '/'
            + o.value(QStringLiteral("handle_token")).toString();
        QTimer::singleShot(0, this, [this, path, code, results] {
            QDBusMessage s = QDBusMessage::createSignal(path, QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"));
            s << code << results;
            bus_.send(s);
        });
        return QDBusObjectPath(path);
    }

    QDBusConnection bus_;
    FakeSession session_;
    QString sessionPath_;
};

void FakeSession::Close() { ++portal_->closed; }

class RegistryAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.host.portal.Registry")
public:
    explicit RegistryAdaptor(FakePortal *portal) : QDBusAbstractAdaptor(portal), portal_(portal) {}
public Q_SLOTS:
    void Register(const QString &appId, const QVariantMap &) { portal_->registerApp(appId); }
private:
    FakePortal *portal_;
};

class SettingsAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Settings")
public:
    explicit SettingsAdaptor(FakePortal *portal) : QDBusAbstractAdaptor(portal), portal_(portal) {}
public Q_SLOTS:
    QDBusVariant Read(const QString &, const QString &) {
        portal_->touch();
        return QDBusVariant(0u);
    }
private:
    FakePortal *portal_;
};

class ScreenCastAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.ScreenCast")
public:
    explicit ScreenCastAdaptor(FakePortal *portal) : QDBusAbstractAdaptor(portal), portal_(portal) {}
public Q_SLOTS:
    QDBusObjectPath CreateSession(const QVariantMap &options) { return portal_->createSession(options); }
    QDBusObjectPath SelectSources(const QDBusObjectPath &, const QVariantMap &options) { return portal_->selectSources(options); }
    QDBusObjectPath Start(const QDBusObjectPath &, const QString &parentWindow, const QVariantMap &options) {
        return portal_->start(parentWindow, options);
    }
    QDBusUnixFileDescriptor OpenPipeWireRemote(const QDBusObjectPath &, const QVariantMap &) { return portal_->openRemote(); }
private:
    FakePortal *portal_;
};

static QJsonObject gstRecord(const QString &dir) {
    QFile file(dir + "/gst.json");
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (!QDBusConnection::sessionBus().isConnected()) { std::fputs("screenportal: no session bus (run under dbus-run-session)\n", stderr); return 1; }
    qDBusRegisterMetaType<FakeStream>();
    qDBusRegisterMetaType<QList<FakeStream>>();

    QTemporaryDir temp;
    CHECK(temp.isValid());
    const QString dir = temp.path();
    qputenv("XDG_CONFIG_HOME", (dir + "/config").toUtf8());
    qputenv("CENTURION_TEST_PORTAL_DIR", dir.toUtf8());
    qputenv("PATH", dir.toUtf8() + ':' + qgetenv("PATH"));
    CHECK(ScreenPortal::tokenPath() == dir + "/config/centurion/screen-restore-token");

    // gst-launch-1.0 as the portal client calls it: pipewiresrc fd=N path=NODE ! videoscale ! videoconvert ! caps
    // ! fdsink fd=1. It records its arguments and whether the remote's descriptor is open in the child, then
    // writes 256x144 BGRx frames: red on the left half, blue on the right.
    script(dir + "/gst-launch-1.0", R"(#!/usr/bin/python3
import json, os, sys, time
d = os.environ["CENTURION_TEST_PORTAL_DIR"]
args = sys.argv[1:]
if os.environ.get("CENTURION_TEST_GST_FAIL"):
    sys.stderr.write('WARNING: erroneous pipeline: no element "pipewiresrc"\n')
    sys.exit(1)
fd = int(next(a for a in args if a.startswith("fd="))[3:])
try:
    os.fstat(fd)
    is_open = True
except OSError:
    is_open = False
with open(d + "/gst.json", "w") as f:
    json.dump({"args": args, "fd_open": is_open, "pid": os.getpid()}, f)
w, h = 256, 144
frame = (bytes([0, 0, 255, 0]) * (w // 2) + bytes([255, 0, 0, 0]) * (w // 2)) * h
out = sys.stdout.buffer
if os.environ.get("CENTURION_TEST_GST_FRAGMENT"):
    other = bytes([0, 255, 0, 0]) * (w * h)
    cut = 4093
    out.write(frame[:cut])
    out.flush()
    time.sleep(0.1)
    out.write(frame[cut:] + other + frame[:cut])
    out.flush()
    while not os.path.exists(d + "/finish-frame"):
        time.sleep(0.01)
    out.write(frame[cut:])
    out.flush()
    while True:
        time.sleep(1)
while True:
    out.write(frame)
    out.flush()
    time.sleep(0.01)
)");
    script(dir + "/gst-inspect-1.0", R"(#!/bin/sh
[ "$1" = "--exists" ] && [ "$2" = "pipewiresrc" ] || exit 2
exit ${CENTURION_TEST_INSPECT:-0}
)");

    CHECK(ScreenPortal::toolFound());
    const auto plugin = [] {
        std::optional<bool> answer;
        QObject context;
        ScreenPortal::checkPlugin(&context, [&answer](bool found) { answer = found; });
        QElapsedTimer waited;
        waited.start();
        while (!answer && waited.elapsed() < 10000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        return answer;
    };
    CHECK(plugin() == std::optional<bool>(true));
    qputenv("CENTURION_TEST_INSPECT", "1");
    CHECK(plugin() == std::optional<bool>(false));
    qunsetenv("CENTURION_TEST_INSPECT");

    ScreenPortal portal;
    int frameCount = 0;
    QImage lastFrame;
    QStringList errors;
    QList<bool> retryable;
    QObject::connect(&portal, &ScreenPortal::frame, &portal, [&](const QImage &image) { ++frameCount; lastFrame = image; });
    QObject::connect(&portal, &ScreenPortal::failed, &portal, [&](const QString &error, bool again) { errors << error; retryable << again; });

    // 1. No portal on the bus: the failure names the portal and nothing keeps running.
    portal.start();
    CHECK(portal.running());
    CHECK(waitFor([&] { return !errors.isEmpty(); }));
    CHECK(errors.value(0).startsWith(QStringLiteral("Screen capture portal: ")));
    CHECK(retryable == QList<bool>{true});  // the portal may simply not be up yet
    CHECK(!portal.running() && frameCount == 0);

    // The fake portal on its own connection.
    QDBusConnection srv = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fake-portal"));
    FakePortal fake(srv);
    new RegistryAdaptor(&fake);
    new SettingsAdaptor(&fake);
    new ScreenCastAdaptor(&fake);
    CHECK(srv.registerObject(QStringLiteral("/org/freedesktop/portal/desktop"), &fake, QDBusConnection::ExportAdaptors));
    CHECK(srv.registerService(QStringLiteral("org.freedesktop.portal.Desktop")));

    const auto reset = [&] {
        settle(150);  // a Close from the scenario before must not be counted in this one
        frameCount = 0;
        lastFrame = QImage();
        errors.clear();
        retryable.clear();
        fake.calls.clear();
        fake.options.clear();
        fake.closed = 0;
        QFile::remove(dir + "/gst.json");
    };

    // The application's shared connection has used the portal before any screen effect (Qt reads the colour
    // scheme): its app id is settled, and a Register sent there would be refused.
    {
        QDBusMessage read = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.portal.Desktop"),
                                                           QStringLiteral("/org/freedesktop/portal/desktop"),
                                                           QStringLiteral("org.freedesktop.portal.Settings"), QStringLiteral("Read"));
        read << QStringLiteral("org.freedesktop.appearance") << QStringLiteral("color-scheme");
        // Asynchronous: the fake answers from this thread's event loop.
        QDBusPendingCall pending = QDBusConnection::sessionBus().asyncCall(read);
        CHECK(waitFor([&] { return pending.isFinished(); }));
        CHECK(!pending.isError());
        CHECK(fake.idOf.value(QDBusConnection::sessionBus().baseService(), QStringLiteral("?")).isEmpty());
    }

    // 2. First run: no token to give. The session is created under the registered app id all the same (the portal
    // calls use a connection whose first portal call is Register). Persistence is asked for, the token that comes
    // back is kept (owner only), and the stream of the remote's descriptor reaches the child intact.
    reset();
    fake.grantToken = QStringLiteral("T1");
    portal.start();
    CHECK(waitFor([&] { return frameCount >= 2; }));
    CHECK(errors.isEmpty() && portal.running());
    CHECK(fake.appId == QLatin1String("centurion"));
    CHECK((fake.calls == QStringList{"CreateSession", "SelectSources", "Start", "OpenPipeWireRemote"}));
    const QVariantMap select = fake.options.value("SelectSources");
    CHECK(select.value("persist_mode").toUInt() == 2 && select.value("persist_mode").typeId() == QMetaType::UInt);
    CHECK(select.value("types").toUInt() == 1 && !select.value("multiple").toBool());
    CHECK(!select.contains("restore_token"));
    CHECK(fake.startParent.isEmpty());
    CHECK(readToken() == QLatin1String("T1"));
    const auto mode = QFileInfo(ScreenPortal::tokenPath()).permissions();
    CHECK(mode.testFlag(QFileDevice::ReadOwner) && mode.testFlag(QFileDevice::WriteOwner));
    CHECK(!(mode & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup | QFileDevice::ReadOther
                    | QFileDevice::WriteOther | QFileDevice::ExeOther)));
    CHECK(lastFrame.size() == QSize(256, 144) && lastFrame.format() == QImage::Format_RGB32);
    CHECK(lastFrame.pixel(0, 0) == 0xffff0000u && lastFrame.pixel(255, 143) == 0xff0000ffu);
    const QJsonObject gst = gstRecord(dir);
    CHECK(gst.value("fd_open").toBool());
    QStringList args;
    for (const auto &a : gst.value("args").toArray()) args << a.toString();
    CHECK(args.value(0) == "-q" && args.value(1) == "pipewiresrc" && args.contains("path=42") && args.contains("fdsink"));
    CHECK(args.contains("video/x-raw,format=BGRx,width=256,height=144"));
    const int pid = gst.value("pid").toInt();
    CHECK(pid > 0 && ::kill(pid, 0) == 0);
    portal.stop();
    portal.stop();  // harmless twice
    CHECK(!portal.running());
    CHECK(waitFor([&] { return fake.closed == 1; }));
    CHECK(::kill(pid, 0) != 0 && errno == ESRCH);
    const int stopped = frameCount;
    settle();
    CHECK(frameCount == stopped && errors.isEmpty());

    // 3. Second run on the same object: the saved token is handed back, and the new one replaces it.
    reset();
    fake.grantToken = QStringLiteral("T2");
    portal.start();
    CHECK(waitFor([&] { return frameCount >= 1; }));
    CHECK(fake.options.value("SelectSources").value("restore_token").toString() == QLatin1String("T1"));
    CHECK(fake.appId == QLatin1String("centurion"));  // the second Register was refused; the id stays
    CHECK(readToken() == QLatin1String("T2"));
    portal.stop();

    // 3b. A new ScreenPortal (the next launch) registers again on a connection of its own: the same app id, so the
    // token saved by the previous one is honoured.
    {
        reset();
        ScreenPortal next;
        int nextFrames = 0;
        QObject::connect(&next, &ScreenPortal::frame, &next, [&](const QImage &) { ++nextFrames; });
        fake.grantToken = QStringLiteral("T2b");
        next.start();
        CHECK(waitFor([&] { return nextFrames >= 1; }));
        CHECK(fake.appId == QLatin1String("centurion"));
        CHECK(fake.options.value("SelectSources").value("restore_token").toString() == QLatin1String("T2"));
        CHECK(readToken() == QLatin1String("T2b"));
        next.stop();
        writeToken(QStringLiteral("T2"));
    }

    // 4. A portal that grants no persistence returns no token: the spent one is removed, not kept.
    reset();
    fake.grantToken.clear();
    portal.start();
    CHECK(waitFor([&] { return frameCount >= 1; }));
    CHECK(fake.options.value("SelectSources").value("restore_token").toString() == QLatin1String("T2"));
    CHECK(!QFile::exists(ScreenPortal::tokenPath()));
    portal.stop();

    // 5. Dismissed in the desktop's dialog, or ended by the desktop: reported, nothing is launched, the
    // session is closed, and the saved token stays.
    reset();
    writeToken(QStringLiteral("T9"));
    fake.startCode = 1;
    portal.start();
    CHECK(waitFor([&] { return !errors.isEmpty(); }));
    CHECK(errors == QStringList{"Screen sharing was cancelled."});
    CHECK(retryable == QList<bool>{false});  // the desktop answered: asking again would only reopen its dialog
    CHECK(!portal.running() && frameCount == 0 && !QFile::exists(dir + "/gst.json"));
    CHECK(waitFor([&] { return fake.closed == 1; }));
    CHECK(readToken() == QLatin1String("T9"));
    reset();
    fake.startCode = 2;
    portal.start();
    CHECK(waitFor([&] { return !errors.isEmpty(); }));
    CHECK(errors == QStringList{"The desktop refused screen capture."});
    fake.startCode = 0;

    // 6. gst-launch cannot build the pipeline: its last line is the reason, and the portal side is closed.
    reset();
    fake.grantToken = QStringLiteral("T3");
    qputenv("CENTURION_TEST_GST_FAIL", "1");
    portal.start();
    CHECK(waitFor([&] { return !errors.isEmpty(); }));
    CHECK(errors.value(0).startsWith(QStringLiteral("Screen capture ended: ")) && errors.value(0).contains("no element"));
    CHECK(retryable == QList<bool>{false});
    CHECK(!portal.running() && frameCount == 0);
    CHECK(waitFor([&] { return fake.closed == 1; }));
    qunsetenv("CENTURION_TEST_GST_FAIL");

    // 7. A damaged token file is not sent to the portal.
    reset();
    writeToken(QString(300, QLatin1Char('x')));
    fake.grantToken = QStringLiteral("T4");
    portal.start();
    CHECK(waitFor([&] { return frameCount >= 1; }));
    CHECK(!fake.options.value("SelectSources").contains("restore_token"));
    CHECK(readToken() == QLatin1String("T4"));
    portal.stop();

    // 8. Stopped while the portal is still being asked: no picture and no failure arrive afterwards.
    reset();
    portal.start();
    portal.stop();
    settle(400);
    CHECK(frameCount == 0 && errors.isEmpty() && !portal.running());

    // A short read followed by a burst and a trailing fragment must keep the stream aligned.
    reset();
    qputenv("CENTURION_TEST_GST_FRAGMENT", "1");
    portal.start();
    CHECK(waitFor([&] { return !lastFrame.isNull() && lastFrame.pixel(0, 0) == 0xff00ff00u; }));
    CHECK(!lastFrame.isNull() && lastFrame.pixel(255, 143) == 0xff00ff00u);
    QFile finishFrame(dir + "/finish-frame");
    CHECK(finishFrame.open(QIODevice::WriteOnly));
    finishFrame.close();
    CHECK(waitFor([&] { return !lastFrame.isNull() && lastFrame.pixel(0, 0) == 0xffff0000u; }));
    CHECK(!lastFrame.isNull() && lastFrame.pixel(255, 143) == 0xff0000ffu);
    CHECK(errors.isEmpty());
    portal.stop();
    qunsetenv("CENTURION_TEST_GST_FRAGMENT");

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    else std::puts("screenportal: all checks passed");
    return failures ? 1 : 0;
}

#include "screenportal_test.moc"
