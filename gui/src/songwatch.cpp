#include "songwatch.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusObjectPath>

SongWatch::SongWatch(QObject *parent) : QObject(parent) {
    QDBusConnection::sessionBus().connect(QString(), QStringLiteral("/org/mpris/MediaPlayer2"),
        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"),
        {QStringLiteral("org.mpris.MediaPlayer2.Player")}, QString(),
        this, SLOT(playerChanged(QString,QVariantMap,QStringList,QDBusMessage)));
}

void SongWatch::playerChanged(const QString &, const QVariantMap &changed, const QStringList &, const QDBusMessage &message) {
    if (const auto metadata = changed.constFind(QStringLiteral("Metadata")); metadata != changed.constEnd()) {
        const auto song = qdbus_cast<QVariantMap>(*metadata);
        const QVariant track = song.value(QStringLiteral("mpris:trackid"));
        const QString id = track.canConvert<QDBusObjectPath>() ? track.value<QDBusObjectPath>().path() : track.toString();
        const QString title = song.value(QStringLiteral("xesam:title")).toString();
        const QString name = id + QLatin1Char('\n') + title;
        // Players send the cover or the length of the same song later: that is no other song.
        if (!title.isEmpty() || !id.isEmpty()) {
            if (songs_.size() > 32) songs_.clear();
            QString &last = songs_[message.service()];
            if (last != name) {
                last = name;
                Q_EMIT songChanged();
            }
        }
    }
    if (const QString status = changed.value(QStringLiteral("PlaybackStatus")).toString(); !status.isEmpty())
        Q_EMIT paused(status != QStringLiteral("Playing"));
}
