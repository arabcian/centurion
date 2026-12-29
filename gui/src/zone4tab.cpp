#include "zone4tab.h"
#include "glyphs.h"
#include "zone4canvas.h"
#include "lighting.h"
#include "lightingaccess.h"
#include "operationevents.h"
#include "theme.h"
#include <QColorDialog>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>

static QString storePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
           + QStringLiteral("/centurion/zone4.ini");
}

Zone4Tab::Zone4Tab(LightingAccess &access, QWidget *parent) : QWidget(parent), access_(access) {
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(8, 6, 8, 6);
    v->setSpacing(5);

    auto *box = new QGroupBox(tr("Keyboard Backlight (4 Zones)"));
    glyphs::title(box, "keyboard");
    auto *g = new QGridLayout(box);
    g->setContentsMargins(10, 6, 10, 8);
    g->setHorizontalSpacing(10);
    g->setVerticalSpacing(6);
    auto muted = [](const QString &t) {
        auto *l = new QLabel(t);
        l->setProperty("tone", "muted");
        return l;
    };
    int row = 0;

    effect_ = new QComboBox;
    effect_->addItem(tr("Static"), "static");
    effect_->addItem(tr("Breath"), "breath");
    effect_->addItem(tr("Wave"), "wave");
    effect_->addItem(tr("Smooth"), "smooth");
    effect_->setToolTip(tr("Static and Breath use the four zone colours below.\n"
                        "Wave and Smooth cycle through the keyboard's own colours."));
    g->addWidget(muted(tr("Effect")), row, 0);
    g->addWidget(effect_, row++, 1);

    brightness_ = new QComboBox;
    brightness_->addItem(tr("Low"), 1);
    brightness_->addItem(tr("High"), 2);
    g->addWidget(muted(tr("Brightness")), row, 0);
    g->addWidget(brightness_, row++, 1);

    speed_ = new QComboBox;
    speed_->addItem(tr("Slowest"), 1);
    speed_->addItem(tr("Slow"), 2);
    speed_->addItem(tr("Fast"), 3);
    speed_->addItem(tr("Fastest"), 4);
    speedLabel_ = muted(tr("Speed"));
    g->addWidget(speedLabel_, row, 0);
    g->addWidget(speed_, row++, 1);

    direction_ = new QComboBox;
    direction_->addItem(tr("Left to right"), false);
    direction_->addItem(tr("Right to left"), true);
    directionLabel_ = muted(tr("Direction"));
    g->addWidget(directionLabel_, row, 0);
    g->addWidget(direction_, row++, 1);

    zonesLabel_ = muted(tr("Zone colours"));
    zonesLayout_=new QGridLayout;
    zonesLayout_->setSpacing(6);
    for (int i = 0; i < 4; ++i) {
        zone_[i] = new QPushButton;
        zone_[i]->setMinimumSize(fontMetrics().horizontalAdvance(QStringLiteral("#FFFFFF"))+18,fontMetrics().height()+20);
        zone_[i]->setToolTip(tr("Zone %1 (left to right) — click to pick its colour.").arg(i + 1));
        connect(zone_[i], &QPushButton::clicked, this, [this, i] { editZone(i); });
        zonesLayout_->addWidget(zone_[i],i/2,i%2);
    }
    g->addWidget(zonesLabel_, row, 0);
    g->addLayout(zonesLayout_, row++, 1);
    canvasHost_=new QWidget;
    auto *canvasLayout=new QVBoxLayout(canvasHost_);
    canvasLayout->setContentsMargins(0,0,0,0);
    auto *controls=new QHBoxLayout;
    auto *out=new QPushButton(QStringLiteral("−")); auto *in=new QPushButton(QStringLiteral("+"));
    auto *fit=new QPushButton(tr("Fit keyboard"));
    controls->addStretch(1);controls->addWidget(out);controls->addWidget(in);controls->addWidget(fit);
    canvasLayout->addLayout(controls);
    canvas_=new Zone4Canvas; canvas_->editZone=[this](int i){editZone(i);};
    canvasLayout->addWidget(canvas_);
    connect(out,&QPushButton::clicked,canvas_,[this]{canvas_->zoomBy(1/1.2);});
    connect(in,&QPushButton::clicked,canvas_,[this]{canvas_->zoomBy(1.2);});
    connect(fit,&QPushButton::clicked,canvas_,&Zone4Canvas::fit);
    g->addWidget(canvasHost_,row++,1);
    g->setColumnStretch(1, 1);
    v->addWidget(box);

    auto *note = muted(tr("This keyboard cannot be read back: the values shown are the ones last applied from here. "
                       "Fn+Space on the keyboard still cycles the firmware's own presets."));
    note->setWordWrap(true);
    v->addWidget(note);

    auto *bh = new QHBoxLayout;
    status_ = new QLabel;
    status_->setWordWrap(true);
    off_ = new QPushButton(tr("Lights off"));
    apply_ = new QPushButton(tr("Apply"));
    apply_->setDefault(true);
    bh->addWidget(status_, 1);
    bh->addWidget(off_);
    bh->addWidget(apply_);
    v->addLayout(bh);
    v->addStretch(1);

    connect(effect_, &QComboBox::currentIndexChanged, this, [this] { syncEnabled(); });
    connect(apply_, &QPushButton::clicked, this, [this] { apply(false); });
    connect(off_, &QPushButton::clicked, this, [this] { apply(true); });
    connect(&access_, &LightingAccess::changed, this, &Zone4Tab::syncEnabled);

    load();
    applied_ = draft();
    for (int i = 0; i < 4; ++i) paintZone(i);
    syncEnabled();
    reflowZones();
}

