#pragma once
// Network guard block log (/var/log/centurion/netguard.log), apart from the page that shows it.
// Lives as long as the Health tab: inotify on the log and its folder, a 400 ms settle, the read position
// and the tray alert gap, plus the newest MAX_ROWS program|destination rows. The Network page is built
// only when first opened and reads the rows from here; until then nothing of its view exists.
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

class QFileSystemWatcher;

class BlockLog : public QObject {
    Q_OBJECT
public:
    static constexpr int MAX_ROWS = 1000;
    struct Row {
        qint64 seq = 0;  // newest sighting; larger is newer
        int hits = 0;
        QString when, exe, dst, dest, host;
    };

    /// Starts watching `file` and its folder and reads the existing history (no alert for it).
    explicit BlockLog(QObject *parent = nullptr, const QString &file = QStringLiteral("/var/log/centurion/netguard.log"));

    /// Reads the lines written since the last read. `announce`: alert for new blocks (tray).
    void read(bool announce);
    /// Watches the log folder and file again (they may have appeared since).
    void watch();
    /// program|destination → row; at most MAX_ROWS, the newest ones.
    const QHash<QString, Row> &rows() const { return rows_; }
    /// Keys of rows() from oldest to newest.
    QStringList keysOldestFirst() const;

Q_SIGNALS:
    /// A program was blocked just now (not the history found at start-up).
    void alert(const QString &title, const QString &message);
    /// The log was cleared, rotated or is unreadable: rows() starts over (empty until the next updated()).
    void reset();
    /// These rows are new or were seen again, oldest first; rows that fell out of the newest MAX_ROWS are gone.
    void updated(const QStringList &keys);

private:
    const QString file_, dir_;
    QFileSystemWatcher *watch_;
    QHash<QString, Row> rows_;
    qint64 pos_ = 0, seq_ = 0;
    QElapsedTimer lastAlert_;
};
