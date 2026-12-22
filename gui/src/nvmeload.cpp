#include "nvmeload.h"

NvmeLoad::NvmeLoad(const QString &controller, QObject *parent) : QObject(parent), run_{{"name", controller}} {
    connect(&stream_, &HelperStream::ended, this, &NvmeLoad::end);
    connect(&stream_, &HelperStream::line, this, [this](const QJsonObject &line) {
        if (done_) return;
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
    });
}

void NvmeLoad::start(const QString &launcher) {
    stream_.start(launcher, QStringLiteral("health-reader"), {{"op", "nvme_load"}, {"controller", run_.value("name")}});
}

void NvmeLoad::end(const QString &error) {
    if (done_) return;
    done_ = true;
    if (!error.isEmpty()) run_.insert("error", error);
    Q_EMIT finished();
}
