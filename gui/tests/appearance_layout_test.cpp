#include "../src/theme.h"
#include "../src/charts.h"
#include "../src/zone4canvas.h"
#include <QKeyEvent>
#include <QMouseEvent>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QGroupBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>
#include <cstdio>
#include <limits>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed: %s\n", #x); return 1; } } while (false)
int main(int argc, char **argv) {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QTemporaryDir tmp; CHECK(tmp.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    qunsetenv("CENTURION_UI");
    for (bool mode : {false,true}) for (bool compact : {false,true}) {
        CHECK(theme::saveUiMode(mode)); CHECK(theme::saveCompactDensity(compact));
        for (const auto &[id,name] : theme::themes()) {
            CHECK(theme::saveTheme(id)); theme::load(); theme::apply(app);
            QWidget root;
            auto *layout=new QVBoxLayout(&root);
            auto *box=new QGroupBox(name); auto *controls=new QVBoxLayout(box);
            auto *button=new QPushButton(QStringLiteral("Apply selection / Seçimi uygula")); controls->addWidget(button);
            auto *combo=new QComboBox; combo->addItems({QStringLiteral("Balanced Performance"),QStringLiteral("Custom")}); controls->addWidget(combo);
            auto *edit=new QLineEdit(QStringLiteral("4096 MiB")); controls->addWidget(edit); layout->addWidget(box);
            auto *chart=new LineChart; chart->setPoints({{0,5,QStringLiteral("A")},{1,40,QStringLiteral("B")},{2,8,QStringLiteral("C")}},QStringLiteral(" ms")); layout->addWidget(chart,1);
            for (const QSize size : {QSize(360,420),QSize(800,500)}) {
                root.resize(size); root.show(); app.processEvents();
                CHECK(button->width()>=button->minimumSizeHint().width());
                CHECK(combo->width()>=combo->minimumSizeHint().width());
                CHECK(chart->width()>0 && chart->height()>0);
                const QImage frame=root.grab().toImage(); CHECK(!frame.isNull());
                root.hide();
            }
        }
    }
    LineChart chart; QVector<LineChart::Point> samples;
    for (int i=0;i<100000;++i) samples.append({double(i),i==50000?100000.0:double(i%10),QString::number(i)});
    samples[10].y=std::numeric_limits<double>::quiet_NaN();
    chart.setPoints(samples,QStringLiteral("ms"));
    CHECK(chart.viewRange().second==99999);
    chart.setViewRange(200,400); CHECK(chart.viewRange().first==200 && chart.viewRange().second==400);
    auto shifted = samples.mid(20);
    chart.setPoints(shifted, QStringLiteral("ms"));
    CHECK(chart.viewRange().first == 181 && chart.viewRange().second == 381);
    chart.setPoints(samples, QStringLiteral("ms"));
    chart.setViewRange(-20,200000); CHECK(chart.viewRange().first==0 && chart.viewRange().second==99999);
    chart.resize(800,500); chart.show(); app.processEvents(); CHECK(!chart.grab().isNull());
    chart.setViewRange(999999,999999); CHECK(chart.viewRange().second-chart.viewRange().first==1);
    chart.resetView(); CHECK(chart.viewRange().second==99999);
    // A limit above the samples widens the axis and is drawn in its own colour, but is no sample.
    const auto count = [&chart](const QColor &color) { // near the colour: the line is antialiased
        const auto image = chart.grab().toImage();
        int n = 0;
        for (int y = 0; y < image.height(); ++y) for (int x = 0; x < image.width(); ++x) {
            const auto c = image.pixelColor(x, y);
            if (c.alpha() < 128) continue; // the light under the line: the dithered colour of an almost clear pixel says nothing
            n += std::abs(c.red() - color.red()) + std::abs(c.green() - color.green()) + std::abs(c.blue() - color.blue()) < 90;
        }
        return n;
    };
    const QVector<LineChart::Point> draw{{0,20,QStringLiteral("a")},{1,30,QStringLiteral("b")}};
    chart.setPoints(draw,QStringLiteral(" W")); CHECK(count(QColor(theme::WARN)) == 0);
    chart.setReferences({{{{0,115,{}},{0.5,115,{}},{1,80,{}},{9,900,{}}}, theme::WARN}});
    chart.setPoints(draw,QStringLiteral(" W")); CHECK(count(QColor(theme::WARN)) > 200 && chart.viewRange().second == 2);
    chart.setReferences({});
    chart.setPoints({{0,-std::numeric_limits<double>::max(),QStringLiteral("min")},{1,std::numeric_limits<double>::max(),QStringLiteral("max")}},QStringLiteral(" W"));
    CHECK(!chart.grab().isNull());
    chart.setPoints({{0,0,QStringLiteral("zero")},{1,std::numeric_limits<double>::denorm_min(),QStringLiteral("tiny")}},QStringLiteral(" W"));
    CHECK(!chart.grab().isNull());
    BarChart bar; bar.setBars({{QStringLiteral("negative"),-10,QStringLiteral("-10")},{QStringLiteral("positive"),5,QStringLiteral("5")},{QStringLiteral("missing"),std::numeric_limits<double>::quiet_NaN(),QStringLiteral("unknown")}});
    bar.resize(500,150); CHECK(!bar.grab().isNull());
    QVector<BarChart::Bar> many(100000, {QStringLiteral("sample"), 1.0, QStringLiteral("1")});
    bar.setBars(many); CHECK(bar.viewRange().first==0 && bar.viewRange().second==128);
    bar.setViewRange(100,200); CHECK(bar.viewRange().first==100 && bar.viewRange().second==200);
    bar.setViewRange(999999,999999); CHECK(bar.viewRange().first==99999 && bar.viewRange().second==100000);
    bar.setBars({}); CHECK(bar.viewRange().first==0 && bar.viewRange().second==0);
    bar.setBars({{QStringLiteral("a"), 1, {}}, {QStringLiteral("b"), 2, {}}, {QStringLiteral("c"), 3, {}}});
    bar.setViewRange(1, 3);
    bar.setBars({{QStringLiteral("b"), 4, {}}, {QStringLiteral("c"), 5, {}}, {QStringLiteral("d"), 6, {}}});
    CHECK(bar.viewRange().first == 0 && bar.viewRange().second == 2);

    QString csvPath = tmp.filePath(QStringLiteral("samples.csv"));
    // Answers the export's file dialog: once it is visible, and again until accept() has closed it. Past the
    // deadline the dialog is rejected and the export reported, instead of the test hanging on it.
    QTimer picker;
    QElapsedTimer pickerClock;
    QStringList unanswered;
    QObject::connect(&picker, &QTimer::timeout, &app, [&] {
        auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (pickerClock.elapsed() > 10000) {
            picker.stop();
            if (dialog) dialog->reject();
            unanswered << csvPath;
            return;
        }
        if (!dialog || !dialog->isVisible()) return;
        dialog->selectFile(csvPath);
        // Once the dialog is visible with the focus in its name field, selectFile() leaves that field as it is: with no
        // name in it, accept() keeps the dialog open.
        if (auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"))) name->setText(csvPath);
        static_cast<QDialog *>(dialog)->accept();
        if (!dialog->isVisible()) picker.stop();
    });
    QList<QStringList> csvRows(5000, {QStringLiteral("=text,\"quoted\""), QStringLiteral("-3.5")});
    pickerClock.start();
    picker.start(5);
    chartdata::exportRows(&bar, QStringLiteral("label,value"), csvRows, 1);
    if (!unanswered.isEmpty()) std::fprintf(stderr, "file dialog not answered for %s\n", qPrintable(unanswered.join(", ")));
    CHECK(unanswered.isEmpty());
    QFile csv(csvPath);
    CHECK(csv.open(QIODevice::ReadOnly));
    CHECK(csv.readLine() == "label,value\n");
    for (qsizetype i = 0; i < csvRows.size(); ++i)
        CHECK(csv.readLine() == "\"'=text,\"\"quoted\"\"\",-3.5\n");
    CHECK(csv.atEnd());

    Zone4Canvas zone;zone.resize(400,120);zone.show();app.processEvents();
    int chosen=-1;zone.editZone=[&](int i){chosen=i;};
    CHECK(zone.hitZone({50,60})==0 && zone.hitZone({350,60})==3);
    zone.selectZone(2);zone.zoomBy(2.);zone.resize(640,160);app.processEvents();
    CHECK(zone.selectedZone()==2 && !zone.grab().isNull());
    QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QCoreApplication::sendEvent(&zone,&enter);CHECK(chosen==2);
    QKeyEvent left(QEvent::KeyPress,Qt::Key_Left,Qt::NoModifier);QCoreApplication::sendEvent(&zone,&left);CHECK(zone.selectedZone()==1);
    zone.fit();CHECK(zone.hitZone({80,80})==0 && zone.hitZone({560,80})==3);
    DayBars days;days.setDays({{QStringLiteral("2026-01-01"),{}},{QStringLiteral("2026-01-02"),{{QStringLiteral("Xid"),1}}},{QStringLiteral("2026-01-03"),{}}});
    days.setViewRange(1,3);CHECK(days.viewRange().first==1 && days.viewRange().second==3);
    QString selected;
    int dayClicks = 0;
    QObject::connect(&days,&DayBars::dayClicked,&days,[&](const QString &d){selected=d; ++dayClicks;});
    QKeyEvent home(QEvent::KeyPress,Qt::Key_Home,Qt::NoModifier);QCoreApplication::sendEvent(&days,&home);CHECK(selected==QStringLiteral("2026-01-02"));
    QCoreApplication::sendEvent(&days, &home);
    CHECK(dayClicks == 1);
    QKeyEvent activate(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QCoreApplication::sendEvent(&days, &activate);
    CHECK(dayClicks == 2 && selected == QStringLiteral("2026-01-02"));
    days.setViewRange(100,100);CHECK(days.viewRange().first==2 && days.viewRange().second==3);
    days.setDays({{QStringLiteral("2026-01-02"),{}},{QStringLiteral("2026-01-03"),{}},{QStringLiteral("2026-01-04"),{}}});
    CHECK(days.viewRange().first==1 && days.viewRange().second==2);
    CHECK(days.accessibleDescription().contains(QStringLiteral("2026-01-03")));
    CHECK(!days.accessibleDescription().contains(QStringLiteral("2026-01-04")));
    QKeyEvent pageDown(QEvent::KeyPress, Qt::Key_PageDown, Qt::NoModifier);
    QCoreApplication::sendEvent(&days, &pageDown);
    CHECK(days.viewRange().first == 2 && days.viewRange().second == 3 && dayClicks == 2);
    days.setDays({});CHECK(days.viewRange().first==0 && days.viewRange().second==0);

    days.setDays({{QStringLiteral("2026-01-01"), {{QStringLiteral("AER"), 9}}},
                  {QStringLiteral("2026-01-02"), {}},
                  {QStringLiteral("2026-01-03"), {{QStringLiteral("Xid"), 2},
                                                {QStringLiteral("=kind"), 1}}}});
    days.setViewRange(1, 3);
    for (bool all : {false, true}) {
        csvPath = tmp.filePath(all ? QStringLiteral("days-all.csv") : QStringLiteral("days-visible.csv"));
        QTimer::singleShot(0, &days, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            const QString title = all ? QStringLiteral("Export all data") : QStringLiteral("Export visible data");
            for (auto *action : menu->actions()) {
                if (action->text() != title) continue;
                menu->setActiveAction(action);
                QKeyEvent choose(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QCoreApplication::sendEvent(menu, &choose);
                return;
            }
            menu->close();
        });
        pickerClock.start();
        picker.start(5);
        const QPoint anchor(1, 1);
        QContextMenuEvent menuEvent(QContextMenuEvent::Keyboard, anchor, days.mapToGlobal(anchor));
        QCoreApplication::sendEvent(&days, &menuEvent);
        picker.stop();
        if (!unanswered.isEmpty()) std::fprintf(stderr, "file dialog not answered for %s\n", qPrintable(unanswered.join(", ")));
        CHECK(unanswered.isEmpty());
        QFile log(csvPath);
        CHECK(log.open(QIODevice::ReadOnly));
        CHECK(log.readLine() == "date,event_kind,count\n");
        if (all) CHECK(log.readLine() == "\"'2026-01-01\",\"'AER\",9\n");
        CHECK(log.readLine() == "\"'2026-01-02\",\"'\",\n");
        CHECK(log.readLine() == "\"'2026-01-03\",\"'=kind\",1\n");
        CHECK(log.readLine() == "\"'2026-01-03\",\"'Xid\",2\n");
        CHECK(log.atEnd());
    }
    return 0;
}
