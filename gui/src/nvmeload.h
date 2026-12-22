#pragma once
#include "helperstream.h"
#include <QJsonArray>

/// One sustained read load on an NVMe drive (health-reader "nvme_load"), with a sample once a second. It lasts as long as
/// the stream does.
class NvmeLoad : public QObject {
    Q_OBJECT
public:
    explicit NvmeLoad(const QString &controller, QObject *parent = nullptr);
    void start(const QString &launcher);
    void stop() { stream_.stop(); }
    /// {"name", "samples", "thermal", "limit_c", "seconds"} and, once finished, "stopped", "read_mb", "other_mb" or "error".
    const QJsonObject &run() const { return run_; }

Q_SIGNALS:
    void sampled();
    void finished();

private:
    void end(const QString &error);
    QJsonObject run_;
    QJsonArray samples_;
    HelperStream stream_;
    bool done_ = false;
};
