#include "screenportal.h"
#include "consolelog.h"
#include <QSaveFile>
#ifdef CENTURION_NATIVE_PIPEWIRE
#include "pipewirecapture.h"
#endif

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <memory>
#include <fcntl.h>
#include <unistd.h>
#include <utility>

namespace {
const QString Service = QStringLiteral("org.freedesktop.portal.Desktop");
const QString Object = QStringLiteral("/org/freedesktop/portal/desktop");
const QString Iface = QStringLiteral("org.freedesktop.portal.ScreenCast");
const QString RequestIface = QStringLiteral("org.freedesktop.portal.Request");
const char *const ResponseSlot = SLOT(onResponse(uint,QVariantMap));
constexpr qsizetype FrameBytes = qsizetype(ScreenPortal::Width) * ScreenPortal::Height * 4;
/// Handle tokens of this process's portal requests; the request object path is built from them.
unsigned serial = 0;

/// One entry of the portal's a(ua{sv}) stream list: the PipeWire node and its properties.
struct PortalStream {
    uint node = 0;
    QVariantMap props;
};
using PortalStreams = QList<PortalStream>;

QDBusArgument &operator<<(QDBusArgument &a, const PortalStream &s) {
    a.beginStructure();
    a << s.node << s.props;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, PortalStream &s) {
    a.beginStructure();
    a >> s.node >> s.props;
    a.endStructure();
    return a;
}

// A token is a short opaque word; anything else in the file is not one.
bool validToken(const QString &token) {
    return !token.isEmpty() && token.size() <= 256
        && std::all_of(token.begin(), token.end(), [](QChar c) { return c.isPrint() && !c.isSpace(); });
}

QString loadToken() {
    QFile file(ScreenPortal::tokenPath());
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QString token = QString::fromUtf8(file.read(512)).trimmed();
    return validToken(token) ? token : QString();
}

// The token lets whoever holds it start this app's capture without a prompt: keep it owner-only.
void saveToken(const QString &token) {
    const QString path = ScreenPortal::tokenPath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    const QByteArray bytes = token.toUtf8();
    if (!file.open(QIODevice::WriteOnly)
        || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        || file.write(bytes) != bytes.size() || !file.commit())
        consolelog::append(consolelog::Kind::Warning, QStringLiteral("screen portal"),
                           QStringLiteral("Could not save the screen permission for next launch."));
}

// A request that failed as a call (no portal, a D-Bus error) carries the error text; one the desktop
// answered carries a code. Only the first kind is worth trying again.
bool callFailed(const QVariantMap &results) {
    return results.contains(QStringLiteral("error"));
}

// Why a portal request did not succeed: an error with its text, or the code of the answer
// (1: dismissed in the desktop's dialog, anything else: ended by the desktop).
QString refusal(uint code, const QVariantMap &results) {
    if (results.contains(QStringLiteral("error")))
        return ScreenPortal::tr("Screen capture portal: %1").arg(results.value(QStringLiteral("error")).toString());
    return code == 1 ? ScreenPortal::tr("Screen sharing was cancelled.")
                     : ScreenPortal::tr("The desktop refused screen capture.");
}
} // namespace

Q_DECLARE_METATYPE(PortalStream)

// One connection for screen capture, opened at startup by registerEarly() and kept until exit.
static const QString ScreenBus = QStringLiteral("centurion-screen-portal");
// registerEarly() sent Register first on ScreenBus: a later Register there is refused and needs no note.
static bool screenRegistered = false;

static void noteRegisterRefused(const QDBusError &error) {
    consolelog::append(consolelog::Kind::Note, QStringLiteral("screen portal"),
                       ScreenPortal::tr("app id not registered (%1): the desktop keeps the screen choice under the id it "
                                        "detects for this launch")
                           .arg(error.message()));
}

void ScreenPortal::registerEarly(QObject *context, std::function<void()> done) {
    auto left = std::make_shared<int>(0);
    auto finish = std::make_shared<std::function<void()>>(std::move(done));
    const auto answered = [left, finish] {
        if (--*left == 0 && *finish) std::exchange(*finish, nullptr)();
    };
    QList<QDBusConnection> buses{QDBusConnection::sessionBus()};
    // X11 grabs the screen without the portal.
    if (QGuiApplication::platformName() != QStringLiteral("xcb"))
        buses << QDBusConnection::connectToBus(QDBusConnection::SessionBus, ScreenBus);
    for (const QDBusConnection &bus : std::as_const(buses)) {
        if (!bus.isConnected()) continue;
        ++*left;
        const bool screen = bus.name() == ScreenBus;
        if (screen) screenRegistered = true;
        QDBusMessage reg = QDBusMessage::createMethodCall(Service, Object, QStringLiteral("org.freedesktop.host.portal.Registry"),
                                                          QStringLiteral("Register"));
        reg << QStringLiteral("centurion") << QVariantMap();
        auto *w = new QDBusPendingCallWatcher(bus.asyncCall(reg, 2000), context);
        QObject::connect(w, &QDBusPendingCallWatcher::finished, context, [answered, screen](QDBusPendingCallWatcher *w) {
            w->deleteLater();
            if (screen && w->isError() && w->error().type() != QDBusError::ServiceUnknown) noteRegisterRefused(w->error());
            answered();
        });
    }
    ++*left;
    answered();  // nothing was sent: done at once
}

