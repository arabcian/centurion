#include "../src/smartwatch.h"
#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSettings>
#include <QLockFile>
#include <QTemporaryDir>
#include <cstdlib>
#include <limits>
#include <sys/stat.h>

// Always active, including Release/NDEBUG. No helper or device access.
#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (false)
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    qputenv("XDG_STATE_HOME", dir.path().toUtf8());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    QCoreApplication::setOrganizationName("CenturionFixture");
    QCoreApplication::setApplicationName("SmartHistory");
    CHECK(!smart::automaticSamplingEnabled());
    smart::setAutomaticSamplingEnabled(true); CHECK(smart::automaticSamplingEnabled());
    smart::setAutomaticSamplingEnabled(false); CHECK(!smart::automaticSamplingEnabled());
    using S=smart::RecordStatus;
    const QString id="disk|1000|0123456789ab";
    const QString file=dir.filePath("centurion/smart.json");
    const auto top=std::numeric_limits<qint64>::max();
    QJsonObject good{{"id",id},{"model","disk"},{"media_errors",QJsonValue(top-1)},{"secret","do not store"}};
    QJsonObject failed{{"dev","/dev/fake"},{"error","read failed"}};
    CHECK(smart::record({}).status==S::NoUsableSamples);
    CHECK(smart::record(QJsonArray{failed}).status==S::NoUsableSamples);
    CHECK(!QFile::exists(file));
    CHECK(smart::record(QJsonArray{QJsonObject{{"id",id}}}).status==S::NoUsableSamples);
    CHECK(smart::record(QJsonArray{good,good}).status==S::NoUsableSamples);
    const auto partial = smart::record(QJsonArray{good,failed});
    CHECK(partial.status == S::Partial);
    CHECK(partial.historyDisks == smart::loadHistory()["disks"].toObject());
    CHECK(!smart::loadHistory().contains("sampled"));
    const auto sample=[](const QString &key) {return smart::loadHistory().value("disks").toObject().value(key).toObject().value("samples").toArray().last().toObject();};
    CHECK(smart::counter(sample(id),"media_errors")==top-1);
    CHECK(!sample(id).contains("secret"));
    good["media_errors"]=QJsonValue(top);
    const auto saved=smart::record(QJsonArray{good});
    CHECK(saved.status==S::Saved && saved.alerts.size()==1 && saved.alerts.first().endsWith("1"));
    CHECK(smart::counter(sample(id),"media_errors")==top);
    CHECK(saved.historyDisks == smart::loadHistory()["disks"].toObject());
    CHECK(saved.historyDisks != partial.historyDisks);
    {
        QLockFile lock(file + ".lock");
        CHECK(lock.tryLock(0));
        const auto blocked = smart::record({good});
        CHECK(blocked.status == S::Unavailable && blocked.historyDisks == saved.historyDisks);
    }
    CHECK(smart::loadHistory().value("sampled").toString()==QDate::currentDate().toString(Qt::ISODate));
    CHECK(smart::record(QJsonArray{good}).alerts.isEmpty());
    CHECK(!smart::counter(QJsonObject{{"n",-1}},"n"));
    CHECK(!smart::counter(QJsonObject{{"n",1.5}},"n"));
    CHECK(!smart::counter(QJsonObject{{"n","12"}},"n"));
    QFile corrupt(file); CHECK(corrupt.open(QIODevice::WriteOnly|QIODevice::Truncate)); CHECK(corrupt.write("{bad")==4); corrupt.close();
    CHECK(smart::record(QJsonArray{good}).status==S::Unavailable);
    CHECK(corrupt.open(QIODevice::ReadOnly)); CHECK(corrupt.readAll()=="{bad");
    corrupt.close();
    CHECK(corrupt.remove());
    if (app.arguments().contains("--fifo")) {
        CHECK(::mkfifo(QFile::encodeName(file).constData(), 0600) == 0);
        CHECK(!smart::historySnapshot());
        CHECK(smart::record({good}).status == S::Unavailable);
        return 0;
    }
    const auto target = dir.filePath("other.json");
    QFile other(target);
    CHECK(other.open(QIODevice::WriteOnly));
    const QByteArray original = R"({"disks":{}})";
    CHECK(other.write(original) == original.size());
    other.close();
    CHECK(QFile::link(target, file));
    const auto status = smart::record({good}).status;
    CHECK(other.open(QIODevice::ReadOnly) && other.readAll() == original);
    CHECK(status == S::Unavailable && !smart::historySnapshot());
    CHECK(other.remove());
    CHECK(!smart::historySnapshot() && smart::record({good}).status == S::Unavailable);
    CHECK(!QFile::exists(target) && QFileInfo(file).isSymLink());
    return 0;
}
