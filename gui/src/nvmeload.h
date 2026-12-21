#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

class QProcess;

/// One sustained read load on an NVMe drive (health-reader "nvme_load"). Samples arrive once a second. The load lasts as
/// long as the helper's stdin is open, so it also ends when this process is gone.
class NvmeLoad : public QObject {
    Q_OBJECT
public:
    explicit NvmeLoad(const QString &controller, QObject *parent = nullptr);
    ~NvmeLoad() override;
    /// `launcher` is pkexec, except in tests.
    void start(const QString &launcher);
    void stop();
    /// {"name", "samples", "thermal", "limit_c", "seconds"} and, once finished, "stopped", "read_mb", "other_mb" or "error".
    const QJsonObject &run() const { return run_; }

Q_SIGNALS:
    void sampled();
    void finished();

private:
    void read();
    void end(const QString &error);
    QJsonObject run_;
    QJsonArray samples_;
    QProcess *process_ = nullptr;
    bool done_ = false;
};