ScreenPortal::ScreenPortal(QObject *parent)
    : QObject(parent), busName_(ScreenBus),
      bus_(QDBusConnection::connectToBus(QDBusConnection::SessionBus, busName_)), registerAnswered_(screenRegistered) {
    qDBusRegisterMetaType<PortalStream>();
    qDBusRegisterMetaType<PortalStreams>();
    consolelog::watch(&process_);
    connect(&process_, &QProcess::readyReadStandardOutput, this, &ScreenPortal::readFrames);
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        errors_ = (errors_ + process_.readAllStandardError()).right(2000);
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (state_ != State::Idle && error == QProcess::FailedToStart) fail(tr("Could not start gst-launch-1.0."));
    });
    connect(&process_, &QProcess::finished, this, [this] {
        if (state_ == State::Idle) return;  // stopped by stop()
        // What gst-launch printed last says why (no pipewiresrc element, the stream was closed, …).
        QString detail = QString::fromLocal8Bit(errors_).trimmed();
        detail = detail.mid(detail.lastIndexOf(QLatin1Char('\n')) + 1).left(200);
        fail(detail.isEmpty() ? tr("Screen capture ended.") : tr("Screen capture ended: %1").arg(detail));
    });
}

ScreenPortal::~ScreenPortal() {
    stop();
    QDBusConnection::disconnectFromBus(busName_);
}

QDBusConnection &ScreenPortal::bus() {
    if (!bus_.isConnected()) {
        // Not up at login yet, or the connection was lost: a new one, whose first portal call is Register again.
        QDBusConnection::disconnectFromBus(busName_);
        bus_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, busName_);
        registerAnswered_ = false;
    }
    return bus_;
}

static bool nativeReader() {
#ifdef CENTURION_NATIVE_PIPEWIRE
    return qEnvironmentVariable("CENTURION_SCREEN_BACKEND") != QStringLiteral("gst");
#else
    return false;
#endif
}

bool ScreenPortal::toolFound() {
    if (nativeReader()) return true;
    return !QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0")).isEmpty();
}

void ScreenPortal::checkPlugin(QObject *context, std::function<void(bool)> done) {
    const QString inspect = QStandardPaths::findExecutable(QStringLiteral("gst-inspect-1.0"));
    // Without gst-inspect the element cannot be checked here; gst-launch reports it when it is missing.
    if (nativeReader() || inspect.isEmpty()) {
        QTimer::singleShot(0, context, [done] { done(true); });
        return;
    }
    auto *process = new QProcess(context);
    consolelog::watch(process);
    process->setProcessChannelMode(QProcess::MergedChannels);
    QTimer::singleShot(8000, process, [process] { process->kill(); });
    QObject::connect(process, &QProcess::finished, process, [process, done](int code, QProcess::ExitStatus status) {
        process->deleteLater();
        done(status == QProcess::NormalExit && code == 0);
    });
    QObject::connect(process, &QProcess::errorOccurred, process, [process, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        process->deleteLater();
        done(false);
    });
    process->start(inspect, {QStringLiteral("--exists"), QStringLiteral("pipewiresrc")}, QIODevice::ReadOnly);
}

QString ScreenPortal::tokenPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/centurion/screen-restore-token");
}

