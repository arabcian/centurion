#include "nvmeload.h"

#include "consolelog.h"
#include "privileged.h"
#include "simulationguard.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QProcess>
#include <QTimer>

NvmeLoad::NvmeLoad(const QString &controller, QObject *parent) : QObject(parent), run_{{"name", controller}} {}

NvmeLoad::~NvmeLoad() { stop(); }

void NvmeLoad::start(const QString &launcher) {
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") || launcher.isEmpty()) {
        QTimer::singleShot(0, this, [this] { end(tr("The load test is not available in this session.")); });
        return;
    }
    // The root helper can outlive this object: it ends at stdin EOF, and the process object goes when it has.
    process_ = new QProcess(QCoreApplication::instance());
    consolelog::watch(process_);
    connect(process_, &QProcess::readyReadStandardOutput, this, &NvmeLoad::read);
    connect(process_, &QProcess::finished, this, [this](int code) {
        read();
        end(code == 126 || code == 127 ? tr("The load test was not authorized.") : tr("The load test ended without a result (exit code %1).").arg(code));
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) end(process_->errorString());
    });
    connect(process_, &QProcess::finished, process_, &QObject::deleteLater);
    connect(process_, &QProcess::errorOccurred, process_, [process = process_](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) process->deleteLater();
    });
    process_->start(launcher, {privileged::helperPath(QStringLiteral("health-reader"))});
    process_->write(QJsonDocument(QJsonObject{{"op", "nvme_load"}, {"controller", run_.value("name")}}).toJson(QJsonDocument::Compact) + '\n');
}

void NvmeLoad::stop() {
    if (process_ && !done_) process_->closeWriteChannel();
}

void NvmeLoad::read() {
    while (!done_ && process_->canReadLine()) {
        const auto line = QJsonDocument::fromJson(process_->readLine(64 * 1024)).object();
        if (line.contains("ok")) {
            for (const auto *key : {"stopped", "read_mb", "other_mb"}) run_.insert(QLatin1String(key), line.value(QLatin1String(key)));
            const auto error = line.value("error").toString();
            end(line.value("ok").toBool() ? QString() : error.isEmpty() ? tr("The load test failed.") : error);
        } else if (line.contains("t")) {
            samples_.append(line);
            run_.insert("samples", samples_);
            Q_EMIT sampled();
        } else {
            for (auto it = line.begin(); it != line.end(); ++it) run_.insert(it.key(), it.value());
        }
    }
}

void NvmeLoad::end(const QString &error) {
    if (done_) return;
    done_ = true;
    if (!error.isEmpty()) run_.insert("error", error);
    Q_EMIT finished();
}
