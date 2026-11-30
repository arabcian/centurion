#include "shortcuts.h"
#include "scenes.h"
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <cstdio>

static const QString SERVICE = QStringLiteral("org.freedesktop.portal.Desktop");
static const QString OBJECT = QStringLiteral("/org/freedesktop/portal/desktop");
static const QString IFACE = QStringLiteral("org.freedesktop.portal.GlobalShortcuts");
static const QString REQUEST = QStringLiteral("org.freedesktop.portal.Request");
static const char *RESPONSE_SLOT = SLOT(onResponse(uint,QVariantMap));

/// One entry of the portal's a(sa{sv}) shortcut lists.
struct PortalShortcut {
    QString id;
    QVariantMap props;
};
using PortalShortcuts = QList<PortalShortcut>;
Q_DECLARE_METATYPE(PortalShortcut)

QDBusArgument &operator<<(QDBusArgument &a, const PortalShortcut &s) {
    a.beginStructure();
    a << s.id << s.props;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, PortalShortcut &s) {
    a.beginStructure();
    a >> s.id >> s.props;
    a.endStructure();
    return a;
}

GlobalShortcuts::GlobalShortcuts(SceneEngine *eng, QObject *parent) : QObject(parent), eng_(eng) {
    qDBusRegisterMetaType<PortalShortcut>();
    qDBusRegisterMetaType<PortalShortcuts>();
    auto bus = QDBusConnection::sessionBus();
    bus.connect(SERVICE, OBJECT, IFACE, QStringLiteral("Activated"), this, SLOT(onActivated(QDBusMessage)));
    bus.connect(SERVICE, OBJECT, IFACE, QStringLiteral("ShortcutsChanged"), this, SLOT(onShortcutsChanged(QDBusMessage)));
}

void GlobalShortcuts::sync() {
    ids_.clear();
    desired_.clear();
    for (const auto &name : scenes::names()) {
        const auto scene = scenes::load(name);
        if (!scene || scene->shortcut.isEmpty()) continue;
        const auto id = idFor(name, scenes::shortcutRevision(name));
        ids_.insert(name, id);
        desired_.insert(id, portalTrigger(QKeySequence::fromString(scene->shortcut, QKeySequence::PortableText)));
    }
    if (state_ == State::Starting) return;  // a pending bind will reconcile any changes
    if (session_.isEmpty() && desired_.isEmpty()) return;
    if (state_ == State::Ready && desired_ == submitted_ && !bindFailed_) return;
    start();
}

void GlobalShortcuts::start() {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) { state_ = State::Unavailable; Q_EMIT changed(); return; }
    state_ = State::Starting;
    bindFailed_ = false;
    triggers_.clear();
    Q_EMIT changed();
    if (!session_.isEmpty()) {
        // BindShortcuts is once per portal session. Close this application session
        // before opening its replacement; the desktop login session stays active.
        QDBusMessage close = QDBusMessage::createMethodCall(SERVICE, session_,
            QStringLiteral("org.freedesktop.portal.Session"), QStringLiteral("Close"));
        session_.clear();
        auto *watch = new QDBusPendingCallWatcher(bus.asyncCall(close), this);
        connect(watch, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *done) {
            done->deleteLater();
            createSession();
        });
        return;
    }
    if (registryTried_) { createSession(); return; }
    registryTried_ = true;
    QDBusMessage reg = QDBusMessage::createMethodCall(SERVICE, OBJECT, QStringLiteral("org.freedesktop.host.portal.Registry"),
                                                      QStringLiteral("Register"));
    reg << QStringLiteral("centurion") << QVariantMap();
    auto *watch = new QDBusPendingCallWatcher(bus.asyncCall(reg), this);
    connect(watch, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *done) {
        done->deleteLater();
        createSession();
    });
}

void GlobalShortcuts::createSession() {
    request(QStringLiteral("CreateSession"), {}, {{QStringLiteral("session_handle_token"), QStringLiteral("centurion%1").arg(++serial_)}},
            [this](uint code, const QVariantMap &result) {
                const auto handle = result.value(QStringLiteral("session_handle"));
                session_ = handle.userType() == qMetaTypeId<QDBusObjectPath>() ? handle.value<QDBusObjectPath>().path() : handle.toString();
                if (code != 0 || session_.isEmpty()) {
                    state_ = State::Unavailable;
                    Q_EMIT changed();
                    return;
                }
                bind();
                if (!version_) readVersion();
            });
}