void ScreenPortal::start() {
    if (state_ != State::Idle) return;
    QDBusConnection &bus = this->bus();
    if (!bus.isConnected()) {
        Q_EMIT failed(tr("There is no D-Bus session bus for the screen capture portal."), true);
        return;
    }
    state_ = State::Starting;
    partialFrame_.clear();
    errors_.clear();
    const quint64 epoch = ++epoch_;
    // A host (non-Flatpak) app tells the portal its id first (xdg-desktop-portal 1.19+, which needs centurion.desktop
    // installed); the id is what the saved permission is kept under. It is the first portal call on this object's
    // connection; on a later start the portal refuses it (the id is already set), which changes nothing. Older
    // portals take the id from the desktop's app scope. Either way the capture goes on.
    QDBusMessage reg = QDBusMessage::createMethodCall(Service, Object, QStringLiteral("org.freedesktop.host.portal.Registry"),
                                                      QStringLiteral("Register"));
    reg << QStringLiteral("centurion") << QVariantMap();
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(reg), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, epoch](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        // No portal at all is reported by CreateSession. Any other refusal of the first Register on this connection
        // (a portal older than 1.19, no centurion.desktop) is noted once: the choice may then not be remembered.
        const bool noPortal = w->isError() && w->error().type() == QDBusError::ServiceUnknown;
        if (!noPortal && !std::exchange(registerAnswered_, true) && w->isError()) noteRegisterRefused(w->error());
        if (epoch != epoch_) return;
        request(QStringLiteral("CreateSession"), {},
                {{QStringLiteral("session_handle_token"), QStringLiteral("centurionscreen%1").arg(++serial)}},
                [this](uint code, const QVariantMap &results) {
                    const QVariant handle = results.value(QStringLiteral("session_handle"));
                    session_ = handle.userType() == qMetaTypeId<QDBusObjectPath>() ? handle.value<QDBusObjectPath>().path()
                                                                                   : handle.toString();
                    if (code != 0 || session_.isEmpty()) {
                        fail(refusal(code, results), callFailed(results));
                        return;
                    }
                    selectSources();
                });
    });
}

void ScreenPortal::stop() {
    state_ = State::Idle;
    ++epoch_;
    QDBusConnection &bus = bus_;
    for (auto it = pending_.cbegin(); it != pending_.cend(); ++it)
        bus.disconnect(Service, it.key(), RequestIface, QStringLiteral("Response"), this, ResponseSlot);
    pending_.clear();
    nativeCapture_.reset();
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(500);
    }
    if (!session_.isEmpty()) {
        // The desktop stops its sharing indicator when the session is closed.
        bus.asyncCall(QDBusMessage::createMethodCall(Service, session_, QStringLiteral("org.freedesktop.portal.Session"),
                                                     QStringLiteral("Close")));
        session_.clear();
    }
    remote_ = QDBusUnixFileDescriptor();
    partialFrame_.clear();
}

void ScreenPortal::fail(const QString &error, bool retryable) {
    stop();
    Q_EMIT failed(error, retryable);
}

/// Portal request: the answer comes as a Response signal on a request object whose path is known in
/// advance, so the signal is connected before the call (no race with a fast portal).
void ScreenPortal::request(const QString &method, QVariantList args, QVariantMap options, Reply then) {
    QDBusConnection &bus = bus_;
    const QString token = QStringLiteral("centurionscreen%1").arg(++serial);
    options.insert(QStringLiteral("handle_token"), token);
    args << options;
    QString sender = bus.baseService().mid(1);
    sender.replace(QLatin1Char('.'), QLatin1Char('_'));
    const QString path = Object + QStringLiteral("/request/") + sender + QLatin1Char('/') + token;
    pending_.insert(path, then);
    bus.connect(Service, path, RequestIface, QStringLiteral("Response"), this, ResponseSlot);
    QDBusMessage m = QDBusMessage::createMethodCall(Service, Object, Iface, method);
    m.setArguments(args);
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, path](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (!w->isError()) return;
        bus_.disconnect(Service, path, RequestIface, QStringLiteral("Response"), this, ResponseSlot);
        if (const Reply r = pending_.take(path)) r(~0u, {{QStringLiteral("error"), w->error().message()}});
    });
}

void ScreenPortal::onResponse(uint code, const QVariantMap &results) {
    const QString path = message().path();
    bus_.disconnect(Service, path, RequestIface, QStringLiteral("Response"), this, ResponseSlot);
    if (const Reply r = pending_.take(path)) r(code, results);
}

void ScreenPortal::selectSources() {
    // Monitors only (a window is no use for room lighting, and monitors are what the desktops restore
    // most reliably); persistence until the user revokes it, with the token of the last session if any.
    QVariantMap options{{QStringLiteral("types"), 1u}, {QStringLiteral("multiple"), false},
                        {QStringLiteral("persist_mode"), 2u}};
    if (const QString token = loadToken(); !token.isEmpty()) options.insert(QStringLiteral("restore_token"), token);
    request(QStringLiteral("SelectSources"), {QVariant::fromValue(QDBusObjectPath(session_))}, options,
            [this](uint code, const QVariantMap &results) {
                if (code != 0) {
                    fail(refusal(code, results), callFailed(results));
                    return;
                }
                startStream();
            });
}

