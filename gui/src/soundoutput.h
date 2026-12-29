#pragma once

#include <QObject>
#include <QProcess>
#include <QString>

/// The default playback output, by name. It is asked for once and again when the sound server reports a change.
/// Needs `pactl`, which comes with `parec`; without it the name stays empty.
class SoundOutput : public QObject {
    Q_OBJECT
public:
    explicit SoundOutput(QObject *parent = nullptr);
    ~SoundOutput() override;
    void start();
    void stop();
    /// The sound server's own name of the output, the same after every restart. Empty = not known.
    QString name() const { return name_; }
    /// The name people know it by.
    QString title() const { return title_.isEmpty() ? name_ : title_; }

    /// What `pactl info` and `pactl list sinks` say (in English).
    static QString defaultSink(const QString &info);
    static QString titleOf(const QString &name, const QString &sinks);

    Q_SIGNAL void changed();

private:
    void ask();
    QProcess events_, question_;
    QString tool_, name_, title_, asked_;
    bool again_ = false;
};
