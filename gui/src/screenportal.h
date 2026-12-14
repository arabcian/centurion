#pragma once
// Screen capture for the live lighting screen effects on Wayland through the desktop's
// org.freedesktop.portal.ScreenCast, with the choice remembered.
//
// Qt's QScreenCapture asks for the screen at every start: it never passes the portal a restore
// token. This class does the portal calls itself. It asks for persistence (persist_mode 2), keeps
// the single-use restore token of the last session in a file and hands it back at the next start,
// so the desktop's chooser appears only the first time, or when the desktop no longer accepts the
// token (a monitor that is gone, permissions withdrawn: the portal then asks as usual).
//
// The pictures come from the session's PipeWire remote through `gst-launch-1.0 pipewiresrc`, in
// the way audio comes from `parec`: the child inherits the remote's file descriptor, scales to
// Width x Height and writes raw frames to its standard output.
//
// The portal calls go over a D-Bus connection of this object's own, not the application's shared one.
// The portal keeps a granted screen under the app id of the connection that asked, and a connection's
// app id is settled by its first portal call: Register("centurion") when it comes first, otherwise what
// the portal detects from the process (another id, or none, depending on how Centurion was started:
// menu, login autostart, terminal). Qt and other parts of the GUI talk to the portal on the shared
// connection before a screen effect starts, so a Register sent there was refused and a token saved
// under one id was not found under the other: the chooser came back.
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusUnixFileDescriptor>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <QVariantMap>
#include <functional>

class ScreenPortal : public QObject, protected QDBusContext {
    Q_OBJECT
public:
    /// Every frame is this size (BGRx, 4 bytes a pixel); the consumer scales it further.
    static constexpr int Width = 256, Height = 144;

    explicit ScreenPortal(QObject *parent = nullptr);
    ~ScreenPortal() override;

    /// gst-launch-1.0 is installed (cheap: a PATH lookup).
    static bool toolFound();
    /// Checks without blocking whether GStreamer's pipewiresrc element is installed (gst-inspect-1.0, at most 8 s)
    /// and calls `done` with the answer in `context`'s thread; not at all once `context` is gone.
    static void checkPlugin(QObject *context, std::function<void(bool)> done);
    /// Where the restore token is kept: <config>/centurion/screen-restore-token, owner-only.
    static QString tokenPath();

    bool running() const { return state_ != State::Idle; }
    /// Asks the portal for a monitor and starts streaming it; frame() follows, or failed().
    void start();
    /// Ends the stream and the portal session. Safe to call at any time.
    void stop();

    /// A new picture. Only the newest one is delivered when the consumer is slower than the source.
    Q_SIGNAL void frame(const QImage &image);
    /// The capture could not start or ended. The portal side is already stopped. `retryable` is true when
    /// the portal itself could not be reached (not up yet at login, a D-Bus error): trying again later can
    /// help. It is false when the desktop answered (the user dismissed its dialog, it refused) or the
    /// pipeline failed: another attempt would only open the chooser again or fail the same way.
    Q_SIGNAL void failed(const QString &error, bool retryable);

private:
    using Reply = std::function<void(uint code, const QVariantMap &results)>;
    enum class State { Idle, Starting, Streaming };

    Q_SLOT void onResponse(uint code, const QVariantMap &results);
    void request(const QString &method, QVariantList args, QVariantMap options, Reply then);
    void selectSources();
    void startStream();
    void openRemote(uint node);
    void launch(uint node);
    void readFrames();
    void fail(const QString &error, bool retryable = false);
    /// This object's own session-bus connection, (re)connected when it is not connected.
    QDBusConnection &bus();

    const QString busName_;
    QDBusConnection bus_;
    /// The portal answered Register on the current connection (a refusal is noted only for the first answer).
    bool registerAnswered_ = false;
    State state_ = State::Idle;
    /// Counts starts; answers that belong to an earlier start are ignored.
    quint64 epoch_ = 0;
    QString session_;
    QHash<QString, Reply> pending_;
    QDBusUnixFileDescriptor remote_;
    QProcess process_;
    QByteArray partialFrame_, errors_;
};