void ScreenPortal::startStream() {
    request(QStringLiteral("Start"), {QVariant::fromValue(QDBusObjectPath(session_)), QString()}, {},
            [this](uint code, const QVariantMap &results) {
                if (code != 0) {
                    fail(refusal(code, results), callFailed(results));
                    return;
                }
                // The token is single-use: the one that comes back replaces the one just spent. A portal that
                // grants no persistence returns none, and then nothing is left to restore from.
                const QString token = results.value(QStringLiteral("restore_token")).toString();
                if (validToken(token)) saveToken(token);
                else QFile::remove(tokenPath());
                const PortalStreams streams = qdbus_cast<PortalStreams>(results.value(QStringLiteral("streams")));
                if (streams.isEmpty()) {
                    fail(tr("The desktop did not provide a screen to capture."));
                    return;
                }
                openRemote(streams.first().node);
            });
}

void ScreenPortal::openRemote(uint node) {
    QDBusMessage m = QDBusMessage::createMethodCall(Service, Object, Iface, QStringLiteral("OpenPipeWireRemote"));
    m << QVariant::fromValue(QDBusObjectPath(session_)) << QVariantMap();
    const quint64 epoch = epoch_;
    auto *w = new QDBusPendingCallWatcher(bus_.asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, epoch, node](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (epoch != epoch_) return;
        const QDBusPendingReply<QDBusUnixFileDescriptor> reply = *w;
        if (reply.isError() || !reply.value().isValid()) {
            fail(refusal(~0u, {{QStringLiteral("error"), reply.isError() ? reply.error().message() : QStringLiteral("no PipeWire remote")}}), true);
            return;
        }
        remote_ = reply.value();
        launch(node);
    });
}

void ScreenPortal::launch(uint node) {
    const int fd = remote_.fileDescriptor();
#ifdef CENTURION_NATIVE_PIPEWIRE
    if (nativeReader()) {
        auto capture = std::make_unique<PipeWireCapture>();
        capture->frame = [this](const QImage &image) { Q_EMIT frame(image); };
        capture->ended = [this] { fail(tr("Screen capture ended.")); };
        if (!capture->start(fd, node)) {
            fail(tr("Could not start PipeWire screen capture."));
            return;
        }
        nativeCapture_ = std::move(capture);
        state_ = State::Streaming;
        return;
    }
#endif
    process_.setProgram(QStandardPaths::findExecutable(QStringLiteral("gst-launch-1.0")));
    // Scale first (the picture is large), then convert: BGRx is QImage::Format_RGB32 byte for byte.
    process_.setArguments({QStringLiteral("-q"), QStringLiteral("pipewiresrc"), QStringLiteral("fd=%1").arg(fd),
                           QStringLiteral("path=%1").arg(node), QStringLiteral("!"), QStringLiteral("videoscale"),
                           QStringLiteral("!"), QStringLiteral("videoconvert"), QStringLiteral("!"),
                           QStringLiteral("video/x-raw,format=BGRx,width=%1,height=%2").arg(Width).arg(Height),
                           QStringLiteral("!"), QStringLiteral("fdsink"), QStringLiteral("fd=1"), QStringLiteral("sync=false")});
    // The descriptor came from the D-Bus library close-on-exec; the child needs it across exec.
    process_.setChildProcessModifier([fd] { ::setsid(); fcntl(fd, F_SETFD, 0); });  // setsid: childsession.h
    state_ = State::Streaming;
    process_.start(QIODevice::ReadOnly);
}

void ScreenPortal::readFrames() {
    const QByteArray incoming = process_.readAllStandardOutput();
    const qsizetype size = partialFrame_.size() + incoming.size();
    const qsizetype complete = size / FrameBytes;
    if (complete == 0) {
        partialFrame_.append(incoming);
        return;
    }

    // Copy just the newest picture and carry any unfinished picture to the next read.
    QImage image(Width, Height, QImage::Format_RGB32);
    const qsizetype start = (complete - 1) * FrameBytes - partialFrame_.size();
    const qsizetype prefix = std::max(qsizetype(0), -start);
    if (!image.isNull()) {
        if (prefix > 0) std::memcpy(image.bits(), partialFrame_.constData(), prefix);
        std::memcpy(image.bits() + prefix, incoming.constData() + std::max(qsizetype(0), start),
                    FrameBytes - prefix);
    }
    partialFrame_ = incoming.right(size % FrameBytes);
    if (image.isNull()) return;
    Q_EMIT frame(image);
}
