#include "soundoutput.h"
#include "consolelog.h"

#include <QProcessEnvironment>
#include <QStandardPaths>
#include <utility>

SoundOutput::SoundOutput(QObject *parent) : QObject(parent) {
    consolelog::watch(&events_);
    consolelog::watch(&question_);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C.UTF-8"));
    for (auto *process : {&events_, &question_}) {
        process->setProcessEnvironment(environment);
        process->setStandardErrorFile(QProcess::nullDevice());
        process->setStandardInputFile(QProcess::nullDevice());
    }
    connect(&events_, &QProcess::readyReadStandardOutput, this, [this] {
        // The default output is a property of the server; the streams' own events are none of our business.
        if (events_.readAllStandardOutput().contains("on server")) ask();
    });
    connect(&question_, &QProcess::finished, this, [this](int code) {
        const QString reply = QString::fromUtf8(question_.readAllStandardOutput());
        if (tool_.isEmpty()) return;  // stopped meanwhile
        if (asked_.isEmpty()) {
            asked_ = code == 0 ? defaultSink(reply) : QString();
            if (!asked_.isEmpty()) {
                question_.start(tool_, {QStringLiteral("list"), QStringLiteral("sinks")});
                return;
            }
        }
        const QString title = titleOf(asked_, reply);
        const bool other = asked_ != name_ || title != title_;
        name_ = asked_;
        title_ = title;
        if (std::exchange(again_, false)) ask();
        if (other) Q_EMIT changed();
    });
}

SoundOutput::~SoundOutput() {
    stop();
    for (auto *process : {&events_, &question_}) {
        disconnect(process, nullptr, this, nullptr);
        if (process->state() != QProcess::NotRunning) process->waitForFinished(500);
    }
}

void SoundOutput::start() {
    if (events_.state() != QProcess::NotRunning) return;
    tool_ = QStandardPaths::findExecutable(QStringLiteral("pactl"));
    if (tool_.isEmpty()) return;
    events_.start(tool_, {QStringLiteral("subscribe")}, QIODevice::ReadOnly);
    ask();
}

void SoundOutput::stop() {
    tool_.clear();
    again_ = false;
    for (auto *process : {&events_, &question_})
        if (process->state() != QProcess::NotRunning) process->kill();
}

void SoundOutput::ask() {
    if (question_.state() != QProcess::NotRunning) {
        again_ = true;
        return;
    }
    asked_.clear();
    question_.start(tool_, {QStringLiteral("info")}, QIODevice::ReadOnly);
}

static QString valueOf(const QString &line, QLatin1String key) {
    const QString text = line.trimmed();
    return text.startsWith(key) ? text.mid(key.size()).trimmed() : QString();
}

QString SoundOutput::defaultSink(const QString &info) {
    for (const QString &line : info.split('\n'))
        if (const QString name = valueOf(line, QLatin1String("Default Sink:")); !name.isEmpty()) return name;
    return {};
}

QString SoundOutput::titleOf(const QString &name, const QString &sinks) {
    bool here = false;
    for (const QString &line : sinks.split('\n')) {
        if (const QString other = valueOf(line, QLatin1String("Name:")); !other.isEmpty()) here = other == name;
        if (const QString title = valueOf(line, QLatin1String("Description:")); here && !title.isEmpty()) return title;
    }
    return {};
}
