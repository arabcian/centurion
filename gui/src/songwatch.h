#pragma once
// What the music players say about themselves (MPRIS, on the session bus): another song, pause, play. The players send
// it when it happens; nothing is asked and nothing is kept but the name of the last song of each player, in memory.
#include <QDBusMessage>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

class SongWatch : public QObject {
    Q_OBJECT
public:
    explicit SongWatch(QObject *parent = nullptr);

    /// A player went on to another song.
    Q_SIGNAL void songChanged();
    /// A player was paused or stopped (false: it plays).
    Q_SIGNAL void paused(bool on);

private:
    Q_SLOT void playerChanged(const QString &interface, const QVariantMap &changed, const QStringList &invalidated, const QDBusMessage &message);

    QHash<QString, QString> songs_;
};