void Zone4Tab::resizeEvent(QResizeEvent *event) { QWidget::resizeEvent(event); reflowZones(); }
void Zone4Tab::reflowZones() {
    if(!zonesLayout_ || !zone_[3]) return;
    const int available=width()-fontMetrics().horizontalAdvance(tr("Zone colours"))-60;
    const int cell=fontMetrics().horizontalAdvance(QStringLiteral("#FFFFFF"))+24;
    const int cols=available>=4*cell?4:2;
    if(cols==zoneColumns_) return;
    for(auto *button:zone_) zonesLayout_->removeWidget(button);
    for(int i=0;i<4;++i) { zonesLayout_->setColumnStretch(i,i<cols?1:0); zonesLayout_->addWidget(zone_[i],i/cols,i%cols); }
    zoneColumns_=cols;
}

void Zone4Tab::editZone(int i) {
    if(busy_ || !access_.granted() || i<0 || i>=4) return;
    canvas_->selectZone(i);
    const QColor c=QColorDialog::getColor(colors_[i],this,tr("Zone %1 colour").arg(i+1));
    if(c.isValid() && !busy_ && access_.granted()){colors_[i]=c;paintZone(i);}
}

void Zone4Tab::paintZone(int i) {
    if(canvas_)canvas_->setColors(colors_);
    const QColor &c = colors_[i];
    // Legible caption on any colour.
    const QColor fg = (c.red() * 299 + c.green() * 587 + c.blue() * 114) / 1000 > 140 ? QColor(Qt::black) : QColor(Qt::white);
    zone_[i]->setText(c.name(QColor::HexRgb).toUpper());
    theme::setLiveSheet(zone_[i], [c, fg] { return QStringLiteral("QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:6px; }")
                                .arg(c.name(QColor::HexRgb), fg.name(QColor::HexRgb), QLatin1String(theme::BG3)); });
}

void Zone4Tab::syncEnabled() {
    const QString e = effect_->currentData().toString();
    const bool colors = e == QLatin1String("static") || e == QLatin1String("breath");
    const bool speed = e != QLatin1String("static");
    const bool dir = e == QLatin1String("wave");
    speedLabel_->setVisible(speed);
    speed_->setVisible(speed);
    directionLabel_->setVisible(dir);
    direction_->setVisible(dir);
    zonesLabel_->setVisible(colors);
    const bool editable = !busy_ && access_.granted();
    for (QPushButton *b : zone_) {b->setVisible(colors);b->setEnabled(editable);}
    canvasHost_->setVisible(colors);canvasHost_->setEnabled(editable);
    for(auto *control:{effect_,brightness_,speed_,direction_})control->setEnabled(editable);
    apply_->setEnabled(editable);
    off_->setEnabled(editable);
}

void Zone4Tab::load() {
    QSettings st(storePath(), QSettings::IniFormat);
    auto pick = [](QComboBox *c, const QVariant &v) { if (const int i = c->findData(v); i >= 0) c->setCurrentIndex(i); };
    pick(effect_, st.value(QStringLiteral("zone4/effect"), QStringLiteral("static")).toString());
    pick(brightness_, st.value(QStringLiteral("zone4/brightness"), 2).toInt());
    pick(speed_, st.value(QStringLiteral("zone4/speed"), 2).toInt());
    pick(direction_, st.value(QStringLiteral("zone4/right_to_left"), false).toBool());
    for (int i = 0; i < 4; ++i) {
        const QColor c(st.value(QStringLiteral("zone4/color%1").arg(i), QStringLiteral("#ffffff")).toString());
        if (c.isValid()) colors_[i] = c;
    }
}

bool Zone4Tab::save() const {
    QDir().mkpath(QFileInfo(storePath()).absolutePath());
    QSettings st(storePath(), QSettings::IniFormat);
    st.setValue(QStringLiteral("zone4/effect"), effect_->currentData().toString());
    st.setValue(QStringLiteral("zone4/brightness"), brightness_->currentData().toInt());
    st.setValue(QStringLiteral("zone4/speed"), speed_->currentData().toInt());
    st.setValue(QStringLiteral("zone4/right_to_left"), direction_->currentData().toBool());
    for (int i = 0; i < 4; ++i) st.setValue(QStringLiteral("zone4/color%1").arg(i), colors_[i].name(QColor::HexRgb));
    st.sync();
    return st.status() == QSettings::NoError;
}

QJsonObject Zone4Tab::draft() const {
    QJsonArray cols;
    for (const QColor &c : colors_) cols.append(c.name(QColor::HexRgb).mid(1));
    return {{"effect", effect_->currentData().toString()},
            {"brightness", brightness_->currentData().toInt()},
            {"speed", speed_->currentData().toInt()},
            {"right_to_left", direction_->currentData().toBool()},
            {"colors", cols}};
}

void Zone4Tab::setBusy(bool busy) {
    busy_ = busy;
    syncEnabled();
    operations::notifyChanged();
}

void Zone4Tab::apply(bool off) {
    if (busy_ || !access_.granted()) return;
    const QJsonObject sent = draft();
    QJsonObject req = off ? QJsonObject{{"effect", "off"}} : sent;
    req["op"] = "z4_set";
    setBusy(true);
    status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::MUTED, tr("Applying…")));
    lighting::run(req, this, [this, off, sent](const privileged::Result &r) {
        if (r.ok() && !off) applied_ = sent;
        setBusy(false);
        if (!r.ok()) {
            status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::DANGER, r.message().toHtmlEscaped()));
            return;
        }
        if (!off && !save()) {
            status_->setText(QStringLiteral("<span style='color:%1'>%2</span>")
                                 .arg(theme::WARN, tr("Sent to controller, but the settings could not be saved; the next start shows the old ones.")));
            return;
        }
        status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::OK, off ? tr("Lights off") : tr("Sent to controller; readback unavailable")));
    }, &access_);
}
