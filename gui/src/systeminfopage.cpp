#include "systeminfopage.h"
#include "onscreen.h"
#include "refreshrate.h"

#include "deviceinfodialog.h"
#include "glyphs.h"
#include "pagerefresh.h"
#include "pageparts.h"
#include "privileged.h"
#include "telemetryservice.h"
#include "theme.h"
#include "toolcatalog.h"

#include <QApplication>
#include <QClipboard>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

constexpr int CARD_WIDTH = 400;     // least width of a card before the page drops a column
constexpr int LABEL_WIDTH = 118;    // the names of all cards share one column

struct Look { const char *glyph; QStringList targets; };

/// A card's picture and the pages that have more, best first. A target this system lacks is skipped.
Look lookOf(const QString &key) {
    static const QHash<QString, Look> LOOKS{
        {QStringLiteral("computer"), {"shield", {QStringLiteral("tool:DMI")}}},
        {QStringLiteral("system"), {"terminal", {QStringLiteral("tool:Kernel")}}},
        {QStringLiteral("cpu"), {"cores", {QStringLiteral("tool:CPU")}}},
        {QStringLiteral("memory"), {"memory", {QStringLiteral("tool:Memory")}}},
        {QStringLiteral("graphics"), {"card", {QStringLiteral("page:dgpu"), QStringLiteral("tool:Graphics")}}},
        {QStringLiteral("displays"), {"display", {QStringLiteral("tool:EDID / VRR")}}},
        {QStringLiteral("drives"), {"disk", {QStringLiteral("page:smart"), QStringLiteral("tool:Storage")}}},
        {QStringLiteral("network"), {"wifi", {QStringLiteral("tool:Wi-Fi / Bluetooth Firmware Doctor")}}},
        {QStringLiteral("battery"), {"battery", {QStringLiteral("page:battery")}}}};
    return LOOKS.value(key, {"table", {}});
}

}  // namespace

