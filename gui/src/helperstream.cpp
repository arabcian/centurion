#include "helperstream.h"

#include "consolelog.h"
#include "privileged.h"
#include "simulationguard.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QProcess>
#include <QTimer>
#include <utility>

HelperStream::~HelperStream() { stop(); }

void HelperStream::start(const QString &launcher, const QString &helper, const QJsonObject &request) {
    if (simulationguard::active.load() || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN") || launcher.isEmpty()) {
        QTimer::singleShot(0, this, [this] { Q_EMIT ended(tr("This reading is not available in this session.")); });
        return;
    }
    // The root helper can outlive this object: it ends at stdin EOF, and the process object goes when it has.
    process_ = new QProcess(QCoreApplication::instance());
    consolelog::watch(process_);
    connect(process_, &QProcess::finished, process_, &QObject::deleteLater);
    connect(process_, &QProcess::errorOccurred, process_, [process = process_](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) process->deleteLater();
    });
    connect(process_, &QProcess::readyReadStandardOutput, this, &HelperStream::read);
    connect(process_, &QProcess::finished, this, [this](int code) {
        read();
        end(code == 126 || code == 127 ? tr("The reading was not authorized.") : tr("The helper ended (exit code %1).").arg(code));
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) end(process_->errorString());
    });
    process_->start(launcher, {privileged::helperPath(helper)});
    process_->write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void HelperStream::stop() {
    if (process_) process_->closeWriteChannel();
}

void HelperStream::read() {
    while (process_ && process_->canReadLine())
        Q_EMIT line(QJsonDocument::fromJson(process_->readLine(256 * 1024)).object());
}

void HelperStream::end(const QString &error) {
    if (std::exchange(process_, nullptr)) Q_EMIT ended(error);
}