/// Portal request: the answer comes as a Response signal on a request object whose path is known in
/// advance, so the signal is connected before the call (no race with a fast portal).
void GlobalShortcuts::request(const QString &method, QVariantList args, QVariantMap options, Reply then) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    const QString token = QStringLiteral("centurion%1").arg(++serial_);
    options.insert(QStringLiteral("handle_token"), token);
    args << options;
    QString sender = bus.baseService().mid(1);
    sender.replace('.', '_');
    const QString path = OBJECT + QStringLiteral("/request/") + sender + '/' + token;
    pending_.insert(path, then);
    bus.connect(SERVICE, path, REQUEST, QStringLiteral("Response"), this, RESPONSE_SLOT);
    QDBusMessage m = QDBusMessage::createMethodCall(SERVICE, OBJECT, IFACE, method);
    m.setArguments(args);
    auto *w = new QDBusPendingCallWatcher(bus.asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this, path, method](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (!w->isError()) return;
        std::fprintf(stderr, "centurion: global shortcuts: %s: %s\n", qPrintable(method), qPrintable(w->error().message()));
        QDBusConnection::sessionBus().disconnect(SERVICE, path, REQUEST, QStringLiteral("Response"), this, RESPONSE_SLOT);
        if (const Reply r = pending_.take(path)) r(~0u, {});
    });
}

void GlobalShortcuts::onResponse(uint code, const QVariantMap &results) {
    const QString path = message().path();
    QDBusConnection::sessionBus().disconnect(SERVICE, path, REQUEST, QStringLiteral("Response"), this, RESPONSE_SLOT);
    if (const Reply r = pending_.take(path)) r(code, results);
}

void GlobalShortcuts::bind() {
    submitted_ = desired_;
    PortalShortcuts entries;
    for (auto it = ids_.cbegin(); it != ids_.cend(); ++it) {
        QVariantMap props{{QStringLiteral("description"), tr("Apply scene %1").arg(it.key())}};
        const auto preferred = submitted_.value(it.value());
        if (!preferred.isEmpty()) props.insert(QStringLiteral("preferred_trigger"), preferred);
        entries << PortalShortcut{it.value(), props};
    }
    request(QStringLiteral("BindShortcuts"), {QVariant::fromValue(QDBusObjectPath(session_)), QVariant::fromValue(entries), QString()}, {},
            [this](uint code, const QVariantMap &result) {
                state_ = State::Ready;
                bindFailed_ = code != 0;
                if (desired_ != submitted_) { start(); return; }
                storeTriggers(result.value(QStringLiteral("shortcuts")));
            });
}

void GlobalShortcuts::storeTriggers(const QVariant &shortcuts) {
    triggers_.clear();
    if (shortcuts.isValid())
        for (const PortalShortcut &s : qdbus_cast<PortalShortcuts>(shortcuts))
            triggers_.insert(s.id, s.props.value(QStringLiteral("trigger_description")).toString());
    Q_EMIT changed();
}

void GlobalShortcuts::readVersion() {
    QDBusMessage m = QDBusMessage::createMethodCall(SERVICE, OBJECT, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    m << IFACE << QStringLiteral("version");
    auto *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        const QDBusPendingReply<QDBusVariant> r = *w;
        if (r.isError()) return;
        version_ = r.value().variant().toUInt();
        Q_EMIT changed();
    });
}

void GlobalShortcuts::configure() {
    if (!canConfigure()) return;
    QDBusMessage m = QDBusMessage::createMethodCall(SERVICE, OBJECT, IFACE, QStringLiteral("ConfigureShortcuts"));
    m << QVariant::fromValue(QDBusObjectPath(session_)) << QString() << QVariantMap();
    auto *w = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(m), this);
    connect(w, &QDBusPendingCallWatcher::finished, this, [](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        if (w->isError()) std::fprintf(stderr, "centurion: global shortcuts: ConfigureShortcuts: %s\n", qPrintable(w->error().message()));
    });
}

void GlobalShortcuts::onActivated(const QDBusMessage &m) {
    const QVariantList a = m.arguments();
    if (a.size() < 2 || a.at(0).value<QDBusObjectPath>().path() != session_) return;
    const QString id = a.at(1).toString();
    const QString name = ids_.key(id);
    if (!name.isEmpty() && scenes::names().contains(name)) eng_->apply(name, QStringLiteral("shortcut"));
}

void GlobalShortcuts::onShortcutsChanged(const QDBusMessage &m) {
    const QVariantList a = m.arguments();
    if (a.size() >= 2 && a.at(0).value<QDBusObjectPath>().path() == session_) storeTriggers(a.at(1));
}