SystemInfoPage::SystemInfoPage(std::function<QString(const QString &)> targetLabel, QWidget *parent)
    : QWidget(parent), targetLabel_(std::move(targetLabel)) {
    using namespace pageparts;
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(theme::GAP_S, theme::GAP_S, theme::GAP_S, theme::GAP_S);
    root->setSpacing(theme::GAP_S);

    filter_ = new QLineEdit;
    filter_->setObjectName(QStringLiteral("systemInfoFilter"));
    filter_->setPlaceholderText(tr("Find a value: BIOS, driver, SSD, resolution…"));
    filter_->setClearButtonEnabled(true);
    filter_->setProperty("pill", true);
    filter_->setMinimumWidth(420);
    connect(filter_, &QLineEdit::textChanged, this, &SystemInfoPage::applyFilter);
    root->addWidget((new ActionBar(nullptr, filter_, nullptr))->bare());

    auto *tiles = new ReadingTiles;
    const auto reading = [&](const QString &key, const QString &caption, const char *glyph) {
        live_.insert(key, tiles->add(caption, new dials::GlyphTile(QString::fromLatin1(glyph), 34)));
    };
    reading(QStringLiteral("cpu"), tr("CPU temperature"), "temp");
    reading(QStringLiteral("power"), tr("CPU power"), "boost");
    reading(QStringLiteral("fans"), tr("Fans"), "fan");
    reading(QStringLiteral("drive"), tr("Warmest drive"), "disk");
    root->addWidget(tiles);

    board_ = new QWidget;
    board_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    grid_ = new QGridLayout(board_);
    grid_->setContentsMargins(0, 0, 0, 0);
    grid_->setSpacing(theme::GAP_S);
    board_->installEventFilter(this);
    empty_ = new QLabel(tr("Reading…"));
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setWordWrap(true);
    empty_->setProperty("tone", "muted");
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->addWidget(empty_);
    column->addWidget(board_);
    column->addStretch(1);
    scroll_ = even(new QScrollArea);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll_->setWidget(page);
    scroll_->viewport()->installEventFilter(this);
    root->addWidget(scroll_, 1);

    copy_ = primary(new QPushButton(tr("Copy All")));
    copy_->setToolTip(tr("Copies every section as text, for a support request. Network addresses and personal mount paths are left out."));
    copy_->setEnabled(false);
    connect(copy_, &QPushButton::clicked, this, &SystemInfoPage::copy);
    copied_ = new QTimer(this);
    copied_->setSingleShot(true);
    connect(copied_, &QTimer::timeout, this, [this] { copy_->setText(tr("Copy All")); });
    auto *firmware = new QPushButton(tr("Firmware Report…"));
    glyphs::button(firmware, "chip");
    firmware->setToolTip(tr("What this computer's firmware offers: model generation, Lenovo interfaces and capabilities."));
    connect(firmware, &QPushButton::clicked, this, [this] {
        auto *dialog = new DeviceInfoDialog(privileged::helperPath(QStringLiteral("legion-profile-helper")), this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    auto *again = new QPushButton(tr("Refresh"));
    glyphs::button(again, "sync");
    connect(again, &QPushButton::clicked, this, &SystemInfoPage::refresh);
    root->addWidget(new ActionBar(nullptr, new Keys(firmware, copy_, again), nullptr));

    liveTimer_ = new QTimer(this);
    refreshrate::follow(liveTimer_, refreshrate::Group::Home, refreshrate::HOME_MS);
    connect(liveTimer_, &QTimer::timeout, this, [this] {
        if (!isVisible()) liveTimer_->stop();
        else if (!pause_->skip()) updateLive();
    });
    pause_ = new onscreen::PollPause(this, [this] { liveTimer_->stop(); }, [this] { if (isVisible()) { updateLive(); liveTimer_->start(); } });
    visit_ = new PageRefresh(this, this, [this] {
        refresh();
        updateLive();
        liveTimer_->start();
    });
}

systeminfo::Section SystemInfoPage::displays() {
    systeminfo::Section section{QStringLiteral("displays"), tr("Displays"), {}};
    for (const QScreen *screen : QGuiApplication::screens()) {
        const QSize pixels = (QSizeF(screen->size()) * screen->devicePixelRatio()).toSize();
        const bool builtIn = screen->name().startsWith(QLatin1String("eDP")) || screen->name().startsWith(QLatin1String("LVDS"));
        QStringList facts;
        const QString model = QStringList{screen->manufacturer(), screen->model()}.join(QLatin1Char(' ')).simplified();
        if (!model.isEmpty()) facts << model;
        facts << QStringLiteral("%1 × %2").arg(pixels.width()).arg(pixels.height()) << tr("%1 Hz").arg(qRound(screen->refreshRate()));
        const QSizeF mm = screen->physicalSize();
        if (const double inches = std::hypot(mm.width(), mm.height()) / 25.4; inches > 5) facts << tr("%1 in").arg(QLocale().toString(inches, 'f', 1));
        if (const double scale = screen->devicePixelRatio(); scale > 1.001) facts << tr("scale %1%").arg(qRound(scale * 100));
        section.rows.append({builtIn ? tr("Built-in") : screen->name(), facts.join(QStringLiteral(" · "))});
    }
    return section;
}

void SystemInfoPage::refresh() {
    if (reading_) return;
    reading_ = true;
    const QPointer<SystemInfoPage> self(this);
    QThreadPool::globalInstance()->start([self] {
        auto sections = systeminfo::collect();
        QMetaObject::invokeMethod(qApp, [self, sections = std::move(sections)]() mutable {
            if (!self) return;
            self->reading_ = false;
            const auto graphics = std::find_if(sections.begin(), sections.end(), [](const auto &s) { return s.key == QLatin1String("graphics"); });
            if (auto screens = displays(); !screens.rows.isEmpty())
                sections.insert(graphics == sections.end() ? graphics : graphics + 1, screens);
            self->present(sections);
        });
    });
}

QFrame *SystemInfoPage::makeCard(const systeminfo::Section &section, Card *card) {
    const Look look = lookOf(section.key);
    auto *frame = new QFrame;
    frame->setObjectName(QStringLiteral("healthCard"));
    frame->setProperty("section", section.key);
    if (!theme::experimentalEnabled())
        theme::setLiveSheet(frame, [] {
            return QStringLiteral("QFrame#healthCard{background:%1;border:1px solid %2;border-radius:9px}"
                                  "QFrame#healthCard QLabel{border:none;background:transparent}").arg(theme::BG2, theme::BORDER);
        });
    auto *column = new QVBoxLayout(frame);
    column->setContentsMargins(14, 10, 14, 10);
    column->setSpacing(0);
    auto *head = new QHBoxLayout;
    head->setSpacing(theme::GAP_S);
    head->addWidget(new dials::GlyphTile(QString::fromLatin1(look.glyph), 30));
    auto *title = new QLabel(section.title);
    title->setProperty("role", "cardTitle");
    head->addWidget(title, 1);
    for (const QString &target : look.targets) {
        const QString label = targetLabel_ ? targetLabel_(target) : QString();
        if (label.isEmpty()) continue;
        auto *more = new QPushButton(tr("Details"));
        more->setObjectName(QStringLiteral("systemInfoMore"));
        more->setAccessibleName(tr("Open %1").arg(label));
        const auto notes = target.startsWith(QLatin1String("tool:")) ? toolcatalog::badges(toolcatalog::tool(target.mid(5)).flags) : QStringList();
        more->setToolTip(more->accessibleName() + (notes.isEmpty() ? QString() : QLatin1Char('\n') + notes.join(QStringLiteral(" · "))));
        connect(more, &QPushButton::clicked, this, [this, target] { Q_EMIT openTarget(target); });
        head->addWidget(more);
        break;
    }
    column->addLayout(head);
    column->addSpacing(theme::GAP_XS);
    for (const auto &row : section.rows) {
        auto *line = new QFrame;
        line->setObjectName(QStringLiteral("healthFact"));
        auto *cells = new QHBoxLayout(line);
        cells->setContentsMargins(0, 4, 0, 4);
        cells->setSpacing(theme::GAP_S);
        auto *name = new QLabel(row.label);
        name->setTextFormat(Qt::PlainText);
        name->setWordWrap(true);
        name->setFixedWidth(LABEL_WIDTH);
        name->setProperty("tone", "dim");
        auto *value = new QLabel(row.value);
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(true);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        if (row.warn) value->setProperty("tone", "warn");
        cells->addWidget(name, 0, Qt::AlignTop);
        cells->addWidget(value, 1, Qt::AlignTop);
        column->addWidget(line);
        card->lines << line;
        card->values << value;
    }
    column->addStretch(1);
    card->frame = frame;
    return frame;
}

void SystemInfoPage::present(const QList<systeminfo::Section> &sections) {
    // The same facts with new values keep their cards: a selection, the scroll position and the filter stay.
    const auto sameShape = [](const systeminfo::Section &a, const systeminfo::Section &b) {
        return a.key == b.key && a.rows.size() == b.rows.size()
            && std::equal(a.rows.begin(), a.rows.end(), b.rows.begin(), [](const auto &x, const auto &y) { return x.label == y.label && x.warn == y.warn; });
    };
    const bool keep = sections.size() == sections_.size() && !sections_.isEmpty()
                      && std::equal(sections.begin(), sections.end(), sections_.begin(), sameShape);
    sections_ = sections;
    if (keep) {
        for (const auto &section : sections_) {
            const Card &card = cards_[section.key];
            for (qsizetype i = 0; i < section.rows.size(); ++i)
                if (card.values.at(i)->text() != section.rows.at(i).value) card.values.at(i)->setText(section.rows.at(i).value);
        }
    } else {
        for (const Card &card : std::as_const(cards_)) { card.frame->hide(); card.frame->deleteLater(); }
        cards_.clear();
        for (const auto &section : sections_) {
            Card card;
            makeCard(section, &card);
            card.frame->setParent(board_);
            cards_.insert(section.key, card);
        }
    }
    copy_->setEnabled(!sections_.isEmpty());
    applyFilter();
}

void SystemInfoPage::applyFilter() {
    const QString query = filter_->text();
    bool any = false;
    for (const auto &section : std::as_const(sections_)) {
        const Card card = cards_.value(section.key);
        const bool whole = toolcatalog::matches(query, section.title, {});
        bool some = whole;
        for (qsizetype i = 0; i < section.rows.size(); ++i) {
            const auto &row = section.rows.at(i);
            const bool match = whole || toolcatalog::matches(query, section.title + QLatin1Char('|') + row.label, {row.value});
            card.lines.at(i)->setVisible(match);
            some |= match;
        }
        card.frame->setProperty("match", some);
        any |= some;
    }
    empty_->setText(sections_.isEmpty() ? tr("Reading…") : tr("Nothing here matches the search. Try fewer words."));
    empty_->setVisible(!any);
    columns_ = 0;
    arrange();
}

void SystemInfoPage::arrange() {
    // Full rows where the cards allow it: eight stand 4 + 4 or in pairs, not 3 + 3 + 2.
    const int gap = grid_->horizontalSpacing();
    const int room = std::clamp((scroll_->viewport()->width() + gap) / (CARD_WIDTH + gap), 1, 4);
    const int cards = int(std::count_if(sections_.cbegin(), sections_.cend(), [this](const auto &s) { return cards_.value(s.key).frame->property("match").toBool(); }));
    int columns = std::clamp(cards, 1, room);
    while (columns > 2 && cards % columns) --columns;
    if (columns == 2 && cards % 2) columns = std::min(room, 3);
    if (columns == columns_) return;
    columns_ = columns;
    for (int c = 0; c < 4; ++c) grid_->setColumnStretch(c, c < columns ? 1 : 0);
    int at = 0;
    for (const auto &section : std::as_const(sections_)) {
        QFrame *frame = cards_.value(section.key).frame;
        grid_->removeWidget(frame);
        const bool shown = frame->property("match").toBool();
        if (shown) {
            const bool alone = at == cards - 1 && at % columns == 0;
            grid_->addWidget(frame, at / columns, at % columns, 1, alone ? columns : 1);
            ++at;
        }
        frame->setVisible(shown);
    }
}

bool SystemInfoPage::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Resize && watched == scroll_->viewport()) arrange();
    if (watched == board_ && columns_ > 0 &&
        (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest || event->type() == QEvent::Show)) {
        // Measure the contents, independent of the previous row minimum, so wrapped facts can shrink again.
        const int gap = grid_->horizontalSpacing();
        const int width = std::max(1, (board_->width() + gap) / columns_ - gap);
        int tallest = 0;
        for (int i = 0; i < grid_->count(); ++i) {
            auto *item = grid_->itemAt(i);
            const bool alone = i == grid_->count() - 1 && i % columns_ == 0;
            const int height = item->heightForWidth(alone ? board_->width() : width);
            tallest = std::max(tallest, height < 0 ? item->sizeHint().height() : height);
        }
        // QGridLayout retains unused rows after filtering or changing column count.
        const int rows = (grid_->count() + columns_ - 1) / columns_;
        for (int row = 0; row < grid_->rowCount(); ++row) {
            const int height = row < rows ? tallest : 0;
            if (grid_->rowMinimumHeight(row) != height) grid_->setRowMinimumHeight(row, height);
        }
    }
    return QWidget::eventFilter(watched, event);
}

void SystemInfoPage::updateLive() {
    using M = sysinfo::PresentationMetric;
    TelemetryService::instance().request({M::CpuTemp, M::PackagePower, M::Fans, M::Storage}, this, [this](TelemetryService::Results results) {
        const auto put = [this](const QString &key, const QString &text, const QString &all) {
            QLabel *label = live_.value(key);
            label->setText(text.isEmpty() ? QStringLiteral("—") : text);
            label->setToolTip(all);
        };
        const auto numbers = [&](M metric, const QString &from, const QString &to) {
            QList<double> out;
            const auto r = results.value(int(metric));
            if (!r.fresh()) return out;
            for (auto it = r.values.cbegin(); it != r.values.cend(); ++it)
                if (it.key().startsWith(from) && it.key().endsWith(to)) out << it.value();
            return out;
        };
        const auto full = [&](M metric) { return results.value(int(metric)).text.value_or(QString()); };
        const auto cpu = results.value(int(M::CpuTemp)).freshCpuTempC();
        put(QStringLiteral("cpu"), cpu ? tr("%1 °C").arg(qRound(*cpu)) : QString(), full(M::CpuTemp));
        const auto power = results.value(int(M::PackagePower));
        put(QStringLiteral("power"), power.fresh() && power.packageWatts ? tr("%1 W").arg(QLocale().toString(*power.packageWatts, 'f', 1)) : QString(), full(M::PackagePower));
        const auto fans = numbers(M::Fans, QStringLiteral("fan"), QStringLiteral("_rpm"));
        QStringList speeds;
        for (const double rpm : fans) speeds << QString::number(qRound(rpm));
        const bool still = std::all_of(fans.begin(), fans.end(), [](double rpm) { return rpm <= 0; });
        put(QStringLiteral("fans"), fans.isEmpty() ? QString() : still ? tr("Stopped") : tr("%1 RPM").arg(speeds.join(QStringLiteral(" · "))), full(M::Fans));
        const auto disks = numbers(M::Storage, {}, QStringLiteral("_temp_c"));
        put(QStringLiteral("drive"), disks.isEmpty() ? QString() : tr("%1 °C").arg(qRound(*std::max_element(disks.begin(), disks.end()))), full(M::Storage));
    });
}

void SystemInfoPage::copy() {
    QApplication::clipboard()->setText(systeminfo::toText(sections_));
    copy_->setText(tr("Copied"));
    copied_->start(1800);
}
