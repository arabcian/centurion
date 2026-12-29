// What players say over D-Bus (MPRIS), sent by a stand-in on a private bus.
#include "../src/songwatch.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QThread>
#include <cstdlib>
#include <iostream>

static void check(bool ok, const char *message) {
    if (ok) return;
    std::cerr << message << '\n';
    std::exit(1);
}

static void say(QDBusConnection &player, const QString &interface, const QVariantMap &changed) {
    auto signal = QDBusMessage::createSignal(QStringLiteral("/org/mpris/MediaPlayer2"), QStringLiteral("org.freedesktop.DBus.Properties"),
                                             QStringLiteral("PropertiesChanged"));
    signal << interface << changed << QStringList();
    check(player.send(signal), "send the player's signal");
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (!QDBusConnection::sessionBus().isConnected()) return 77;
    auto player = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("player"));
    SongWatch watch;
    // The match rule goes to the bus without waiting; a call on the same connection returns only after the bus has it.
    QDBusConnection::sessionBus().call(QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
                                                                     QStringLiteral("org.freedesktop.DBus"), QStringLiteral("GetId")));
    int songs = 0, pauses = 0, plays = 0;
    QObject::connect(&watch, &SongWatch::songChanged, [&] { ++songs; });
    QObject::connect(&watch, &SongWatch::paused, [&](bool on) { ++(on ? pauses : plays); });
    const auto settle = [&](int wantedSongs, int wantedPauses, int wantedPlays, const char *message) {
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 3000 && (songs < wantedSongs || pauses < wantedPauses || plays < wantedPlays)) {
            QCoreApplication::processEvents();
            QThread::msleep(2);
        }
        for (int i = 0; i < 20; ++i) QCoreApplication::processEvents(), QThread::msleep(2);
        check(songs == wantedSongs && pauses == wantedPauses && plays == wantedPlays, message);
    };
    const QString mpris = QStringLiteral("org.mpris.MediaPlayer2.Player");
    const auto song = [](const char *id, const char *title, const char *cover = "") {
        return QVariantMap{{"Metadata", QVariantMap{{"mpris:trackid", QVariant::fromValue(QDBusObjectPath(QString::fromLatin1(id)))},
                                                    {"xesam:title", QString::fromLatin1(title)}, {"mpris:artUrl", QString::fromLatin1(cover)}}}};
    };
    say(player, mpris, song("/a", "One"));
    settle(1, 0, 0, "a new song");
    say(player, mpris, song("/a", "One", "cover.png"));
    settle(1, 0, 0, "the cover of the same song is no new song");
    say(player, mpris, song("/a", "Two"));
    settle(2, 0, 0, "a radio station changes the title alone");
    say(player, mpris, {{"PlaybackStatus", "Paused"}});
    settle(2, 1, 0, "pause");
    say(player, mpris, {{"PlaybackStatus", "Playing"}});
    settle(2, 1, 1, "play");
    say(player, mpris, {{"Volume", 0.5}});
    say(player, QStringLiteral("org.mpris.MediaPlayer2"), song("/b", "Three"));
    settle(2, 1, 1, "anything else says nothing");
    return 0;
}
