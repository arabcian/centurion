#pragma once
#include <QJsonObject>
#include <QObject>

class QProcess;

/// A root helper that answers with one JSON line after another for as long as its stdin is open. Closing stdin ends it,
/// so it also ends when this object or this process is gone.
class HelperStream : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~HelperStream() override;
    /// `launcher` is pkexec, except in tests.
    void start(const QString &launcher, const QString &helper, const QJsonObject &request, const QStringList &arguments = {});
    /// `lastWords` is written before stdin closes, for a helper that tells a deliberate end from a lost caller.
    void stop(const QByteArray &lastWords = {});

Q_SIGNALS:
    void line(const QJsonObject &reply);
    /// Once, after the last line. `error` is why it ended, whether or not that was expected.
    void ended(const QString &error);

private:
    void read();
    void end(const QString &error);
    QProcess *process_ = nullptr;
};
