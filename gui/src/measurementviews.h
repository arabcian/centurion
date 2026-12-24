#pragma once
// Diagnostics › Live measurements (Experimental): the tiles and cards of the seven measurements. Every board has the
// same frame; what it shows comes from measurements.h.
#include "measurements.h"

#include <QElapsedTimer>
#include <QWidget>

#include <functional>

class QLabel;
class QPushButton;
class QVBoxLayout;
class CoreGrid;
class DayBars;
class LineChart;
namespace cards { class Card; class Grid; }
namespace dials { class Ring; }
namespace livetiles { class Sparkline; }

namespace measurementviews {

/// A list in columns: the first at the left, the others at the right. A cell has a strong part and a quiet one.
class Table;
/// Names with bars, as many as its card has room for.
class List;
/// One or two readings over the last 120 samples.
class Trend;
class Volumes;
class Lanes;
class Packets;

class Board : public QWidget {
public:
    explicit Board(QWidget *parent = nullptr);
    /// Samples further apart than this many seconds × 2.5 are not joined.
    void setInterval(double seconds) { interval_ = seconds; }
protected:
    struct Tile { QLabel *value; dials::Ring *ring = nullptr; livetiles::Sparkline *trace = nullptr; QString hint = {}; };
    enum class Picture { None, Ring, Trace };
    int tile(const QString &name, Picture picture = Picture::None, const QString &hint = {}, bool second = false);
    /// `big` as "182 MB/s": the unit is written small. `aside` follows it.
    void put(int i, const QString &big, const QString &aside = {}, const QString &tip = {});
    void ring(int i, std::optional<double> share);
    void trace(int i, double value);
    cards::Card *card(const QString &name, const QString &aside, bool growing);
    double interval_ = 5;
    QWidget *tiles_;
    QVBoxLayout *column_;
    cards::Grid *grid_, *results_ = nullptr;
    QList<Tile> values_;
};

class StorageBoard final : public Board {
public:
    StorageBoard();
    void present(const measurements::Storage &s);
    void showSsd(const QList<measurements::SsdWrites> &drives, const QStringList &remarks);
    void showTrace(const QJsonObject &reply);
private:
    Trend *trend_;
    List *writers_, *submitted_, *dirtied_;
    Table *drives_, *apart_;
    Volumes *volumes_;
    QWidget *volumesCard_, *apartKey_, *ssdCard_, *submittedCard_, *dirtiedCard_;
    QVBoxLayout *ssd_;
};

class SchedulerBoard final : public Board {
public:
    SchedulerBoard();
    void present(const measurements::Scheduling &s);
    void setKernel(const QString &name, const QString &evidence, const QStringList &options);
private:
    CoreGrid *cores_;
    QLabel *evidence_, *advice_;
    List *interrupts_;
    Table *places_, *options_;
    QWidget *optionsKey_;
};

class LatencyBoard final : public Board {
public:
    LatencyBoard();
    void present(const measurements::Latency &l);
    void showTrace(const QJsonObject &reply);
private:
    Trend *trend_;
    CoreGrid *cores_;
    QLabel *remark_;
    List *programs_, *wakers_, *softirqs_, *waits_, *work_;
    QWidget *softirqsKey_, *waitsCard_, *workCard_;
};

class KernelBoard final : public Board {
public:
    /// `save` stands in the middle of the page while there is nothing to compare with.
    explicit KernelBoard(QPushButton *save);
    void present(const measurements::Changes &c);
private:
    Table *missing_, *added_;
    QWidget *start_;
};

class UsbBoard final : public Board {
public:
    UsbBoard();
    void present(const measurements::Usb &u, const QJsonArray &captures);
private:
    void list();
    measurements::Usb data_;
    QString day_;
    DayBars *days_;
    QLabel *noDays_;
    Table *devices_, *hubs_, *events_;
    QWidget *hubsKey_, *capturesCard_;
    cards::Card *eventsCard_;
    QVBoxLayout *captures_;
    QPushButton *all_;
};

class WifiBoard final : public Board {
public:
    WifiBoard();
    void present(const measurements::Wifi &w);
    void showProbe(const std::optional<measurements::Probe> &probe, const QString &text);
private:
    Trend *signal_, *speed_;
    Table *details_;
    Packets *packets_;
    QLabel *probe_;
};

class AudioBoard final : public Board {
public:
    AudioBoard();
    void present(const measurements::Audio &a);
private:
    Trend *trend_;
    Table *streams_, *resting_;
    QWidget *restingKey_;
};


}  // namespace measurementviews
