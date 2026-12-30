#include "operationevents.h"
#include "consolelog.h"
#include "unlock.h"
#include "navigationtargets.h"
#include "hometab.h"
#include "refreshrate.h"
#include "onscreen.h"
#include "smartwatch.h"
#include "livetiles.h"

#include <limits>
#include "workspacefields.h"
#include <memory>
#include "bootlogodialog.h"
#include "deviceinfodialog.h"
#include "i18n.h"
#include "fancurvedialog.h"
#include "helperstream.h"
#include "lighting.h"
#include "memorydialog.h"
#include "sceneicons.h"
#include "scenes.h"
#include "prewrite.h"
#include "pageparts.h"
#include "privileged.h"
#include "sysinfo.h"
#include "telemetryservice.h"
#include "theme.h"
#include "themepicker.h"
#include "experimentalui.h"
#include "homeparts.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QThreadPool>
#include <QGridLayout>
#include <QAbstractItemView>
#include <QCheckBox>
#include <QFileInfo>
#include <QComboBox>
#include <QDir>
#include <QStyle>
#include <QGroupBox>
#include <QIntValidator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QListWidget>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QFrame>
#include <QMessageBox>
#include <QMenu>
#include <QAction>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QDialog>
#include <QFileDialog>
#include <QSaveFile>
#include <QJsonArray>
#include <QTableWidget>
#include <QStyledItemDelegate>
#include <QHeaderView>
#include <cmath>
#include <QWidgetAction>
#include <QProcess>
#include <QScrollArea>
#include <QResizeEvent>
#include <QSettings>
#include <QDoubleSpinBox>
#include <QLocale>
#include <QDBusConnection>
#include <QCompleter>
#include <QFormLayout>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextDocumentFragment>
#include <functional>
#include <QTabWidget>
#include <QRegularExpression>
#include <QPushButton>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QProgressBar>
#include <QStandardPaths>
#include <QTimer>
#include <QHideEvent>
#include <QShowEvent>
#include <QVBoxLayout>

namespace {

class PaletteColorDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const QString hex = index.siblingAtColumn(1).data().toString().trimmed();
        if (!(option.state & QStyle::State_Selected) || !theme::validPaletteColor(hex)) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        // The application stylesheet sets one selection color for every other table.
        // Paint the selected palette row here so it shows the exact draft RGB value.
        const QColor color(hex);
        painter->save();
        painter->setClipRect(option.rect, Qt::IntersectClip);
        painter->fillRect(option.rect, color);
        painter->setPen(theme::contrastingTextColor(color));
        painter->setFont(option.font);
        const QStyle *style = option.widget ? option.widget->style() : QApplication::style();
        const int margin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &option, option.widget) + 2;
        const QRect textArea = option.rect.adjusted(margin, 0, -margin, 0);
        const QString text = option.fontMetrics.elidedText(index.data().toString(), option.textElideMode, textArea.width());
        painter->drawText(textArea, Qt::AlignVCenter | Qt::AlignLeading | Qt::TextSingleLine, text);
        if (option.state & QStyle::State_HasFocus) {
            painter->setPen(QPen(painter->pen().color(), 1, Qt::DotLine));
            painter->drawRect(option.rect.adjusted(1, 1, -2, -2));
        }
        painter->restore();
    }

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.column() != 1) return;
        const QString hex = index.data().toString().trimmed();
        if (!theme::validPaletteColor(hex)) return;

        const int size = qMax(1, option->fontMetrics.height() - 4);
        QPixmap swatch(size, size);
        swatch.fill(QColor(hex));
        {
            QPainter border(&swatch);
            border.setPen(option->palette.color(QPalette::Mid));
            border.drawRect(swatch.rect().adjusted(0, 0, -1, -1));
        }
        option->icon = QIcon(swatch);
        option->decorationSize = swatch.size();
        option->features |= QStyleOptionViewItem::HasDecoration;
    }
};
// This single-line notice gets the space left between Turbo and the actions.
// Its text must never participate in the dashboard's two-column breakpoint.
class FanModeLabel final : public QLabel {
public:
    FanModeLabel() {
        setTextFormat(Qt::RichText);
        setWordWrap(false);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        if (contentsRect().width() >= sizeHint().width()) {
            QLabel::paintEvent(event);
            return;
        }
        QPainter painter(this);
        painter.setPen(QColor(theme::WARN));
        // Keep just the mode title if the explanation would be cut short.
        const auto title = accessibleName().section(QStringLiteral(" — "), 0, 0);
        auto bold = font();
        bold.setBold(true);
        painter.setFont(bold);
        if (painter.fontMetrics().horizontalAdvance(title) <= contentsRect().width())
            painter.drawText(contentsRect(), Qt::AlignLeading | Qt::AlignVCenter | Qt::TextSingleLine, title);
    }
};

// The colour theme chooser. Its previews (one picture per theme) are drawn when it is first pointed at or
// focused, not at every start; only the current theme has its own from the beginning.
class ThemeBox final : public QComboBox {
protected:
    bool event(QEvent *event) override {
        if (!drawn_ && (event->type() == QEvent::Enter || event->type() == QEvent::FocusIn)) {
            drawn_ = true;
            for (int i = 0; i < count(); ++i) setItemIcon(i, theme::themePreviewIcon(itemData(i).toString()));
        }
        return QComboBox::event(event);
    }

private:
    bool drawn_ = false;
};

// Device | Hardware & Firmware: as tall as the taller page whichever is shown, so changing tabs moves nothing on Home.
class DetailTabs final : public QTabWidget {
public:
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override {
        int need = 0;
        for (int i = 0; i < count(); ++i) {
            if (!isTabVisible(i)) continue;
            const QWidget *page = widget(i);
            need = std::max(need, page->hasHeightForWidth() ? page->heightForWidth(width) : page->sizeHint().height());
        }
        const auto *stack = findChild<QStackedWidget *>(QString(), Qt::FindDirectChildrenOnly);
        return need + QTabWidget::minimumSizeHint().height() - stack->minimumSizeHint().height();
    }

protected:
    void showEvent(QShowEvent *event) override {
        QTabWidget::showEvent(event);
        balance();
    }
    // Equal corners keep the tabs in the exact middle of the page.
    void balance() {
        auto *left = static_cast<pageparts::Wing *>(cornerWidget(Qt::TopLeftCorner)), *right = static_cast<pageparts::Wing *>(cornerWidget(Qt::TopRightCorner));
        if (!left || !right) return;
        // All the room beside the tabs, for the messages in the left one.
        const int side = std::max({left->need(), right->need(), (width() - tabBar()->sizeHint().width()) / 2 - theme::GAP_S});
        for (auto *w : {left, right}) w->hold(side);
    }
    void resizeEvent(QResizeEvent *event) override {
        QTabWidget::resizeEvent(event);
        balance();
        // The hidden page takes the columns it will have when shown.
        for (int i = 0; i < count(); ++i) {
            QWidget *page = widget(i);
            if (page->isVisible() || !page->layout() || !page->layout()->count()) continue;
            const QMargins edge = page->contentsMargins(), inner = page->layout()->contentsMargins();
            static_cast<experimentalui::ColumnBox *>(page->layout()->itemAt(0)->widget())
                ->fit(currentWidget()->width() - edge.left() - edge.right() - inner.left() - inner.right());
        }
    }
};

class DashboardScroll final : public QScrollArea {
public:
    std::function<void(int)> reflow;
protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        // Firmware controls can appear after the first layout, without a resize.
        if (watched == widget() && event->type() == QEvent::LayoutRequest && reflow)
            reflow(viewport()->width());
        return QScrollArea::eventFilter(watched, event);
    }
    void resizeEvent(QResizeEvent *event) override {
        QScrollArea::resizeEvent(event);
        if (reflow) reflow(viewport()->width());
    }
};
}

static constexpr int BATTERY_DISPLAY_GRACE_MS = 10000;
// Fan guard (see noteFanTarget): temperature at which manual fan targets are dropped, and how often it is checked.
static constexpr double FAN_GUARD_C = 90.0;
static constexpr int FAN_GUARD_POLL_MS = 3000;
static constexpr int FAN_GUARD_BLIND_POLLS = 5;  // this many checks in a row without any temperature count as too hot
// The Home tab never asks the NVIDIA driver anything (no nvidia-smi, no NVML):
// every query powers the dGPU up or resets its idle timer, so a page that
// polls keeps the GPU out of D3cold. The GPU row is built from the PCI
// runtime-PM state (sysfs) and the EC's temperature sensor only; clock, power
// and utilisation live in the NVIDIA tab, which the user opens on purpose.

/// Helpers run without a password prompt.
static bool silentAccess() {
#ifdef CENTURION_HOME_TEST
    extern std::optional<bool> testSilentAccess;
    if (testSilentAccess) return *testSilentAccess;
#endif
    return smart::silentHelperAccess();
}

/// Monotonic milliseconds (QDeadlineTimer-free, works on Qt 6.4).
static qint64 monoMs() {
#ifdef CENTURION_HOME_TEST
    return sysinfo::presentationClock().count();
#endif
    static QElapsedTimer t;
    if (!t.isValid()) t.start();
    return t.elapsed();
}

/// NVIDIA display-class PCI function (sysfs dir), or empty.
static QString nvidiaPciDir() {
#ifdef CENTURION_HOME_TEST
    extern std::optional<QString> testNvidiaPci;
    if (testNvidiaPci) return *testNvidiaPci;
#endif
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name)) {
        const QString p = d.filePath(e);
        if (pp::readText(p + "/vendor").value_or(QString()) == QLatin1String("0x10de")
            && pp::readText(p + "/class").value_or(QString()).startsWith(QLatin1String("0x03")))
            return p;
    }
    return {};
}

/// GPU model from the driver's procfs node — reading it does not touch the
/// hardware (nvidia-smi would power the dGPU up just to print a name).
static std::optional<QString> nvidiaProcModel() {
    const QDir d(QStringLiteral("/proc/driver/nvidia/gpus"));
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        QFile f(d.filePath(e) + QStringLiteral("/information"));
        if (!f.open(QIODevice::ReadOnly)) continue;
        for (const QByteArray &line : f.read(16 * 1024).split('\n'))
            if (line.startsWith("Model:"))
                if (const QString m = QString::fromUtf8(line.mid(6)).trimmed(); !m.isEmpty()) return m;
    }
    return std::nullopt;
}

// Source texts, translated on use (QT_TRANSLATE_NOOP: the table is built before any translator exists).
static const QHash<QString, const char *> LABELS{
    {"low-power", QT_TRANSLATE_NOOP("HomeTab", "Power Saver")}, {"quiet", QT_TRANSLATE_NOOP("HomeTab", "Quiet")},
    {"cool", QT_TRANSLATE_NOOP("HomeTab", "Cool")}, {"balanced", QT_TRANSLATE_NOOP("HomeTab", "Balanced")},
    {"balanced-performance", QT_TRANSLATE_NOOP("HomeTab", "Balanced Performance")},
    {"performance", QT_TRANSLATE_NOOP("HomeTab", "Performance")},
    {"max-power", QT_TRANSLATE_NOOP("HomeTab", "Extreme")}, {"custom", QT_TRANSLATE_NOOP("HomeTab", "Custom")}};

static const QHash<QString, const char *> DESCRIPTIONS{
    {"low-power", QT_TRANSLATE_NOOP("HomeTab", "Lowest power draw, longest battery life.")},
    {"quiet", QT_TRANSLATE_NOOP("HomeTab", "Keeps fan noise as low as possible.")},
    {"cool", QT_TRANSLATE_NOOP("HomeTab", "Prioritises low surface and internal temperatures.")},
    {"balanced", QT_TRANSLATE_NOOP("HomeTab", "Balanced mix of power, noise and performance.")},
    {"balanced-performance", QT_TRANSLATE_NOOP("HomeTab", "Leans towards performance.")},
    {"performance", QT_TRANSLATE_NOOP("HomeTab", "Maximum performance; fans run louder.")},
    {"max-power", QT_TRANSLATE_NOOP("HomeTab", "Unrestricted BIOS limits, mains power only.")},
    {"custom", QT_TRANSLATE_NOOP("HomeTab", "Hands the PPT and fan limits to you. Required by the Firmware Attributes tab.")}};

/// The description of a profile in the interface language; `fallback` for one that has none.
static QString profileDescription(const QString &p, const QString &fallback = QString()) {
    if (p == QLatin1String("performance") && pp::meaning(p) != p)
        return HomeTab::tr("Highest BIOS limits, only with the full-power adapter. This kernel calls it \"performance\".");
    const auto it = DESCRIPTIONS.find(pp::meaning(p));
    return it == DESCRIPTIONS.end() ? fallback : QCoreApplication::translate("HomeTab", *it);
}

QString HomeTab::profileLabel(const QString &p, bool translated) {
    if (auto it = LABELS.find(pp::meaning(p)); it != LABELS.end()) return translated ? tr(*it) : QString::fromLatin1(*it);
    QString t = p;
    t.replace('-', ' ');
    if (!t.isEmpty()) t[0] = t[0].toUpper();
    return t;
}

QString HomeTab::helperPath() { return privileged::helperPath(QStringLiteral("legion-profile-helper")); }

void HomeTab::setHealthLevel(int level) {
    if (!healthBadge_) return;
    healthBadge_->setVisible(level >= 0 && !theme::experimentalEnabled());  // there the top bar shows it
    if (level < 0) return;
    const char *color = level >= 2 ? theme::DANGER : level == 1 ? theme::WARN : theme::OK;
    healthBadge_->setText(level >= 2 ? tr("Health: problem found") : level == 1 ? tr("Health: needs a look") : tr("Health: all clear"));
    healthBadge_->setProperty("healthLevel", level);
    theme::setSheet(healthBadge_, QStringLiteral("color:%1").arg(QString::fromLatin1(color)));
    healthBadge_->setToolTip(tr("Health → Overview"));
}

static QLabel *muted(const QString &text, QWidget *parent = nullptr) {
    auto *l = new QLabel(text, parent);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}

static QPushButton *profileButton(const QString &label, const QString &profile) {
    if (theme::experimentalEnabled()) return new homeparts::GemButton(label, pp::meaning(profile));
    auto *b = new QPushButton(label);
    b->setCheckable(true);
    b->setCursor(Qt::PointingHandCursor);
    b->setIcon(sceneicons::powerIcon(pp::meaning(profile)));  // as in the tray menu and the notifications
    b->setIconSize(QSize(22, 22));
    // Rows grow a little into the card's height instead of leaving it empty.
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    b->setMinimumHeight(28);
    b->setMaximumHeight(38);
    // The active key is bold, which its size hint does not know: without the room its last letter is cut.
    const auto reserveBold = [b] {
        b->ensurePolished();
        QFont bold = b->font();
        bold.setWeight(QFont::Bold);
        const int extra = QFontMetrics(bold).horizontalAdvance(b->text()) - b->fontMetrics().horizontalAdvance(b->text());
        b->setMinimumWidth(b->sizeHint().width() + std::max(0, extra));
    };
    theme::bindPresentation(b, [b, profile, reserveBold] {
        const QString accent = theme::profileAccent(pp::meaning(profile));
        const QByteArray a = accent.toLatin1();
        // A plate per profile with its LED colour on the left edge; the active one is lit
        // (a wash of its colour fading to the right, a matching hairline frame).
        b->setStyleSheet(theme::flat(QStringLiteral(
            "QPushButton { background: %1; color: %2; border: 1px solid %3; border-left: 3px solid %9; border-radius: 7px;"
            " padding: 3px 12px 3px 10px; font-weight: 500; text-align: left; }"
            "QPushButton:hover { background: %4; color: %5; border-color: %6; border-left-color: %8; }"
            "QPushButton:checked { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 %7, stop:0.55 %10, stop:1 %12);"
            " color: %5; border-color: %11; border-left-color: %8; font-weight: 700; }")
            .arg(theme::BG2, theme::FG_DIM, theme::BORDER_SOFT, theme::BG3, theme::FG, theme::BORDER,
                 theme::rgba(a.constData(), 0.30), theme::rgba(a.constData(), 1.0), theme::rgba(a.constData(), 0.45),
                 theme::rgba(a.constData(), 0.10), theme::rgba(a.constData(), 0.55))
            .arg(theme::rgba(a.constData(), 0.03))));
        reserveBold();
    });
    return b;
}

HomeTab::HomeTab(QWidget *parent) : QWidget(parent), handler_(pp::primaryHandler()) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(5);

    // Header. Experimental: model, health and scene stand in the window's top bar, the two menus beside the tabs.
    const bool studio = theme::experimentalEnabled();
    if (studio) {
        root->setContentsMargins(theme::GAP_S, theme::GAP_S, theme::GAP_S, theme::GAP_XS);
        root->setSpacing(theme::GAP_S);
    }
    QPushButton *preferencesButton = nullptr;
    auto *title = new pageparts::Line;  // cut with "…" in a narrow window, whole in the tooltip
    title->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    title->setMinimumWidth(170);
    title->setText(sysinfo::dmi("product_version").value_or(sysinfo::dmi("product_name").value_or("Lenovo Legion")));
    title->setProperty("role", "title");
    QStringList sub{sysinfo::cpuModel().value_or(tr("unknown CPU"))};
    if (handler_) sub << tr("driver: %1").arg(handler_->name);
    auto *head = new QVBoxLayout;
    head->setSpacing(1);
    head->setContentsMargins(2, 0, 0, 2);
    head->addWidget(title);
    head->addWidget(muted(sub.join("   ·   ")));
    auto *headRow = new QHBoxLayout;
    headRow->addLayout(head, 1);
    if (studio) for (int i = 0; i < head->count(); ++i) head->itemAt(i)->widget()->hide();
    healthBadge_ = new QLabel;
    if (studio) healthBadge_->setParent(this);
    healthBadge_->setVisible(false);
    healthBadge_->setProperty("healthLevel", -1);
    theme::bindPresentation(healthBadge_, [badge=healthBadge_] {
        const int level=badge->property("healthLevel").toInt();
        if (level >= 0) theme::setSheet(badge, QStringLiteral("color:%1").arg(level >= 2 ? theme::DANGER : level == 1 ? theme::WARN : theme::OK));
    });
    if (!studio) headRow->addWidget(healthBadge_, 0, Qt::AlignVCenter);
    auto *themeBox = new ThemeBox;
    themeBox->setToolTip(tr("Colour theme. Changes take effect immediately without restarting."));
    QPixmap empty(1, 1);
    empty.fill(Qt::transparent);
    const QIcon blank(empty);  // the place of an icon until ThemeBox draws them
    for (const auto &[id, name] : theme::themes()) {
        themeBox->addItem(blank, name, id);
        themeBox->setItemData(themeBox->count() - 1, name, Qt::ToolTipRole);
    }
    themeBox->setIconSize(QSize(38, 18));
    themeBox->setEditable(true);
    themeBox->setInsertPolicy(QComboBox::NoInsert);
    themeBox->completer()->setCaseSensitivity(Qt::CaseInsensitive);
    themeBox->completer()->setFilterMode(Qt::MatchContains);
    themeBox->setMaxVisibleItems(16);
    const QSettings uiSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    // Show the running palette, not a pending or invalid preference.
    const auto syncThemePicker = [themeBox] {
        const QSignalBlocker blocker(themeBox);
        const QString id = theme::currentTheme();
        int index = themeBox->findData(id);
        if (index < 0 && id == QStringLiteral("custom")) {
            themeBox->addItem(theme::themePreviewIcon(id), QCoreApplication::translate("theme", "Custom palette"), id);
            index = themeBox->findData(id);
        }
        if (index >= 0) {
            themeBox->setItemIcon(index, theme::themePreviewIcon(id));
            themeBox->setCurrentIndex(index);
            themeBox->setEditText(themeBox->itemText(index));
        }
    };
    theme::bindPresentation(themeBox, syncThemePicker);
    connect(themeBox->lineEdit(), &QLineEdit::editingFinished, themeBox, [themeBox] {
        if (themeBox->findText(themeBox->currentText(), Qt::MatchFixedString) < 0)
            themeBox->setEditText(themeBox->itemText(themeBox->currentIndex()));
    });
    connect(themeBox, &QComboBox::activated, this, [this, themeBox, syncThemePicker](int i) {
        const QString id = themeBox->itemData(i).toString();
        if (!theme::applyLivePreference(*qApp, id)) {
            syncThemePicker(); showStatus(tr("Could not save the theme choice."), 6000); return;
        }
        showStatus(tr("Theme applied."), 4000);
    });
    auto *themeGallery = new QPushButton(tr("Theme Gallery…"));
    connect(themeGallery, &QPushButton::clicked, this, [this, themeBox] {
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("themeGallery")); dlg.setWindowTitle(tr("Theme Gallery")); dlg.resize(712, 560);
        auto *layout = new QVBoxLayout(&dlg);
        auto *search = new QLineEdit; search->setPlaceholderText(tr("Search themes…")); search->setClearButtonEnabled(true); layout->addWidget(search);
        auto *family = new QComboBox; family->addItems({tr("All themes"), tr("Dark themes"), tr("Light themes"), theme::experimentalEnabled() ? tr("Futuristic themes") : tr("Pastel themes")}); layout->addWidget(family);
        auto *list = new QListWidget; layout->addWidget(list, 1);
        list->setViewMode(QListView::IconMode); list->setMovement(QListView::Static); list->setResizeMode(QListView::Adjust);
        list->setUniformItemSizes(true); list->setMouseTracking(true); list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        list->setItemDelegate(new themepicker::CardDelegate(list));
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel); layout->addWidget(buttons);
        const auto rebuild = [=] {
            const auto previous = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : themeBox->currentData().toString();
            list->clear();
            for (const auto &[id, name] : theme::themes()) {
                if (!name.contains(search->text(), Qt::CaseInsensitive) && !id.contains(search->text(), Qt::CaseInsensitive)) continue;
                const bool light = QColor(theme::paletteColors(id).at(0)).lightnessF() > 0.62;
                if ((family->currentIndex()==1 && light) || (family->currentIndex()==2 && !light) || (family->currentIndex()==3 && !id.startsWith(QStringLiteral("pastel-")))) continue;
                auto *item = new QListWidgetItem(name, list); item->setData(Qt::UserRole, id); item->setToolTip(name);
                item->setData(themepicker::CardDelegate::ColorsRole, theme::paletteColors(id));
                if (id==previous) list->setCurrentItem(item);
            }
            if (!list->currentItem() && list->count()) list->setCurrentRow(0);
            buttons->button(QDialogButtonBox::Ok)->setEnabled(list->currentItem()!=nullptr);
        };
        connect(search, &QLineEdit::textChanged, &dlg, rebuild); connect(family, &QComboBox::currentIndexChanged, &dlg, rebuild);
        connect(list, &QListWidget::currentItemChanged, &dlg, [=](QListWidgetItem *item) { buttons->button(QDialogButtonBox::Ok)->setEnabled(item!=nullptr); });
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept); connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        connect(list, &QListWidget::itemDoubleClicked, &dlg, &QDialog::accept);
        rebuild(); QTimer::singleShot(0, list, [list] { list->scrollToItem(list->currentItem(), QAbstractItemView::PositionAtCenter); });
        if (dlg.exec()!=QDialog::Accepted || !list->currentItem()) return;
        const QString id = list->currentItem()->data(Qt::UserRole).toString();
        if (!theme::applyLivePreference(*qApp, id)) { showStatus(tr("Could not save the theme choice."),6000); return; }
        showStatus(tr("Theme applied."), 4000);
    });
    auto *contrastAudit = new QPushButton(tr("Palette Contrast Audit…"));
    connect(contrastAudit, &QPushButton::clicked, this, [this, themeBox] {
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("paletteContrastAudit")); dlg.setWindowTitle(tr("Palette Contrast Audit")); dlg.resize(840, 560);
        auto *layout = new QVBoxLayout(&dlg);
        const bool studio = theme::experimentalEnabled();
        auto *hint = new QLabel(tr("Opaque token-pair audit: 4.5:1 for normal text and 3:1 for indicators. Disabled controls are exempt. Derived gradients, alpha blending and actual rendered controls require separate visual testing."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *picker = new QComboBox; picker->addItem(tr("All palettes"), QString());
        for (const auto &[id, name] : theme::themes()) picker->addItem(name, id);
        auto *onlyFail = new QCheckBox(tr("Show only below-target pairs")); onlyFail->setChecked(true);
        // The numbers first: a palette without a problem is not an empty window.
        auto *tiles = new pageparts::ReadingTiles;
        auto *pairs = tiles->add(tr("Pairs checked")), *failing = tiles->add(tr("Below target")), *lowest = tiles->add(tr("Lowest contrast")), *exempt = tiles->add(tr("Exempt"));
        auto *table = new QTableWidget; table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setColumnCount(6); table->setHorizontalHeaderLabels({tr("Palette"), tr("Role"), tr("Foreground"), tr("Background"), tr("Contrast / target"), tr("Result")});
        table->verticalHeader()->hide();
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        auto *fine = new QWidget;
        auto *fineColumn = new QVBoxLayout(fine);
        auto *fineText = new QLabel; fineText->setAlignment(Qt::AlignCenter); fineText->setWordWrap(true); fineText->setProperty("role", "cardTitle");
        auto *showAll = new QPushButton(tr("Show all pairs"));
        showAll->setAutoDefault(false);
        connect(showAll, &QPushButton::clicked, onlyFail, [onlyFail] { onlyFail->setChecked(false); });
        fineColumn->addStretch(1);
        if (studio) fineColumn->addWidget(new dials::GlyphTile(QStringLiteral("ok"), 56), 0, Qt::AlignHCenter);
        fineColumn->addWidget(fineText);
        fineColumn->addWidget(showAll, 0, Qt::AlignHCenter);
        fineColumn->addStretch(1);
        auto *stack = new QStackedWidget; stack->addWidget(table); stack->addWidget(fine);
        if (studio) {
            picker->setMinimumWidth(260);
            layout->addWidget(new pageparts::FoldRow({picker, onlyFail}, theme::GAP_XL), 0, Qt::AlignHCenter);
            layout->addWidget(tiles);
            layout->addWidget(stack, 1);
        } else {
            tiles->setParent(&dlg); tiles->hide();
            layout->addWidget(picker); layout->addWidget(stack, 1); layout->addWidget(onlyFail);
        }
        // Sorted by the number, not by its text: "10.2" stands after "4.5".
        struct Ratio final : QTableWidgetItem {
            explicit Ratio(const QString &text, double value) : QTableWidgetItem(text), value(value) {}
            bool operator<(const QTableWidgetItem &o) const override { const auto *r = dynamic_cast<const Ratio *>(&o); return r ? value < r->value : QTableWidgetItem::operator<(o); }
            double value;
        };
        const auto swatch = [](const QString &hex) {
            QPixmap chip(28, 28); chip.fill(Qt::transparent);
            QPainter p(&chip); p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(QColor(theme::MUTED), 1.5)); p.setBrush(QColor(hex)); p.drawRoundedRect(QRectF(2, 2, 24, 24), 7, 7);
            return QIcon(chip);
        };
        auto rebuild = [=] {
            table->setSortingEnabled(false); table->setRowCount(0);
            const auto selected = picker->currentData().toString();
            int all = 0, below = 0, free = 0;
            double least = 0;
            for (const auto &[id, name] : theme::themes()) {
                if (!selected.isEmpty() && selected != id) continue;
                for (const auto &c : theme::contrastChecks(theme::paletteColors(id))) {
                    ++all;
                    const bool fails = !c.exempt && c.ratio < c.target;
                    below += fails; free += c.exempt;
                    if (!c.exempt && (least == 0 || c.ratio < least)) least = c.ratio;
                    if (onlyFail->isChecked() && !fails) continue;
                    const int row = table->rowCount(); table->insertRow(row);
                    const QStringList values{name, QCoreApplication::translate("theme", c.role.toUtf8().constData()), c.foreground, c.background, QStringLiteral("%1 / %2").arg(c.ratio, 0, 'f', 2).arg(c.target, 0, 'f', 1), c.exempt ? tr("Exempt") : fails ? tr("Below target") : tr("Pass")};
                    for (int col = 0; col < values.size(); ++col) {
                        auto *item = col == 4 ? new Ratio(values.at(col), c.ratio) : new QTableWidgetItem(values.at(col));
                        item->setTextAlignment(Qt::AlignCenter);
                        if (col == 2 || col == 3) item->setIcon(swatch(values.at(col)));
                        if (col == 5) item->setForeground(QColor(QLatin1String(c.exempt ? theme::MUTED : fails ? theme::DANGER : theme::OK)));
                        table->setItem(row, col, item);
                    }
                }
            }
            table->setSortingEnabled(true);
            pairs->setText(QString::number(all)); failing->setText(QString::number(below)); exempt->setText(QString::number(free));
            lowest->setText(least > 0 ? QStringLiteral("%1 : 1").arg(least, 0, 'f', 2) : QStringLiteral("—"));
            failing->setStyleSheet(QStringLiteral("color:%1").arg(QLatin1String(below ? theme::DANGER : theme::OK)));
            fineText->setText(selected.isEmpty() ? tr("Every pair of every palette meets its target.") : tr("Every pair of %1 meets its target.").arg(picker->currentText()));
            stack->setCurrentWidget(table->rowCount() ? static_cast<QWidget *>(table) : fine);
        };
        connect(picker, &QComboBox::currentIndexChanged, &dlg, rebuild); connect(onlyFail, &QCheckBox::toggled, &dlg, rebuild);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); layout->addWidget(buttons);
        picker->setCurrentIndex(qMax(0, picker->findData(themeBox->currentData()))); rebuild(); dlg.exec();
    });
    auto *density = new QCheckBox(tr("Compact controls"));
    density->setChecked(uiSettings.value(QStringLiteral("ui/compact_density"), theme::compactDensity()).toBool());
    density->setToolTip(tr("Reduce control padding and default layout spacing at the next start. Font sizes do not change."));
    connect(density, &QCheckBox::toggled, this, [this, density](bool on) {
        if (!theme::saveCompactDensity(on)) { QSignalBlocker blocker(density); density->setChecked(!on); showStatus(tr("Could not save the density choice."),6000); return; }
        if (on!=theme::compactDensity() && QMessageBox::question(this,tr("Appearance"),tr("Restart Centurion now to change control density?"))==QMessageBox::Yes) theme::requestRestart();
    });
    auto *accent = themepicker::accentRow(this, [this] { showStatus(tr("Could not save the accent color."), 6000); });
    accent->setToolTip(tr("Accent color, used with every theme. It is adjusted where it would be hard to read."));
    auto *themeLabel = muted(tr("Theme"));
    themeLabel->setWordWrap(false);
    // Preferences stay discoverable without dominating the monitoring surface.
    QWidget *preferences = nullptr;
    auto *customTheme = new QPushButton(tr("Edit Palette…"));
    connect(customTheme, &QPushButton::clicked, this, [this, themeBox] {
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("customTheme")); dlg.setWindowTitle(tr("Custom Theme")); dlg.resize(620, 620);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Edit opaque RGB colors. Saving applies the palette immediately. Contrast is checked for the main text and panel surfaces."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *table = new QTableWidget(19, 2);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setItemDelegate(new PaletteColorDelegate(table));
        table->setHorizontalHeaderLabels({tr("Token"), tr("Color (#RRGGBB)")});
        table->verticalHeader()->hide(); table->horizontalHeader()->setStretchLastSection(true);
        const auto tokens = theme::paletteTokenNames();
        for (int i = 0; i < tokens.size(); ++i) {
            auto *name = new QTableWidgetItem(tokens[i]); name->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            table->setItem(i, 0, name); table->setItem(i, 1, new QTableWidgetItem);
        }
        auto readColors = [table] { QStringList out; for (int i = 0; i < 19; ++i) out << table->item(i, 1)->text().trimmed(); return out; };
        auto fillColors = [table](const QStringList &colors) { for (int i = 0; i < 19; ++i) table->item(i, 1)->setText(colors[i]); };
        auto *contrast = new QLabel; contrast->setWordWrap(true);
        auto updateContrast = [readColors, contrast] {
            const auto colors = readColors();
            if (!theme::validCustomPalette(colors)) { contrast->setText(tr("Invalid RGB color.")); return; }
            double worst = 21.0; int below = 0;
            for (const auto &check : theme::contrastChecks(colors)) {
                if (check.role == QStringLiteral("Text")) worst = qMin(worst, check.ratio);
                if (!check.exempt && check.ratio < check.target) ++below;
            }
            contrast->setText(tr("Minimum main-text contrast: %1:1; %2 token pairs below target. This is not a rendered-control audit.").arg(worst, 0, 'f', 2).arg(below));
        };
        fillColors(theme::paletteColors(themeBox->currentData().toString())); updateContrast();
        connect(table, &QTableWidget::cellChanged, &dlg, [table, updateContrast](int row, int column) {
            if (column != 1) return;
            if (row == table->currentRow()) table->viewport()->update();
            updateContrast();
        });
        auto *tools = new QHBoxLayout;
        auto *pick = new QPushButton(tr("Pick Color…")); auto *import = new QPushButton(tr("Import JSON…")); auto *exportBtn = new QPushButton(tr("Export JSON…"));
        tools->addWidget(pick); tools->addWidget(import); tools->addWidget(exportBtn); tools->addStretch();
        auto *repair = new QPushButton(tr("Improve Token Contrast"));
        repair->setToolTip(tr("Adjust only failing foreground tokens. Surface colors are kept; changes stay in this draft until saved."));
        connect(repair, &QPushButton::clicked, &dlg, [&dlg, readColors, fillColors, updateContrast, table] {
            const auto colors=readColors();
            if (!theme::validCustomPalette(colors)) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Invalid RGB color.")); return; }
            const auto fixed=theme::repairPaletteContrast(colors);
            if (!fixed) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("No correction found without changing the surfaces. Edit the surface colors and try again.")); return; }
            { const QSignalBlocker blocker(table); fillColors(*fixed); }
            table->viewport()->update();
            updateContrast();
        });
        connect(pick, &QPushButton::clicked, &dlg, [table, &dlg] {
            const int row = table->currentRow(); if (row < 0) return;
            const QColor c = QColorDialog::getColor(QColor(table->item(row,1)->text()), &dlg);
            if (c.isValid()) table->item(row,1)->setText(c.name());
        });
        connect(import, &QPushButton::clicked, &dlg, [&dlg, fillColors] {
            const QString path = QFileDialog::getOpenFileName(&dlg, tr("Import Palette"), {}, tr("JSON files (*.json)")); if (path.isEmpty()) return;
            QFile f(path); QStringList colors;
            if (f.open(QIODevice::ReadOnly) && f.size() <= 16384) {
                const auto o = QJsonDocument::fromJson(f.read(16385)).object();
                if (o.value("version").toInt() == 1) for (const auto &v : o.value("colors").toArray()) colors << v.toString();
            }
            if (!theme::validCustomPalette(colors)) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Invalid palette file.")); return; }
            fillColors(colors);
        });
        connect(exportBtn, &QPushButton::clicked, &dlg, [&dlg, readColors] {
            const auto colors = readColors(); if (!theme::validCustomPalette(colors)) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Invalid RGB color.")); return; }
            const auto path = QFileDialog::getSaveFileName(&dlg, tr("Export Palette"), {}, tr("JSON files (*.json)")); if (path.isEmpty()) return;
            const auto bytes = QJsonDocument(QJsonObject{{"version",1},{"colors",QJsonArray::fromStringList(colors)}}).toJson();
            QSaveFile f(path); if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) QMessageBox::warning(&dlg, tr("Custom Theme"), f.errorString());
        });
        layout->addWidget(table,1); layout->addLayout(tools); layout->addWidget(repair); layout->addWidget(contrast);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, [&dlg, readColors] {
            if (!theme::applyLiveCustomPreference(*qApp, readColors())) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Could not save the palette.")); return; }
            dlg.accept();
        });
        layout->addWidget(buttons);
        if (dlg.exec() != QDialog::Accepted) return;
        showStatus(tr("Theme applied."), 4000);
    });
    QFormLayout *preferencesRow = nullptr;
    auto *typography = new QPushButton(tr("Typography…"));
    connect(typography, &QPushButton::clicked, this, [this] {
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("typography")); dlg.setWindowTitle(tr("Typography"));
        auto *layout = new QVBoxLayout(&dlg); auto *form = new QFormLayout;
        const auto pref = theme::typographyPreference(); const auto installed = QFontDatabase::families();
        auto *system = new QCheckBox(tr("Use system interface font")); system->setChecked(pref.family.isEmpty() || !installed.contains(pref.family));
        auto *family = new QFontComboBox; family->setCurrentFont(QFont(pref.family.isEmpty() || !installed.contains(pref.family) ? QFontDatabase::systemFont(QFontDatabase::GeneralFont).family() : pref.family));
        auto *mono = new QCheckBox(tr("Use a fixed-width numeric editor font")); mono->setChecked(!pref.numericFamily.isEmpty());
        auto *numeric = new QFontComboBox; numeric->setFontFilters(QFontComboBox::MonospacedFonts); numeric->setCurrentFont(QFont(installed.contains(pref.numericFamily) ? pref.numericFamily : QFontDatabase::systemFont(QFontDatabase::FixedFont).family()));
        auto *points = new QSpinBox; points->setRange(8,14); points->setValue(pref.points); points->setSuffix(QStringLiteral(" pt"));
        auto *sample = new QLabel(tr("Temperature · Fan Speed · Configuration")); sample->setWordWrap(true);
        auto *number = new QLabel(QStringLiteral("0123456789  −125.75  2560 × 1600")); number->setWordWrap(true);
        QLabel *heading = nullptr;
        if (theme::experimentalEnabled()) {
            dlg.resize(560, 480);
            // One line per choice, each with its switch or field in the same column; then what it looks like.
            auto *fonts = new QGroupBox(tr("Fonts")); glyphs::title(fonts, "sliders"); fonts->setLayout(form);
            form->setHorizontalSpacing(theme::GAP_XL); form->setVerticalSpacing(theme::GAP_M);
            form->addRow(tr("Point Size"), points); form->addRow(tr("Interface Font"), family); form->addRow(QString(), system);
            form->addRow(tr("Numeric Font"), numeric); form->addRow(QString(), mono);
            layout->addWidget(fonts);
            auto *preview = new QGroupBox(tr("Preview")); glyphs::title(preview, "lens");
            auto *lines = new QVBoxLayout(preview); lines->setSpacing(theme::GAP_S);
            heading = new QLabel(tr("Power Profile"));
            lines->addStretch(1); for (QLabel *l : {heading, sample, number}) { l->setAlignment(Qt::AlignCenter); lines->addWidget(l); } lines->addStretch(1);
            layout->addWidget(preview, 1);
            auto *when = new QLabel(tr("The new fonts are used after a restart of Centurion.")); when->setProperty("role", "muted"); when->setAlignment(Qt::AlignCenter); layout->addWidget(when);
        } else {
            layout->addLayout(form);
            form->addRow(system); form->addRow(tr("Interface Font"), family); form->addRow(tr("Point Size"),points); form->addRow(mono); form->addRow(tr("Numeric Font"),numeric);
            layout->addWidget(sample); layout->addWidget(number);
        }
        auto refresh = [=] { family->setEnabled(!system->isChecked()); numeric->setEnabled(mono->isChecked()); QFont f = system->isChecked() ? QFontDatabase::systemFont(QFontDatabase::GeneralFont) : family->currentFont(); f.setPointSize(points->value()); sample->setStyleSheet(QStringLiteral("font-size:%1pt;").arg(points->value())); sample->setFont(f); if (heading) { QFont h = f; h.setPointSize(points->value() + 5); h.setWeight(QFont::DemiBold); heading->setStyleSheet(QStringLiteral("font-size:%1pt; font-weight:600;").arg(points->value() + 5)); heading->setFont(h); } QFont n = mono->isChecked() ? numeric->currentFont() : f; n.setPointSize(points->value()); number->setStyleSheet(QStringLiteral("font-size:%1pt;").arg(points->value())); number->setFont(n); };
        connect(system,&QCheckBox::toggled,&dlg,refresh); connect(mono,&QCheckBox::toggled,&dlg,refresh); connect(family,&QFontComboBox::currentFontChanged,&dlg,refresh); connect(numeric,&QFontComboBox::currentFontChanged,&dlg,refresh); connect(points,&QSpinBox::valueChanged,&dlg,refresh);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel|QDialogButtonBox::Reset); layout->addWidget(buttons);
        connect(buttons->button(QDialogButtonBox::Reset),&QPushButton::clicked,&dlg,[=]{system->setChecked(true);mono->setChecked(false);points->setValue(theme::FONT_PT);refresh();});
        connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
        connect(buttons,&QDialogButtonBox::accepted,&dlg,[&]{ if (!theme::saveTypography({system->isChecked()?QString():family->currentFont().family(),mono->isChecked()?numeric->currentFont().family():QString(),points->value()})) { QMessageBox::warning(&dlg,tr("Typography"),tr("Could not save typography preferences.")); return; } dlg.accept(); });
        refresh();
        if (dlg.exec() == QDialog::Accepted && QMessageBox::question(this,tr("Typography"),tr("Restart Centurion to apply typography preferences?")) == QMessageBox::Yes) theme::requestRestart();
    });
    if (theme::experimentalEnabled()) {
        preferences = new QWidget;
        preferencesRow = new QFormLayout(preferences);
        preferencesRow->setContentsMargins(3, 3, 3, 3);
        preferencesRow->setSpacing(6);
        preferencesRow->addRow(themeLabel, themeBox);
        auto *accentLabel = muted(tr("Accent"));
        accentLabel->setWordWrap(false);
        preferencesRow->addRow(accentLabel, accent);
        preferencesRow->addRow(customTheme);
        preferencesRow->addRow(themeGallery);
        preferencesRow->addRow(contrastAudit);
        preferencesRow->addRow(density);
        auto *navColors = new QCheckBox(tr("Colored navigation icons"));
        navColors->setChecked(theme::colorNavIcons());
        navColors->setToolTip(tr("Give each page icon in the top bar its own color. Off: one neutral color."));
        connect(navColors, &QCheckBox::toggled, this, [this, navColors](bool on) {
            if (!theme::saveColorNavIcons(on)) { QSignalBlocker blocker(navColors); navColors->setChecked(!on); showStatus(tr("Could not save the icon color choice."),6000); }
        });
        preferencesRow->addRow(navColors);
        preferencesRow->addRow(typography);
    } else {
        headRow->addWidget(themeLabel, 0, Qt::AlignVCenter);
        headRow->addWidget(themeBox, 0, Qt::AlignVCenter);
        auto *appearance = new QMenu(this);
        for (QWidget *w : {accent, static_cast<QWidget *>(customTheme), static_cast<QWidget *>(themeGallery), static_cast<QWidget *>(contrastAudit), static_cast<QWidget *>(density), static_cast<QWidget *>(typography)}) { auto *a = new QWidgetAction(appearance); a->setDefaultWidget(w); appearance->addAction(a); }
        auto *appearanceButton = new QPushButton(tr("Appearance")); appearanceButton->setMenu(appearance); headRow->addWidget(appearanceButton);
    }
    // Both UI modes use the exact same hardware features. Saving the mode
    // changes only visual presentation and the top-level navigation shell.
    auto *uiMode = new QComboBox;
    uiMode->setObjectName(QStringLiteral("uiModeSelector"));
    uiMode->setToolTip(tr("Choose the original UI or the experimental layout. Applies on restart."));
    uiMode->addItem(tr("Experimental"), QStringLiteral("experimental"));
    uiMode->addItem(tr("Classic"), QStringLiteral("classic"));
    const QString savedMode = uiSettings.value(QStringLiteral("ui/mode"), theme::experimentalEnabled() ? QStringLiteral("experimental") : QStringLiteral("classic")).toString();
    uiMode->setCurrentIndex(std::max(0, uiMode->findData(savedMode)));
    connect(uiMode, &QComboBox::activated, this, [this, uiMode](int index) {
        const bool experimental = uiMode->itemData(index).toString() == QLatin1String("experimental");
        if (!theme::saveUiMode(experimental)) {
            showStatus(tr("Could not save the interface mode."), 6000);
            return;
        }
        if (experimental == theme::experimentalEnabled()) { showStatus(tr("Pending interface choice cleared."), 4000); return; }
        if (QMessageBox::question(this, tr("Interface"),
                tr("Restart Centurion now to switch interface layout?")) == QMessageBox::Yes)
            theme::requestRestart();
        else showStatus(tr("The interface changes at the next start."), 6000);
    });
    auto *uiLabel = muted(tr("Interface"));
    uiLabel->setWordWrap(false);
    if (preferencesRow) { preferencesRow->addRow(uiLabel, uiMode); }
    else { headRow->addWidget(uiLabel, 0, Qt::AlignVCenter); headRow->addWidget(uiMode, 0, Qt::AlignVCenter); }
    // Interface language: same mechanism as the theme (saved, applied at the next start).
    auto *langBox = new QComboBox;
    langBox->setToolTip(tr("Interface language. Applied by restarting the app (a few seconds)."));
    for (const auto &[id, name] : i18n::languages()) langBox->addItem(id == QLatin1String("auto") ? tr("Auto") : name, id);
    langBox->setCurrentIndex(std::max(0, langBox->findData(i18n::choice())));
    connect(langBox, &QComboBox::activated, this, [this, langBox](int i) {
        const QString id = langBox->itemData(i).toString();
        if (id == i18n::choice()) return;
        if (!i18n::saveChoice(id)) { showStatus(tr("Could not save the language choice."), 6000); return; }
        if (QMessageBox::question(this, tr("Language"), tr("Restart Centurion now to change the language?")) == QMessageBox::Yes) theme::requestRestart();
        else showStatus(tr("The language changes at the next start."), 6000);
    });
    auto *langLabel = muted(tr("Language"));
    langLabel->setWordWrap(false);
    if (preferencesRow) {
        preferencesRow->addRow(langLabel, langBox);
        // How often the pages on screen read their live values. The standard is what each page used before.
        const auto refreshRow = [&](refreshrate::Group group, const QString &name, const QString &what, int standard, const char *id) {
            auto *seconds = new QDoubleSpinBox;
            seconds->setObjectName(QLatin1String(id));
            seconds->setRange(refreshrate::MIN_MS / 1000., refreshrate::MAX_MS / 1000.);
            seconds->setSingleStep(refreshrate::STEP_MS / 1000.);
            seconds->setDecimals(1);
            seconds->setSuffix(tr(" s"));
            seconds->setKeyboardTracking(false);  // a typed value counts when it is complete
            seconds->setValue(refreshrate::ms(group, standard) / 1000.);
            seconds->setToolTip(what + QLatin1Char('\n') + tr("Standard: %1 s. Shorter is smoother and uses more processor time and battery.")
                                                              .arg(QLocale().toString(standard / 1000., 'f', 1)));
            connect(seconds, &QDoubleSpinBox::valueChanged, this, [this, group, standard, seconds](double value) {
                if (refreshrate::save(group, qRound(value * 1000))) return;
                const QSignalBlocker blocker(seconds);
                seconds->setValue(refreshrate::ms(group, standard) / 1000.);
                showStatus(tr("Could not save the refresh interval."), 6000);
            });
            auto *label = muted(name);
            label->setWordWrap(false);
            preferencesRow->addRow(label, seconds);
        };
        refreshRow(refreshrate::Group::Home, tr("Home refresh"),
                   tr("Readings and charts on Home, the quick panel, System Information, the fan curve window and Live measurements in Diagnostics."),
                   refreshrate::HOME_MS, "refreshHome");
        refreshRow(refreshrate::Group::Processor, tr("Processor refresh"), tr("Live readings and charts of the processor curve page."),
                   sysinfo::isIntel() ? 2000 : 1000, "refreshProcessor");
        refreshRow(refreshrate::Group::Graphics, tr("Graphics refresh"), tr("Live readings and charts of the graphics card pages."),
                   nvidiaPciDir().isEmpty() ? 1500 : 2000, "refreshGraphics");
        auto *startup = new QPushButton(tr("Navigation favorites and startup page"));
        startup->setToolTip(tr("Open navigation preferences (Ctrl+Shift+F)"));
        connect(startup, &QPushButton::clicked, this, [this] { Q_EMIT navigationPreferencesRequested(); });
        preferencesRow->addRow(startup);
        auto *pinButton = new QPushButton(tr("Set or change unlock PIN…"));
        pinButton->setToolTip(tr("The PIN that unlocks Centurion for writing new values. Setting it asks for the administrator password once."));
        connect(pinButton, &QPushButton::clicked, this, [this] { unlock::Manager::instance().changePin(this); });
        preferencesRow->addRow(pinButton);
        auto *settingsButton = new QPushButton(tr("Preferences"));
        preferencesButton = settingsButton;
        auto *popup = new QMenu(settingsButton);
        auto *panelAction = new QWidgetAction(popup);
        panelAction->setDefaultWidget(preferences);
        popup->addAction(panelAction);
        settingsButton->setMenu(popup);
    } else {
        headRow->addWidget(langLabel, 0, Qt::AlignVCenter);
        headRow->addWidget(langBox, 0, Qt::AlignVCenter);
    }
    if (studio) { headRow->setContentsMargins(0, 0, 0, 0); headRow->setSpacing(0); }
    root->addLayout(headRow);

    guardBanner_ = new QFrame;
    guardBanner_->setObjectName("guardBanner");
    theme::bindPresentation(guardBanner_, [frame=guardBanner_] { theme::setSheet(frame, theme::banner(theme::DANGER, QStringLiteral("#guardBanner"))); });
    auto *gb = new QHBoxLayout(guardBanner_);
    gb->setContentsMargins(10, 6, 8, 6);
    guardText_ = new QLabel;
    guardText_->setWordWrap(true);
    guardText_->setTextFormat(Qt::RichText);
    gb->addWidget(guardText_, 1);
    resumeBoot_ = new QPushButton(tr("Resume boot presets"));
    resumeBoot_->setToolTip("Apply the boot presets again from the next boot on. Fix or lower the offending\n"
                            "undervolt / curve first, or the machine may crash again.");
    resumeLogin_ = new QPushButton(tr("Resume automatic scenes"));
    resumeLogin_->setToolTip("Apply the automatic scene at login again. Fix the scene's curves first.");
    gb->addWidget(resumeBoot_);
    gb->addWidget(resumeLogin_);
    root->addWidget(guardBanner_);
    guardBanner_->hide();
    connect(resumeLogin_, &QPushButton::clicked, this, [this] { scenes::resumeLoginGuard(); refreshGuard(); });
    connect(resumeBoot_, &QPushButton::clicked, this, [this] {
        resumeBoot_->setEnabled(false);
        privileged::run(privileged::helperPath("tune-helper"), QJsonObject{{"op", "guard_reset"}}, this,
                        [this](const privileged::Result &r) {
            resumeBoot_->setEnabled(true);
            if (!r.ok()) { showStatus(tr("Could not resume: %1").arg(r.message()), 8000); return; }
            showStatus(tr("Boot presets resume from the next boot."), 6000);
            refreshGuard();
        });
    });

    // Scenes paused (Scenes tab): no automatic scene changes until resumed.
    pauseBanner_ = new QFrame;
    pauseBanner_->setObjectName("pauseBanner");
    theme::bindPresentation(pauseBanner_, [frame=pauseBanner_] { theme::setSheet(frame, theme::banner(theme::WARN, QStringLiteral("#pauseBanner"))); });
    auto *pb = new QHBoxLayout(pauseBanner_);
    pb->setContentsMargins(10, 6, 8, 6);
    auto *pt = new QLabel(tr("<b>⏸ Scenes paused</b> — no automatic scene changes (power source, login, game) until resumed."));
    pt->setTextFormat(Qt::RichText);
    pt->setWordWrap(true);
    pb->addWidget(pt, 1);
    resumeScenes_ = new QPushButton(tr("▶ Resume scenes"));
    resumeScenes_->setObjectName("btnAccent");
    pb->addWidget(resumeScenes_);
    root->addWidget(pauseBanner_);
    pauseBanner_->hide();

    auto *profileBox = new QGroupBox(tr("Power Profile"));
    navigationtargets::mark(profileBox, QStringLiteral("home.power"), QStringLiteral("Power Profile"), QStringLiteral("platform profile güç profili"));
    profileBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    glyphs::title(profileBox, "power");
    grid_ = new QGridLayout(profileBox);
    grid_->setContentsMargins(6, 2, 6, 4);  // same inner inset as Device and Hardware
    grid_->setHorizontalSpacing(8);
    grid_->setVerticalSpacing(4);
    if (studio) {
        grid_->setContentsMargins(0, 0, 0, 0);
        grid_->setHorizontalSpacing(theme::GAP_XS);
        profileBox->setProperty("tint", "accent");
    }

    // Single-line feedback; full text remains available in the tooltip.
    if (studio) {
        status_ = new pageparts::Line;
        status_->setParent(this);
        status_->setProperty("role", "muted");
        status_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        status_->setContentsMargins(theme::GAP_S, 0, 0, 0);
    } else status_ = muted(QString(), this);
    status_->setMinimumHeight(status_->fontMetrics().height() + 2);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(false);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

    QGroupBox *dev = buildDeviceBox();
    QGroupBox *hardware = buildHardwareBox();
    QGroupBox *liveSensors = buildLiveBox();
    livePanel_ = liveSensors;
    const bool experimental = theme::experimentalEnabled();
    QList<QPair<QString,QWidget *>> panels;
    QTabWidget *detailTabs = nullptr;
    if (experimental) {
        // Top row: processor | power profile | graphics, equal cards; the other sensors as one row of tiles
        // under it; the device controls below. No frame round the tiles: a card inside a card wastes both edges.
        liveSensors->setTitle({});
        liveSensors->setObjectName(QStringLiteral("homeTiles"));
        profileBox->setObjectName(QStringLiteral("homePowerCard"));
        auto *detailCard = new QFrame;
        detailCard->setObjectName(QStringLiteral("homeDetailCard"));
        auto *detailLayout = new QVBoxLayout(detailCard);
        detailLayout->setContentsMargins(0, 0, 0, 0);
        detailLayout->setSpacing(theme::GAP_XS);
        detailTabs = new DetailTabs;
        detailTabs->setObjectName(QStringLiteral("homeDetailTabs"));
        detailTabs->setDocumentMode(!theme::experimentalEnabled());
        detailLayout->addWidget(detailTabs, 1);
        if (dev) {
            dev->setTitle(QString());
            dev->setObjectName(QStringLiteral("homePlain"));
            detailTabs->addTab(dev, tr("Device"));
        }
        hardware->setTitle(QString());
        hardware->setObjectName(QStringLiteral("homePlain"));
        detailTabs->addTab(hardware, tr("Hardware && Firmware"));
        // The old home_details index selected Hardware or Sensors, not Device.
        if (dev && uiSettings.value(QStringLiteral("ui/home_device_hardware"), false).toBool())
            detailTabs->setCurrentWidget(hardware);
        connect(detailTabs, &QTabWidget::currentChanged, this, [detailTabs, hardware](int) {
            QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"))
                .setValue(QStringLiteral("ui/home_device_hardware"), detailTabs->currentWidget() == hardware);
        });
        if (sceneStatus_) sceneStatus_->setProperty("tone", "warn");
        panels = {{QStringLiteral("power"),profileBox},{QStringLiteral("devices"),detailCard}};
    } else {
        panels = {{QStringLiteral("hardware"),hardware},{QStringLiteral("monitoring"),liveSensors},
                  {QStringLiteral("power"),profileBox},{QStringLiteral("devices"),dev}};
    }
    {
        auto *gridHost = experimental ? new homeparts::Workspace : new QWidget;
        if (experimental) gridHost->setObjectName(QStringLiteral("homeWorkspace"));
        auto *cells = new QGridLayout(gridHost);
        cells->setContentsMargins(0,0,0,0); cells->setSpacing(experimental ? theme::GAP_M : 6);
        if (experimental)
            for (QWidget *w : {static_cast<QWidget *>(liveSensors), static_cast<QWidget *>(cpuCard_), static_cast<QWidget *>(gpuCard_)})
                if (w) w->setParent(gridHost);
        for (const auto &entry : panels) if (entry.second) {
            entry.second->setParent(gridHost);
            entry.second->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Expanding);
        }
        // Only a window too small for the content scrolls.
        auto *scroll = new DashboardScroll;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(gridHost);
        auto *dashboardMenu = new QPushButton(tr("Dashboard panels…"));
        auto *panelMenu = new QMenu(dashboardMenu);
        dashboardMenu->setMenu(panelMenu);
        QStringList defaultOrder;
        for (const auto &entry : panels) defaultOrder.append(entry.first);
        const QString orderKey = experimental ? QStringLiteral("home/experimentalPanelOrder") : QStringLiteral("home/classicPanelOrder");
        auto order = std::make_shared<QStringList>();
        for (const auto &id : uiSettings.value(orderKey,defaultOrder).toStringList())
            if (defaultOrder.contains(id) && !order->contains(id)) order->append(id);
        for (const auto &id : defaultOrder) if (!order->contains(id)) order->append(id);
        auto layoutState=std::make_shared<QPair<QList<QWidget *>,int>>();
        auto arrangeCards = [this,cells,order,layoutState,liveSensors,profileBox,detail=panels.last().second](int width) {
            QList<QWidget *> sensors;
            if (!liveSensors->isHidden()) for (QWidget *w : {static_cast<QWidget *>(cpuCard_), static_cast<QWidget *>(gpuCard_)}) if (w) sensors.append(w);
            // Three across while each card keeps its own minimum width; else the profile gets a row of its own.
            // Five profile keys side by side are wider than a sensor card. Counted, not asked of the card: its answer changes
            // with the arrangement chosen here, and the two would replace each other without end.
            const int keys = int(buttons_.size());
            int widest = keys ? keys * homeparts::GemButton::LEAST + (keys - 1) * grid_->horizontalSpacing() + 2 * theme::GAP_L : 0;
            for (const auto *w : std::as_const(sensors)) widest = std::max(widest, w->minimumSizeHint().width());
            const int across = int(sensors.size()) + 1;
            const bool oneRow = sensors.isEmpty() || width >= std::max(across * widest + (across - 1) * cells->spacing(), 840);
            const bool deviceFirst = order->first() == QLatin1String("devices");
            const int state = (sensors.isEmpty() ? 0 : 1) + (oneRow ? 2 : 0) + (deviceFirst ? 4 : 0) + 8;
            if (state == layoutState->second) return;
            layoutState->second = state;
            for (QWidget *w : {static_cast<QWidget *>(cpuCard_), static_cast<QWidget *>(gpuCard_), static_cast<QWidget *>(profileBox),
                               static_cast<QWidget *>(liveSensors), detail})
                if (w) cells->removeWidget(w);
            for (int r = 0; r < cells->rowCount(); ++r) cells->setRowStretch(r, 0);
            for (int c = 0; c < 6; ++c) cells->setColumnStretch(c, 1);
            int row = 0;
            if (deviceFirst) cells->addWidget(detail, row++, 0, 1, 6);
            QList<QWidget *> top = sensors;
            if (oneRow) top.insert(sensors.isEmpty() ? 0 : 1, profileBox);
            for (int i = 0; i < top.size(); ++i) cells->addWidget(top[i], row, i * 6 / int(top.size()), 1, 6 / int(top.size()));
            cells->setRowStretch(row++, sensors.isEmpty() ? 0 : 1);  // a row of profile keys needs no height
            if (!oneRow) cells->addWidget(profileBox, row++, 0, 1, 6);
            if (!sensors.isEmpty() || !liveSensors->isHidden()) cells->addWidget(liveSensors, row++, 0, 1, 6);
            if (!deviceFirst) cells->addWidget(detail, row, 0, 1, 6);
            if (sensors.isEmpty()) cells->setRowStretch(row + 1, 1);  // free height below the cards, not in them
            // Alone on its row the profile keys stand side by side instead of as page-wide bars.
            const bool sideBySide = top.size() == 1 || !oneRow;
            if (profilesAcross_ != sideBySide) { profilesAcross_ = sideBySide; if (group_) rebuild(); }
        };
        auto arrangeClassic = [cells,panels,order,layoutState](int width) {
            auto &[lastVisible,lastColumns]=*layoutState;
            QList<QWidget *> visible;
            for (const auto &id : *order) for (const auto &entry : panels)
                if (entry.first == id && entry.second && !entry.second->isHidden()) visible.append(entry.second);
            int required = 0;
            for (auto *w : visible) required = qMax(required,w->minimumSizeHint().width());
            const int columns = workspacefields::panelColumns(width,required,lastColumns,int(visible.size()));
            if (visible==lastVisible && columns==lastColumns) return;
            lastVisible=visible; lastColumns=columns;
            for (const auto &entry : panels) if (entry.second) cells->removeWidget(entry.second);
            const int rows = (int(visible.size()) + columns - 1) / columns;
            for (int i = 0; i < visible.size(); ++i) {
                const bool alone = columns == 1 || (i % 2 == 0 && i + 1 == visible.size());
                cells->addWidget(visible[i], i / columns, i % columns, 1, alone ? 2 : 1);
            }
            cells->setColumnStretch(0,1); cells->setColumnStretch(1,columns==2?1:0);
            for (int i = 0; i < panels.size(); ++i) cells->setRowStretch(i, i == rows - 1);
        };
        const std::function<void(int)> arrange = experimental ? std::function<void(int)>(arrangeCards) : std::function<void(int)>(arrangeClassic);
        for (const auto &entry : panels) if (entry.second) entry.second->show();
        auto panelChoice = [panelMenu,scroll,arrange,&uiSettings](const QString &label, const QString &key, auto setVisible) {
            auto *action = panelMenu->addAction(label);
            action->setCheckable(true);
            action->setChecked(uiSettings.value(key, true).toBool());
            setVisible(action->isChecked());
            QObject::connect(action, &QAction::toggled, panelMenu, [=](bool visible) {
                setVisible(visible);
                QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"))
                    .setValue(key, visible);
                arrange(scroll->viewport()->width());
            });
            return action;
        };
        auto *liveAction = panelChoice(experimental ? tr("Live Sensors") : tr("Live"),
            experimental ? QStringLiteral("home/showLiveSensors") : QStringLiteral("home/classicShowMonitoring"),
            [this, liveSensors](bool visible) {
                for (QWidget *w : {static_cast<QWidget *>(liveSensors), static_cast<QWidget *>(cpuCard_), static_cast<QWidget *>(gpuCard_)})
                    if (w) w->setVisible(visible);
            });
        QAction *hardwareAction = nullptr;
        if (!experimental) {
            hardwareAction = panelChoice(tr("Hardware information"), QStringLiteral("home/classicShowHardware"),
                [hardware](bool visible) { hardware->setVisible(visible); });
        } else {
            if (dev) {
                hardwareAction = panelChoice(tr("Hardware && Firmware"), QStringLiteral("home/showHardwareDetail"),
                    [detailTabs, hardware](bool visible) { detailTabs->setTabVisible(detailTabs->indexOf(hardware), visible); });
            }
            // Keep the historical chart available on demand, outside the dashboard.
            panelMenu->addAction(tr("Monitoring"), this, [this, plotPanel = QPointer<QDialog>()]() mutable {
                if (!plotPanel) {
                    plotPanel = new QDialog(this);
                    plotPanel->setObjectName(QStringLiteral("temperatureMonitor"));
                    plotPanel->setWindowTitle(tr("Monitoring"));
                    plotPanel->resize(820, 480);
                    onscreen::whenShown(plotPanel, [this] {
                        if (!liveContext_) liveContext_ = std::make_shared<QObject>();
                        if (monitorTimer_) monitorTimer_->start();
                        refreshLive();
                    });
                    auto *chartLayout = new QVBoxLayout(plotPanel);
                    chartLayout->setSpacing(theme::GAP_M);
                    QSettings prefs(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
                    const int wanted = prefs.value(QStringLiteral("ui/home_plot_minutes"), 5).toInt();
                    if (!temperatureLog_) temperatureLog_ = std::make_shared<experimentalui::TemperatureLog>();
                    temperaturePlot_ = new experimentalui::TemperaturePlot(plotPanel, temperatureLog_);
                    auto *tiles = new pageparts::ReadingTiles;
                    QLabel *numbers[4];
                    const auto spanTip = tr("Lowest, mean and highest reading of the shown range.");
                    numbers[0] = tiles->add(tr("CPU now"));
                    numbers[1] = tiles->add(tr("CPU low · mean · high"), nullptr, spanTip);
                    numbers[2] = tiles->add(tr("GPU low · mean · high"), nullptr, spanTip);
                    numbers[3] = tiles->add(tr("GPU now"), nullptr, tr("The EC's reading while the graphics processor is awake. It is not woken for this chart."));
                    temperatureSummary_ = [this, a = numbers[0], b = numbers[1], c = numbers[2], d = numbers[3]] {
                        const auto now = [this](bool cpu) {
                            const auto value = temperaturePlot_->latest(cpu);
                            return value ? pageparts::figure(QStringLiteral("%1 °C").arg(qRound(*value))) : QStringLiteral("—");
                        };
                        const auto span = [this](bool cpu) {
                            const auto s = temperaturePlot_->span(cpu);
                            return s ? QStringLiteral("%1 · %2 · %3°").arg(qRound(s->low)).arg(qRound(s->mean)).arg(qRound(s->high)) : QStringLiteral("—");
                        };
                        a->setText(now(true)); b->setText(span(true)); c->setText(span(false)); d->setText(now(false));
                    };
                    chartLayout->addWidget(tiles);
                    auto *card = new QGroupBox(tr("Temperatures"));
                    glyphs::title(card, "temp");
                    auto *inside = new QVBoxLayout(card);
                    inside->addWidget(temperaturePlot_, 1);
                    chartLayout->addWidget(card, 1);
                    // The range in the middle under the chart, as one choice.
                    auto *range = pageparts::rail({});
                    range->setAccessibleName(tr("Monitoring time range"));
                    auto *choice = new QButtonGroup(range);
                    for (const int minutes : {1, 5, 15, 30, 60}) {
                        auto *key = new QPushButton(tr("%1 min").arg(minutes));
                        key->setObjectName(QStringLiteral("segmentKey"));
                        key->setCheckable(true);
                        key->setAutoDefault(false);
                        choice->addButton(key, minutes);
                        range->layout()->addWidget(key);
                    }
                    (choice->button(wanted) ? choice->button(wanted) : choice->button(5))->setChecked(true);
                    temperaturePlot_->setRangeMinutes(choice->checkedId());
                    connect(choice, &QButtonGroup::idClicked, this, [this](int minutes) {
                        temperaturePlot_->setRangeMinutes(minutes);
                        temperatureSummary_();
                        QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"))
                            .setValue(QStringLiteral("ui/home_plot_minutes"), minutes);
                    });
                    chartLayout->addWidget(range, 0, Qt::AlignHCenter);
                }
                temperatureSummary_();
                plotPanel->show();  // beside Home, not in front of it: the pages stay usable while it runs
                plotPanel->raise();
                plotPanel->activateWindow();
                if (!monitorTimer_) {
                    monitorTimer_ = new QTimer(this);
                    refreshrate::follow(monitorTimer_, refreshrate::Group::Home, refreshrate::HOME_MS);
                    connect(monitorTimer_, &QTimer::timeout, this, [this] {
                        if (!monitorVisible()) {
                            monitorTimer_->stop();
                            if (!onscreen::visible(this)) {
                                liveContext_.reset();
                                if (livePhase_ == LivePhase::WaitingForTelemetry) livePhase_ = LivePhase::Idle;
                                if (!keepEcStream()) stopEcStream();
                            }
                            return;
                        }
                        if (!onscreen::visible(this)) refreshLive();
                    });
                }
                if (!liveContext_) liveContext_ = std::make_shared<QObject>();
                monitorTimer_->start();
                refreshLive();
            });
        }
        auto *reorder=panelMenu->addAction(tr("Reorder panels…"));
        connect(reorder,&QAction::triggered,this,[this,order,panels,scroll,arrange,orderKey,defaultOrder] {
            QDialog dialog(this); dialog.setObjectName(QStringLiteral("reorderDashboardPanels")); dialog.setWindowTitle(tr("Reorder dashboard panels"));
            auto *v=new QVBoxLayout(&dialog); auto *list=new QListWidget; v->addWidget(list);
            for (const auto &id : *order) for (const auto &entry : panels) if (entry.first==id && entry.second) {
                const auto *group=qobject_cast<QGroupBox *>(entry.second);
                const auto label = group ? group->title() : (id == QLatin1String("power") ? tr("Power Profile") : tr("Device"));
                auto *item = new QListWidgetItem(label, list);
                item->setData(Qt::UserRole, id);
            }
            auto *row=new QHBoxLayout; auto *up=new QPushButton(tr("Move up")); auto *down=new QPushButton(tr("Move down")); row->addWidget(up); row->addWidget(down); v->addLayout(row);
            auto move=[list](int delta) { const int i=list->currentRow(), j=i+delta; if(i<0||j<0||j>=list->count()) return; auto *item=list->takeItem(i); list->insertItem(j,item); list->setCurrentRow(j); };
            connect(up,&QPushButton::clicked,&dialog,[move]{move(-1);}); connect(down,&QPushButton::clicked,&dialog,[move]{move(1);});
            auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel); v->addWidget(buttons);
            connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept); connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
            if(dialog.exec()!=QDialog::Accepted)return;
            order->clear(); for(int i=0;i<list->count();++i) order->append(list->item(i)->data(Qt::UserRole).toString());
            QSettings s(QSettings::IniFormat,QSettings::UserScope,QStringLiteral("centurion"),QStringLiteral("gui")); for (const auto &id : defaultOrder) if (!order->contains(id)) order->append(id);
            s.setValue(orderKey,*order);
            arrange(scroll->viewport()->width());
        });
        auto *reset=panelMenu->addAction(tr("Reset dashboard layout"));
        connect(reset,&QAction::triggered,this,[=] {
            *order=defaultOrder;
            QSettings s(QSettings::IniFormat,QSettings::UserScope,QStringLiteral("centurion"),QStringLiteral("gui")); s.remove(orderKey);
            liveAction->setChecked(true);
            if (hardwareAction) hardwareAction->setChecked(true);
            if (detailTabs) detailTabs->setCurrentIndex(0);
            arrange(scroll->viewport()->width());
        });
        if (experimental) {  // beside the tabs, across from Preferences
            for (const auto &[key, corner] : {std::pair(preferencesButton, Qt::TopLeftCorner), std::pair(dashboardMenu, Qt::TopRightCorner)}) {
                const bool left = corner == Qt::TopLeftCorner;
                auto *host = new pageparts::Wing;
                auto *h = host->row();
                h->setContentsMargins(0, 0, 0, theme::GAP_XS);
                if (!left) h->addStretch(1);
                h->addWidget(key, 0, Qt::AlignVCenter);
                // Profile and device feedback stays visible on either tab, and in no row of its own: that would be empty
                // most of the time.
                if (left && dev) h->addWidget(status_, 1, Qt::AlignVCenter);
                else if (left) h->addStretch(1);
                if (left && sceneStatus_) h->addWidget(sceneStatus_, 0, Qt::AlignVCenter);
                detailTabs->setCornerWidget(host, corner);
            }
        } else {
            root->addWidget(dashboardMenu,0,Qt::AlignRight);
        }
        scroll->reflow=arrange;
        arrange(scroll->viewport()->width());
        root->addWidget(scroll, 1);
    }
    if (!dev) root->addWidget(status_);
    statusTimer_ = new QTimer(this);
    statusTimer_->setSingleShot(true);
    connect(statusTimer_, &QTimer::timeout, status_, [this] { status_->clear(); status_->setToolTip(QString()); });

    if (!theme::experimentalEnabled())
        root->addWidget(muted(tr("Per-component limits and undervolt curves live in the other tabs. "
                                 "Firmware Attributes only accepts writes while the profile is Custom.")));

    group_ = new QButtonGroup(this);
    group_->setExclusive(true);
    connect(group_, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *b) {
        applyProfile(b->property("profile").toString());
    });

    rebuild();

    // Profile changes arrive as sysfs notifications (Fn+Q, scenes, helpers): no polling.
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, [this] {
        ++fwLimitsGen_;
        fwLimits_.clear();
        fwLimitsAt_ = std::numeric_limits<qint64>::min() / 2;
        limiterText_.clear();
        if (limiter_) limiter_->hide();
        refreshSelection();
    });
    connect(&operations::events(), &operations::Events::changed, this, [this] {
        const bool searching = privileged::coSearchActive();
        for (auto *button : std::as_const(buttons_)) button->setEnabled(!applying_ && !searching);
        if (charge_) charge_->setEnabled(!searching);
        if (chargeLimit_) chargeLimit_->setEnabled(!searching);
        if (chargeBehaviour_) chargeBehaviour_->setEnabled(!searching);
        if (gpuMode_) gpuMode_->setEnabled(!searching && gpuMode_->property("modeAvailable").toBool()
                                           && !gpuMode_->property("writePending").toBool());
    });
    // Live readings only while the tab is on screen: hidden in the tray the
    // app used to wake at every tick just to find out it had nothing to do.
    live_ = new QTimer(this);
    refreshrate::follow(live_, refreshrate::Group::Home, refreshrate::HOME_MS);
    connect(live_, &QTimer::timeout, this, &HomeTab::refreshLive);
    pause_ = new onscreen::PollPause(this, [this] {
        live_->stop();
        // Without silent access a restart would ask for the password again.
        if (silentAccess() && !keepEcStream()) stopEcStream();
        updateCameraDemand();
    }, [this] { if (isVisible()) { startLive(); updateCameraDemand(); } });
    QDBusConnection::systemBus().connect(QStringLiteral("org.freedesktop.login1"),
        QStringLiteral("/org/freedesktop/login1"), QStringLiteral("org.freedesktop.login1.Manager"),
        QStringLiteral("PrepareForSleep"), this, SLOT(onCameraPrepareForSleep(bool)));
    readWhenShown();
}

void HomeTab::readWhenShown() {
    onscreen::whenShown(this, [this] { refreshLive(); });
}

// ── Hardware box ────────────────────────────────────────────────────────────

QGroupBox *HomeTab::buildHardwareBox() {
    auto *box = new QGroupBox(tr("Hardware"));
    box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    QGridLayout *g = nullptr, *second = nullptr;
    if (theme::experimentalEnabled()) {  // two columns of facts: one list left two thirds of the card empty
        auto *outer = new QVBoxLayout(box);
        outer->setContentsMargins(0, theme::GAP_XS, 0, 0);
        auto *columnBox = new experimentalui::ColumnBox(theme::GAP_M, true);
        outer->addWidget(columnBox);
        g = columnBox->addColumn(tr("Computer"), "table");
        second = columnBox->addColumn(tr("Processor and memory"), "chip");
    } else {
        g = new QGridLayout(box);
        g->setContentsMargins(6, 2, 6, 4);
        g->setHorizontalSpacing(10);
        g->setVerticalSpacing(6);
    }

    int row = 0;
    auto add = [&](const QString &k, const std::optional<QString> &v, QLabel **keyOut = nullptr, QLabel **valOut = nullptr) {
        if (!v) return;
        auto *key = muted(k);
        key->setWordWrap(false);  // "EC Firmware" / "GPU mode" broke over two lines
        auto *val = new QLabel(*v);
        val->setWordWrap(true);
        g->addWidget(key, row, 0, theme::experimentalEnabled() ? Qt::AlignVCenter : Qt::AlignTop);
        g->addWidget(val, row, 1);
        if (keyOut) *keyOut = key;
        if (valOut) *valOut = val;
        ++row;
    };
    {
        QLabel *sysKey = nullptr, *sysVal = nullptr;
        add(tr("System"), sysinfo::systemInfo(), &sysKey, &sysVal);
        if (sysVal) {
            g->setAlignment(sysKey, Qt::AlignLeft | Qt::AlignVCenter);  // level with the value beside the buttons
            // What the firmware reports about itself (series, WMI interfaces, capability list).
            auto *w = new QWidget;
            auto *h = new QHBoxLayout(w);
            h->setContentsMargins(0, 0, 0, 0);
            g->removeWidget(sysVal);
            h->addWidget(sysVal, 1);
            auto *btn = new QPushButton(tr("Device info…"));
            btn->setToolTip(tr("Model series, firmware interfaces and the capability list this machine reports (read-only).\n"
                            "Useful when reporting how Centurion behaves on another model."));
            connect(btn, &QPushButton::clicked, this, [this] { (new DeviceInfoDialog(helperPath(), this))->show(); });
            h->addWidget(btn);
            if (BootLogoDialog::available()) {
                auto *logo = new QPushButton(tr("Boot logo…"));
                logo->setToolTip(tr("Replace the Lenovo logo shown at power-on with a picture of your own."));
                connect(logo, &QPushButton::clicked, this, [this] { (new BootLogoDialog(this))->show(); });
                h->addWidget(logo);
            }
            auto *wiz = new QPushButton(tr("Setup wizard…"));
            wiz->setToolTip(tr("Set up backups, scenes, game launch and health alerts."));
            connect(wiz, &QPushButton::clicked, this, &HomeTab::setupWizardRequested);
            h->addWidget(wiz);
            auto *news = new QPushButton(tr("What's new…"));
            news->setToolTip(tr("Recent improvements, and the approvals to renew after an update."));
            connect(news, &QPushButton::clicked, this, &HomeTab::whatsNewRequested);
            h->addWidget(news);
            g->addWidget(w, row - 1, 1);
        }
    }
    add(tr("Kernel"), sysinfo::kernel());
    const auto firmware = [&] {
        add(tr("GPU mode"), sysinfo::gpuMode());
        add("BIOS", sysinfo::biosInfo());
        add(tr("EC Firmware"), sysinfo::dmiClean("ec_firmware_release"));
    };
    if (!second) add("CPU", sysinfo::cpuModel());
    add(tr("GPU"), QStringLiteral("…"), &gpuHwKey_, &gpuHwValue_);
    if (second) {
        firmware();
        g = second;
        add("CPU", sysinfo::cpuModel());
    }
    {
        QLabel *memKey = nullptr, *memVal = nullptr;
        add(tr("Memory"), sysinfo::ramTotal(), &memKey, &memVal);
        if (memVal) {
            g->setAlignment(memKey, Qt::AlignLeft | Qt::AlignVCenter);
            // Replace the plain value with value + a "Timings…" link to the SPD view.
            auto *w = new QWidget;
            auto *h = new QHBoxLayout(w);
            h->setContentsMargins(0, 0, 0, 0);
            g->removeWidget(memVal);
            h->addWidget(memVal, 1);
            auto *btn = new QPushButton(tr("Timings…"));
            btn->setToolTip(tr("Show each module's JEDEC timings from its SPD chip (read-only)."));
            connect(btn, &QPushButton::clicked, this, [this] { (new MemoryDialog(helperPath(), this))->show(); });
            h->addWidget(btn);
            g->addWidget(w, row - 1, 1);
        }
    }
    if (theme::experimentalEnabled() && handler_) add(tr("Profile driver"), handler_->name);
    add(tr("Scheduler"), sysinfo::schedulerSummary());
    add(tr("CPU layout"), sysinfo::cpuLayout());
    add(tr("CPU power"), sysinfo::cpuPowerSummary());
    add(tr("Memory policy"), sysinfo::memoryPolicy());
    if (!second) firmware();
    g->setColumnStretch(1, 1);
    if (!theme::experimentalEnabled()) g->setRowStretch(row, 1);

    if (auto m = nvidiaProcModel()) {
        gpuHwValue_->setText(*m);
    } else {  // no NVIDIA driver loaded: nothing to name without waking hardware
        gpuHwKey_->hide();
        gpuHwValue_->hide();
    }
    return box;
}

// ── Live box ────────────────────────────────────────────────────────────────

// ── processor cards ─────────────────────────────────────────────────────────

void HomeTab::buildProcessorCards() {
    using Series = livetiles::Sparkline::Series;
    const auto hidden = [](QLabel *l) { l->hide(); return l; };
    cpuCard_ = new livetiles::SensorCard(tr("Processor"), "chip", Series::Cpu, new QLabel(QStringLiteral("—")));
    cpuCard_->setObjectName(QStringLiteral("homeCpuCard"));
    cpuCard_->trace()->setLimits(90, 97);
    if (sysinfo::isAmd()) cpuCard_->setRyzen();  // Intel and others keep the blue
    cpuCard_->setSubtitle(sysinfo::cpuModel().value_or(QString()));
    if (dgpuRuntimeStatus_.isEmpty()) return;  // no NVIDIA dGPU: its card would stay empty
    gpuCard_ = new livetiles::SensorCard(tr("Graphics"), "gpu", Series::Gpu, new QLabel(QStringLiteral("—")));
    gpuCard_->setObjectName(QStringLiteral("homeGpuCard"));
    cpuCard_->setPeer(gpuCard_);
    gpuCard_->setPeer(cpuCard_);
    gpuLiveKey_ = new QLabel(QStringLiteral("NVIDIA"));
    gpuLiveValue_ = hidden(new QLabel);
    gpuLiveDetail_ = new QLabel;
    gpuCard_->setSubtitle(nvidiaProcModel().value_or(QString()));
    gpuCard_->addRow(gpuLiveKey_, gpuLiveValue_, gpuLiveDetail_);
    // The other wing: which card drives the screen. Read once with the page, as in the hardware list.
    if (const auto mode = sysinfo::gpuMode()) {
        const bool hybrid = mode->startsWith(QLatin1String("Hybrid"));
        auto *name = new QLabel(tr("Mode")), *value = new QLabel(hybrid ? tr("Hybrid") : tr("dGPU")), *facts = new QLabel;
        gpuCard_->addRow(name, value, facts);
        gpuCard_->setDetail(facts, hybrid ? tr("iGPU + NVIDIA") : tr("MUX · iGPU off"));
    }
    gpuSpark_ = gpuCard_->trace();
    gpuSpark_->setLimits(80, 87);
}

HomeTab::CcdRow &HomeTab::ccdRow(const QString &name) {
    auto it = ccdRows_.find(name);
    if (it == ccdRows_.end()) {
        it = ccdRows_.insert(name, {new QLabel(name), new QLabel(QStringLiteral("—")), new QLabel});
        cpuCard_->addRow(it->name, it->temp, it->detail);
    }
    return *it;
}

void HomeTab::showReading(const LiveRow &live, const QString &text) {
    if (live.show) { live.show(text); return; }
    // Nothing plugged in needs no tile.
    if (live.detail && !live.metric && text == QLatin1String("none")) { live.value->hide(); return; }
    if (text != QStringLiteral("—")) { live.key->show(); live.value->show(); }
    if (!live.detail) {
        if (live.value->text() != text) live.value->setText(text);
        return;
    }
    auto [big, rest] = livetiles::headline(text, live.unit, live.largest);
    // "package 29.8 W": the number stands alone, its source goes to the line below.
    static const QRegularExpression named(QStringLiteral("^([^\\d\\s-][^\\d]*?)\\s+(-?\\d[\\d.,]*\\s*\\S+)$"));
    if (const auto m = named.match(big); m.hasMatch()) {
        big = m.captured(2);
        rest = rest.isEmpty() ? m.captured(1) : m.captured(1) + QStringLiteral("  ·  ") + rest;
    }
    if (live.metric == sysinfo::PresentationMetric::PackagePower) {
        // The kernel's names of the counters.
        static const QRegularExpression package(QStringLiteral("\\bpackage\\b")), core(QStringLiteral("\\bcore\\b"));
        rest.replace(package, tr("package")).replace(core, tr("core"));
    }
    if (live.metric == sysinfo::PresentationMetric::Battery && batteryRing_) {
        static const QRegularExpression percent(QStringLiteral("(\\d+)\\s*%"));
        const auto m = percent.match(big);
        batteryRing_->setValue(m.hasMatch() ? std::optional(m.captured(1).toDouble() / 100) : std::nullopt, m.captured(1));
    }
    live.value->setText(big);
    if (auto *card = live.metric == sysinfo::PresentationMetric::PackagePower ? cpuCard_
                     : live.metric == sysinfo::PresentationMetric::Igpu ? gpuCard_ : nullptr; card && live.detail->parentWidget() == card) {
        card->setDetail(live.detail, QString(rest).replace(QStringLiteral("  ·  "), QStringLiteral(" · ")));
        return;
    }
    live.detail->setToolTip(rest);  // the line is cut where the tile is narrow
    // The voltage of a resting battery stays in the tooltip: with it the line does not fit its tile.
    static const QRegularExpression volts(QStringLiteral("\\s*·\\s*\\d+\\.\\d+V$"));
    if (live.metric == sysinfo::PresentationMetric::Battery) rest.remove(volts);
    live.detail->setText(rest);
    live.detail->setVisible(!rest.isEmpty());
}

QGroupBox *HomeTab::buildLiveBox() {
    auto *box = new QGroupBox(tr("Live"));
    box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto *outer = new QVBoxLayout(box);
    if (theme::experimentalEnabled()) outer->setContentsMargins(0, 0, 0, 0);
    else outer->setContentsMargins(6, 2, 6, 4);
#ifndef CENTURION_HOME_TEST
    auto *sceneStatus=theme::experimentalEnabled() ? new pageparts::Reading : new QLabel;
    sceneStatus->setParent(box);
    sceneStatus->setTextFormat(Qt::PlainText);
    sceneStatus->setWordWrap(true);
    auto *sceneTimer=new QTimer(sceneStatus);
    auto updateScene=[this,sceneStatus,sceneTimer] {
        // Nobody can see it: stop, do not just skip. whenShown() below starts it again.
        if (!onscreen::visible(this)) { sceneTimer->stop(); return; }
        if (!sceneTimer->isActive()) sceneTimer->start(3000);
        QStringList state;
        const auto active=scenes::activeScene();
        // The top bar names the active scene; here only what needs a look.
        if (!active.isEmpty() && !theme::experimentalEnabled()) state<<tr("Scene · %1").arg(active);
        if (scenes::activeScenePartial()) state<<tr("Partial apply");
        if (!scenes::bootGuardReason().isEmpty()) state<<tr("Boot presets paused");
        if (!scenes::loginGuardReason().isEmpty()) state<<tr("Automatic scenes paused");
        sceneStatus->setText(state.join(theme::experimentalEnabled() ? "  ·  " : "   /   "));
        sceneStatus->setVisible(!state.isEmpty());
    };
    connect(sceneTimer,&QTimer::timeout,sceneStatus,updateScene);
    onscreen::whenShown(this,updateScene);
    if (theme::experimentalEnabled()) sceneStatus_ = sceneStatus;  // goes beside the tabs of the device cards
    else outer->addWidget(sceneStatus);
#endif
    auto *tiles = new livetiles::TileGrid;
    outer->addWidget(tiles, 1);

    using Metric = sysinfo::PresentationMetric;
    // unit/largest: the number the tile's trace follows (first, or largest, value with that unit);
    // warn/danger: where the trace changes colour. No unit = no trace.
    struct Spec { QString name; std::function<sysinfo::Opt()> getter; std::optional<Metric> metric;
                  QString unit; bool largest; double warn, danger; const char *glyph = "chip"; };
    const double off = std::numeric_limits<double>::infinity();
    const QString C = QStringLiteral("°C"), W = QStringLiteral("W");
    QList<Spec> spec{
        {tr("CPU Temp"), sysinfo::cpuTemp, Metric::CpuTemp, C, false, 90, 97}, {tr("GPU"), nullptr, {}, C, false, 80, 87},
        {tr("iGPU"), sysinfo::igpu, Metric::Igpu, C, false, 90, 100, "gpu"},
        {tr("Fans"), sysinfo::fans, Metric::Fans, QStringLiteral("RPM"), true, off, off, "fan"},
        {tr("Storage"), sysinfo::storage, Metric::Storage, C, true, 70, 80, "disk"},
        {tr("Memory"), sysinfo::memoryTemps, {}, C, true, 55, 70, "memory"},
        {tr("Power"), sysinfo::power, Metric::Power, W, false, off, off, "power"},
        {tr("CPU Power"), sysinfo::cpuPackagePower, Metric::PackagePower, W, false, off, off}, {tr("CPU Power by CCD"), sysinfo::ccdPowerSummary, {}, {}, false, off, off},
        {tr("USB-C in"), sysinfo::usbcInputs, {}, {}, false, off, off, "plug"},
        {tr("Battery"), sysinfo::battery, Metric::Battery, W, false, off, off, "battery"}};
    const bool cards = theme::experimentalEnabled();
    if (cards) {
        // Power in the middle: temperatures at both sides of it, the fans and the battery at the ends.
        const auto at = [&](Metric m) { return std::find_if(spec.begin(), spec.end(), [m](const Spec &s) { return s.metric == m; }); };
        std::iter_swap(at(Metric::Power), at(Metric::Storage) + 1);
        probeDgpu();
        buildProcessorCards();
    }
    for (const auto &s : std::as_const(spec)) {
        if (cards && !s.getter) continue;
        if (cards && s.metric == Metric::CpuTemp) {
            // "68 °C · CCD1 62°C · CCD2 55°C": the sensors count the dies from 1, every page here from 0.
            auto *value = new QLabel(cpuCard_);
            value->hide();
            liveRows_.append({value, value, s.getter, s.metric, cpuCard_->trace(), s.unit, s.largest, nullptr, [this](const QString &text) {
                QSet<QString> seen;
                const auto parts = text.split(QStringLiteral("  ·  "));
                cpuCard_->dial()->setReading(parts.first());
                static const QRegularExpression named(QStringLiteral("^(.*?)\\s*(-?\\d+)\\s*°C$")), die(QStringLiteral("^CCD(\\d+)$"));
                for (qsizetype i = 1; i < parts.size(); ++i) {
                    const auto m = named.match(parts.at(i));
                    if (!m.hasMatch()) continue;
                    const auto ccd = die.match(m.captured(1));
                    const QString name = ccd.hasMatch() ? QStringLiteral("CCD%1").arg(ccd.captured(1).toInt() - 1) : m.captured(1);
                    seen.insert(name);
                    ccdRow(name).temp->setText(m.captured(2) + QStringLiteral(" °C"));
                }
                // A sensor that is gone must not leave its last temperature behind.
                for (auto it = ccdRows_.begin(); it != ccdRows_.end(); ++it)
                    if (!seen.contains(it.key())) it->temp->setText(QStringLiteral("—"));
            }});
            continue;
        }
        if (cards && s.getter && s.unit.isEmpty() && s.name == tr("CPU Power by CCD")) {
            auto *value = new QLabel(cpuCard_);
            value->hide();
            liveRows_.append({value, value, s.getter, s.metric, nullptr, {}, false, nullptr, [this](const QString &text) {
                QSet<QString> seen;
                for (const QString &line : text.split(QLatin1Char('\n')))
                    if (line.startsWith(QLatin1String("CCD"))) {
                        const QString name = line.section(QStringLiteral(" · "), 0, 0);
                        seen.insert(name);
                        cpuCard_->setDetail(ccdRow(name).detail, line.section(QStringLiteral(" · "), 1));
                    }
                for (auto it = ccdRows_.begin(); it != ccdRows_.end(); ++it)
                    if (!seen.contains(it.key())) cpuCard_->setDetail(it->detail, QString());
            }});
            continue;
        }
        if (cards) {
            const bool inCard = s.metric == Metric::PackagePower || (s.metric == Metric::Igpu && gpuCard_);
            auto *key = new QLabel(s.name), *val = new QLabel(QStringLiteral("—"));
            QLabel *detail = inCard ? new QLabel : new livetiles::FactLine;
            val->hide();
            livetiles::Sparkline *spark = nullptr;
            const bool cpuRow = s.metric == Metric::PackagePower, gpuRow = s.metric == Metric::Igpu && gpuCard_;
            if (cpuRow || gpuRow) {
                key->hide();
                detail->hide();
                (cpuRow ? cpuCard_ : gpuCard_)->addRow(key, val, detail);
            } else {
                key->setProperty("role", "muted");
                spark = tiles->add(key, val, detail, QString::fromLatin1(s.glyph));
                if (s.metric == Metric::Battery) batteryRing_ = tiles->addRing(val, theme::OK);
                spark->setLimits(s.warn, s.danger);
                spark->setScale(s.unit == C ? 10 : s.unit == W ? 10 : 500);
            }
            liveRows_.append({key, val, s.getter, s.metric, spark, s.unit, s.largest, detail, {}});
            continue;
        }
        if (!s.getter) {  // dGPU: sysfs state + EC temperature, see refreshGpuLive()
            gpuLiveKey_ = muted(s.name);
            gpuLiveValue_ = new QLabel;
            gpuLiveValue_->hide();
            gpuSpark_ = tiles->add(gpuLiveKey_, gpuLiveValue_);
            gpuSpark_->setSeries(livetiles::Sparkline::Series::Gpu);
            gpuSpark_->setLimits(s.warn, s.danger);
            continue;
        }
        // Do not probe hardware while constructing the Home page.
        auto *key = muted(s.name);
        auto *val = new QLabel(QStringLiteral("—"));
        val->hide();
        auto *spark = tiles->add(key, val);
        if (s.metric == Metric::CpuTemp) spark->setSeries(livetiles::Sparkline::Series::Cpu);
        spark->setLimits(s.warn, s.danger);
        liveRows_.append({key, val, s.getter, s.metric, spark, s.unit, s.largest, nullptr, {}});
    }
    // EC-side readings from the legion-ec-sensors stream. The fan tile is only for
    // machines / kernels with no fan hwmon; the charger tile only ever shows a warning.
    ecFansWanted_ = false; // resolved by the first asynchronous fan sample
    ecFansKey_ = muted(tr("Fans (EC)"));
    ecFansValue_ = new QLabel;
    chargerKey_ = muted(tr("Charger"));
    chargerValue_ = new QLabel;
    for (QLabel *l : {ecFansKey_, ecFansValue_, chargerKey_, chargerValue_}) l->hide();
    tiles->add(ecFansKey_, ecFansValue_, nullptr, cards ? QStringLiteral("fan") : QString());
    tiles->add(chargerKey_, chargerValue_, nullptr, cards ? QStringLiteral("plug") : QString());
    chargerValue_->setTextFormat(Qt::RichText);
    chargerValue_->setProperty("role", "value");  // a warning sentence, not a number
    return box;
}

static QHash<QString, int> firmwareLimits();
// The targets are read again after 15 s. Shown a little longer, so that they do not blink until the next sweep has them.
static constexpr qint64 FW_LIMITS_VALID_MS = 30000;

bool HomeTab::monitorVisible() const {
    return temperaturePlot_ && onscreen::visible(temperaturePlot_);
}

void HomeTab::refreshLive() {
    // A visible modeless monitor is a sensor-only consumer, independent of Home.
    const bool home = !(pause_ && pause_->skip()) && onscreen::visible(this);
    const bool chart = monitorVisible();
    if ((!home && !chart) || !liveContext_ || sleeping_) return;
    const bool sensors = home && livePanel_ && livePanel_->isVisible();
#ifndef CENTURION_HOME_TEST
    if (sensors || chart || !dgpuProbed_) refreshGpuLive();
    checkEcStream();
    if ((sensors || chart) && !dgpuRuntimeStatus_.isEmpty()) startEcStream();
    updateCameraDemand();
#endif
    const bool device = home && hasDeviceRows() && devicePending_ == 0;
    if (device) { refreshFirmwareToggles(); refreshDeviceAsync(); }
    if (livePhase_ != LivePhase::Idle || (!sensors && !chart)) return;  // never stack sweeps

    // Keep the displayed sample until this sweep completes so the labels
    // never flash a placeholder just because the next sample is in flight.
    // The sysfs sweep runs off the GUI thread: battery/charger attributes are
    // ACPI method calls (_BST/_PSR) answered by the EC, and an EC that is busy
    // (fan or profile change in flight) can hold a read for tens to hundreds
    // of ms — which used to stall repaint and input at every poll.
    livePhase_ = LivePhase::WaitingForTelemetry;
    struct PollRow {
        int index;
        std::function<std::optional<QString>()> getter;
        std::optional<sysinfo::PresentationMetric> metric;
        std::optional<QString> text;
        std::optional<sysinfo::PresentationReading> reading;
    };
    QList<PollRow> rows;
    QList<sysinfo::PresentationMetric> requested;
    for (int i = 0; i < liveRows_.size(); ++i) {
        const auto &r = liveRows_.at(i);
        if (!sensors && !(chart && r.metric == sysinfo::PresentationMetric::CpuTemp)) continue;
        rows.append({i, r.getter, r.metric, {}, {}});
        if (r.metric) requested.append(*r.metric);
    }
    QPointer<HomeTab> self(this);
    const qint64 started = monoMs();
    // Firmware attribute reads are WMI calls answered by the EC: off the GUI thread and at most every 15 s.
    const bool readFw = (sensors || chart) && started - fwLimitsAt_ >= 15000;
    const auto fwGen = fwLimitsGen_;
    TelemetryService::instance().request(requested, liveContext_.get(), [self, rows, sensors, chart, started, readFw, fwGen](TelemetryService::Results results) {
        if (!self) return;
        self->livePhase_ = LivePhase::Idle;
        if (!onscreen::visible(self) && !self->monitorVisible()) return;
        self->livePhase_ = LivePhase::ReadingDevices;
        std::weak_ptr<QObject> session = self->liveContext_;
        QThreadPool::globalInstance()->start([self, session, rows, sensors, chart, started, readFw, fwGen, results = std::move(results)]() mutable {
            // Only inspect the weak token here. Holding a strong reference
            // would delay cancellation and risk destroying QObject off-thread.
            QHash<QString, int> fw;
            for (auto &row : rows) {
                if (session.expired()) break;
                if (row.metric) {
                    row.reading = results.value(int(*row.metric));
                    row.text = row.reading->text;
                } else {
                    row.text = row.getter();
                }
            }
            if (readFw && !session.expired()) fw = firmwareLimits();
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, session, rows = std::move(rows), sensors, chart, started, readFw, fwGen, fw] {
                if (!self) return;
                self->livePhase_ = LivePhase::Idle;
                if (session.expired()) {
                    // A different visibility session may have missed its first poll.
                    if (onscreen::visible(self) || self->monitorVisible()) self->refreshLive();
                    return;
                }
                // A sweep that read the hardware before a write started or finished would put the OLD value back
                // in the combo (the next poll corrects it, but the change looked as if it had not been applied).
                if (!onscreen::visible(self) && !self->monitorVisible()) return;
                if (readFw && fwGen == self->fwLimitsGen_) {
                    self->fwLimits_ = fw;
                    self->fwLimitsAt_ = started;
                }
                std::optional<double> limCpuC, limCpuW;
                for (const auto &row : rows) {
                    auto &live = self->liveRows_[row.index];
                    // A valid CPU number already passed the source and age
                    // checks. Text-only readings still need their own check.
                    const auto cpu = row.metric == sysinfo::PresentationMetric::CpuTemp && row.reading
                        ? row.reading->freshCpuTempC() : std::nullopt;
                    const bool fresh = !row.reading || cpu.has_value() || row.reading->fresh();
                    const QString t = fresh && row.text ? *row.text : QStringLiteral("—");
                    if (live.metric == sysinfo::PresentationMetric::Battery) {
                        // Only this label gets a grace period. Keep the original
                        // acquisition time, suspend offset and battery identity.
                        if (row.reading && t != QStringLiteral("—")) {
                            self->batteryDisplay_ = row.reading;
                            self->batteryDisplay_->ttl = telemetry::Tick(BATTERY_DISPLAY_GRACE_MS);
                        } else if (self->batteryDisplay_ && self->batteryDisplay_->fresh()) {
                            continue;
                        } else {
                            self->batteryDisplay_.reset();
                        }
                    }
                    self->showReading(live, t);
                    if (!live.unit.isEmpty()) {
                        std::optional<double> n;
                        if (live.metric == sysinfo::PresentationMetric::CpuTemp) {
                            n = cpu;
                            limCpuC = n;
                        } else if (fresh && row.reading) {
                            const auto &r = *row.reading;
                            using M = sysinfo::PresentationMetric;
                            if (live.metric == M::PackagePower) n = r.packageWatts;
                            else if (live.metric == M::Battery) {
                                if (r.values.contains(QStringLiteral("battery_power_w"))) n = r.values.value(QStringLiteral("battery_power_w"));
                            } else if (live.metric == M::Igpu) {
                                if (r.values.contains(QStringLiteral("igpu_temp_c"))) n = r.values.value(QStringLiteral("igpu_temp_c"));
                            } else if (live.metric == M::Fans || live.metric == M::Storage) {
                                for (const auto &m : r.metrics)
                                    if (m.unit == (live.metric == M::Fans ? sysinfo::MetricUnit::Rpm : sysinfo::MetricUnit::Celsius))
                                        n = std::max(n.value_or(m.value), m.value);
                            } else if (live.metric == M::Power && !r.metrics.isEmpty()) {
                                // Keep the displayed first rail; a change of identity breaks the trace.
                                const auto &m = r.metrics.first();
                                const QString identity = m.device + QLatin1Char('/') + m.source;
                                if (live.spark) live.spark->setToolTip(tr("Power rail: %1 (not total system power)").arg(m.key));
                                if (live.spark && live.spark->property("rail").toString() != identity) {
                                    live.spark->push(std::nullopt);
                                    live.spark->setProperty("rail", identity);
                                }
                                n = m.value;
                            }
                        } else if (!row.reading && t != QStringLiteral("—")) {
                            n = livetiles::number(t, live.unit, live.largest);
                        }
                        if (live.spark) {
                            live.spark->setStep(refreshrate::ms(refreshrate::Group::Home, refreshrate::HOME_MS));
                            live.spark->push(n, row.reading ? std::optional<qint64>(row.reading->captured.count()) : std::nullopt);
                        }
                        if (live.metric == sysinfo::PresentationMetric::PackagePower) limCpuW = n;
                    }
                    if (live.metric == sysinfo::PresentationMetric::Fans && row.reading) {
                        const auto &r = *row.reading;
                        if (fresh || r.quality == telemetry::Quality::Unavailable) {
                            self->ecFansWanted_ = !r.text.has_value();
                            if (!self->ecFansWanted_) { self->ecFansKey_->hide(); self->ecFansValue_->hide(); }
                        }
                    }
                }
                const bool slow = monoMs() - started >= 6000;
                if (slow) {
                    limCpuC.reset();
                    limCpuW.reset();
                }
                const auto limit = [&](const char *key) {
                    const int v = self->fwLimits_.value(QString::fromLatin1(key));
                    return v > 0 && monoMs() - self->fwLimitsAt_ < FW_LIMITS_VALID_MS ? std::optional<double>(v) : std::nullopt;
                };
                if (self->cpuCard_ && sensors) {
                    self->cpuCard_->dial()->setLimit(limit("cpu_temp"));
                    self->cpuCard_->dial()->setValue(limCpuC);
                }
                if (self->gpuCard_) self->gpuCard_->dial()->setLimit(limit("gpu_temp"));
                self->updateLimiter(limCpuC, limCpuW);
                const bool shown = chart && self->monitorVisible();
                if (shown || (sensors && theme::experimentalEnabled())) {
                    auto cpu = limCpuC;
                    // An EC temperature is real only while the dGPU is awake and
                    // the last EC sample is recent. No NVML request is introduced.
                    std::optional<double> gpu;
                    if (self->ecGpuTemp_ > 0 && self->ecFresh() &&
                        self->gpuRuntimeActive_)
                        gpu = self->ecGpuTemp_;
                    if (slow) gpu.reset();
                    // Read for the cards anyway: kept, so the chart has a past when it is opened.
                    if (self->temperaturePlot_) self->temperaturePlot_->append(cpu, gpu);
                    else {
                        if (!self->temperatureLog_) self->temperatureLog_ = std::make_shared<experimentalui::TemperatureLog>();
                        self->temperatureLog_->append(cpu, gpu);
                    }
                    if (shown && self->temperatureSummary_) self->temperatureSummary_();
                }
            }, Qt::QueuedConnection);
        });
    });
}

// The firmware's temperature targets and CPU sustained power limit (lenovo-wmi-other).
// World-readable sysfs, but each read is a WMI call: worker thread only.
static QHash<QString, int> firmwareLimits() {
#ifdef CENTURION_HOME_TEST
    extern std::function<QHash<QString, int>()> testFirmware;
    return testFirmware();
#endif
    QHash<QString, int> out;
    const QString base = qEnvironmentVariableIsSet("CENTURION_FWATTR_BASE")
        ? qEnvironmentVariable("CENTURION_FWATTR_BASE") : QStringLiteral("/sys/class/firmware-attributes");
    for (const QString &dev : QDir(base).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        for (const char *name : {"cpu_temp", "gpu_temp", "ppt_pl1_spl"}) {
            const QString key = QString::fromLatin1(name);
            if (out.contains(key)) continue;
            bool ok = false;
            const int v = pp::readText(base + '/' + dev + QStringLiteral("/attributes/") + key + QStringLiteral("/current_value"))
                              .value_or(QString()).toInt(&ok);
            if (ok && v > 0) out.insert(key, v);
        }
    }
    return out;
}

// The live sweep reads the targets only while Home or its chart is on screen. A fixed fan speed needs them all the
// time: read well before the guard would call them too old, so that no check falls into a gap.
void HomeTab::refreshGuardLimits() {
    if (sleeping_ || guardLimitsBusy_ || monoMs() - fwLimitsAt_ < 9000) return;
    guardLimitsBusy_ = true;
    const auto started = monoMs();
    const auto gen = fwLimitsGen_;
    QPointer<HomeTab> self(this);
    QThreadPool::globalInstance()->start([self, started, gen] {
        const auto fw = firmwareLimits();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, started, gen, fw] {
            if (!self) return;
            self->guardLimitsBusy_ = false;
            if (gen != self->fwLimitsGen_ || started < self->fwLimitsAt_) return;
            self->fwLimits_ = fw;
            self->fwLimitsAt_ = started;
        }, Qt::QueuedConnection);
    });
}

QString HomeTab::limiterText() const {
    const auto age = sysinfo::presentationClock() - limiterAt_;
    return isVisible() && age >= telemetry::Tick::zero() && age < telemetry::Tick(2 * refreshrate::ms(refreshrate::Group::Home, refreshrate::HOME_MS))
        ? limiterText_ : QString();
}

void HomeTab::updateLimiter(std::optional<double> cpuC, std::optional<double> cpuW) {
    // Proximity is not hardware throttling. Report only comparisons we have
    // actually measured, with no assertion that an unknown rail is below target.
    if (monoMs() - fwLimitsAt_ >= FW_LIMITS_VALID_MS) {
        limiterText_.clear();
        limiterTone_.clear();
        if (limiter_) limiter_->hide();
        return;
    }
    int compared = 0;
    if (cpuC && fwLimits_.contains(QStringLiteral("cpu_temp"))) ++compared;
    if (cpuW && fwLimits_.contains(QStringLiteral("ppt_pl1_spl"))) ++compared;
    if (gpuRuntimeActive_ && ecGpuTemp_ > 0 && ecFresh() && fwLimits_.contains(QStringLiteral("gpu_temp"))) ++compared;
    QStringList hits;
    if (cpuC && fwLimits_.contains(QStringLiteral("cpu_temp")) && *cpuC >= fwLimits_.value(QStringLiteral("cpu_temp")) - 2)
        hits << tr("CPU temperature target %1 °C").arg(fwLimits_.value(QStringLiteral("cpu_temp")));
    if (gpuRuntimeActive_ && ecGpuTemp_ > 0 && ecFresh() && fwLimits_.contains(QStringLiteral("gpu_temp")) &&
        ecGpuTemp_ >= fwLimits_.value(QStringLiteral("gpu_temp")) - 2)
        hits << tr("GPU temperature target %1 °C").arg(fwLimits_.value(QStringLiteral("gpu_temp")));
    if (cpuW && fwLimits_.contains(QStringLiteral("ppt_pl1_spl")) && *cpuW >= 0.95 * fwLimits_.value(QStringLiteral("ppt_pl1_spl")))
        hits << tr("CPU sustained power limit PL1 %1 W").arg(fwLimits_.value(QStringLiteral("ppt_pl1_spl")));
    QString text, tone;
    if (!hits.isEmpty()) { text = tr("Near or above measured firmware targets: %1 (not a throttling diagnosis)").arg(hits.join(QStringLiteral("  ·  "))); tone = QStringLiteral("warn"); }
    else if (compared > 0) { text = tr("Available readings are below their firmware targets; other limits may be unknown."); tone = QStringLiteral("muted"); }
    limiterAt_ = sysinfo::presentationClock();
    limiterText_ = text;
    limiterTone_ = tone;
    if (!limiter_) return;
    if (limiter_->text() != text) limiter_->setText(text);
    if (limiter_->property("tone").toString() != tone) {
        limiter_->setProperty("tone", tone);
        limiter_->style()->unpolish(limiter_);
        limiter_->style()->polish(limiter_);
    }
    limiter_->setVisible(!text.isEmpty());
}

// Reads runtime_status itself: gpuRuntimeActive_ is only refreshed while the tab is visible.
std::optional<int> HomeTab::gpuTempC() const {
    if (ecGpuTemp_ > 0 && ecFresh() && !dgpuRuntimeStatus_.isEmpty()
        && pp::readText(dgpuRuntimeStatus_).value_or(QString()) == QLatin1String("active"))
        return ecGpuTemp_;
    return std::nullopt;
}

HomeTab::RecentTemperature HomeTab::recentTemperature(bool cpu) const {
    RecentTemperature out;
    if (!cpu) if (const auto gpu = gpuTempC()) out.now = *gpu;
    if (!temperatureLog_) return out;
    const qint64 at = temperatureLog_->clock.elapsed();
    for (const auto &sample : temperatureLog_->samples) {
        const auto &value = cpu ? sample.cpu : sample.gpu;
        if (!value || sample.ms < at - 3600000) continue;
        out.highest = std::max(out.highest.value_or(*value), *value);
        if (cpu && at - sample.ms < 60000) out.now = *value;
    }
    return out;
}

void HomeTab::wantGpuTemp() {
#ifndef CENTURION_HOME_TEST
    probeDgpu();
    // Unattended: never raise a password prompt for a non-admin; they get the stream when Home opens.
    if (dgpuRuntimeStatus_.isEmpty() || (!ecStream_ && !silentAccess())) return;
    if (!gpuLease_) {
        gpuLease_ = new QTimer(this);
        gpuLease_->setSingleShot(true);
        gpuLease_->setInterval(10000);
        connect(gpuLease_, &QTimer::timeout, this, [this] { if (!onscreen::visible(this) && !keepEcStream()) stopEcStream(); });
    }
    gpuLease_->start();
    if (!ecStream_) startEcStream();
#endif
}

// Both answer from the charge combo, which applyDevice keeps on the firmware's choice, so the quick panel
// never reads sysfs on the GUI thread.
QStringList HomeTab::chargeTypes() const {
    QStringList out;
    if (!charge_) return out;
    for (int i = 0; i < charge_->count(); ++i) out << charge_->itemData(i).toString();
    return out;
}

QString HomeTab::chargeType() const {
    return charge_ && charge_->currentIndex() >= 0 ? charge_->currentData().toString() : QString();
}

void HomeTab::probeDgpu() {
    const auto now = monoMs();
    if (dgpuProbed_ && now < nextDgpuProbe_) return;
    nextDgpuProbe_ = now + 10000;
    dgpuProbed_ = true;
    const QString pci = nvidiaPciDir();
    const QString path = pci.isEmpty() ? QString() : pci + QStringLiteral("/power/runtime_status");
    const auto identity = pci.isEmpty() ? std::optional<sensorincarnation::Identity>{} : sensorincarnation::identify(QFile::encodeName(pci).constData());
    if (path != dgpuRuntimeStatus_ || identity != dgpuIdentity_) {
        stopEcStream();
        invalidateEc();
        gpuRuntimeActive_ = false;
        dgpuRuntimeStatus_ = path;
        dgpuIdentity_ = identity;
    }
}

void HomeTab::refreshGpuLive() {
    probeDgpu();
    gpuRuntimeActive_ = false;
    if (!gpuLiveValue_ || !gpuLiveKey_) return;
    if (dgpuRuntimeStatus_.isEmpty()) {
        gpuLiveValue_->setText(tr("off / unavailable"));
        if (gpuSpark_) gpuSpark_->push(std::nullopt);
        if (gpuCard_) {
            gpuCard_->dial()->setReading(QStringLiteral("—"));
            gpuCard_->dial()->setValue(std::nullopt);
            gpuCard_->setDetail(gpuLiveDetail_, QString());
        }
        return;
    }
    // sysfs + EC only — the driver is never queried, so this cannot keep the GPU awake.
    const std::optional<QString> raw = pp::readText(dgpuRuntimeStatus_);
    const QString st = raw.value_or(QString());
    QString t;
    std::optional<double> gpuTemp;
    if (!raw && !QFileInfo::exists(QDir::cleanPath(QFileInfo(dgpuRuntimeStatus_).absolutePath() + QStringLiteral("/..")))) {
        // iGPU-only mode / released dGPU: the device left the PCI bus. This used to read as "awake".
        t = tr("off (not on the PCI bus)");
    } else if (st == QLatin1String("suspended")) {
        t = tr("asleep (runtime suspended, ~0 W)");
    } else if (st == QLatin1String("active")) {
        gpuRuntimeActive_ = true;
        if (ecGpuTemp_ > 0 && ecFresh()) gpuTemp = ecGpuTemp_;
        t = gpuTemp ? tr("%1°C  ·  awake").arg(ecGpuTemp_) : tr("awake");
    } else {
        t = st.isEmpty() ? tr("GPU runtime state unavailable") : st;  // suspending / resuming / error
    }
    if (gpuSpark_) {
        gpuSpark_->setStep(refreshrate::ms(refreshrate::Group::Home, refreshrate::HOME_MS));
        gpuSpark_->push(gpuTemp, gpuTemp ? std::optional<qint64>(ecAt_) : std::nullopt);
    }
    if (gpuCard_) {
        gpuCard_->dial()->setReading(gpuTemp ? QStringLiteral("%1 °C").arg(ecGpuTemp_) : QStringLiteral("—"));
        gpuCard_->dial()->setValue(gpuTemp);
        if (gpuRuntimeActive_) t = tr("awake");  // the crest shows the temperature
        // "asleep (runtime suspended, ~0 W)": the word stands in the wing, the rest below it.
        static const QRegularExpression aside(QStringLiteral("^(.*?)\\s*\\((.*)\\)$"));
        const auto m = aside.match(t);
        if (m.hasMatch()) t = m.captured(1);
        gpuCard_->setDetail(gpuLiveDetail_, m.hasMatch() ? m.captured(2).replace(QStringLiteral(", "), QStringLiteral(" · ")) : QString());
    }
    if (gpuLiveValue_->text() != t) gpuLiveValue_->setText(t);
    gpuLiveKey_->show();
    gpuLiveValue_->show();
}

// ── EC sensor stream (root, read-only) ──────────────────────────────────────

HomeTab::~HomeTab() {
    stopCameraStream();
    stopEcStream();
}

// Starts in a row without a result before a sensor stream is left alone.
static constexpr int STREAM_ATTEMPTS = 3;

void HomeTab::startCameraStream() {
    if (cameraStream_ || sleeping_ || !cameraSwitch_ || cameraFailures_ >= STREAM_ATTEMPTS || monoMs() < cameraRetryAt_) return;
    const QString pkexec = privileged::pkexecPath();
    const QString helper = privileged::helperPath(QStringLiteral("legion-ec-sensors"));
    if (pkexec.isEmpty() || !QFileInfo(helper).isExecutable()) return;

    // pkexec's child can run as root. Closing its stdin ends the read-only stream.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    cameraStream_ = p;
    p->setProgram(pkexec);
    p->setArguments({QStringLiteral("--disable-internal-agent"), helper, QStringLiteral("--camera-switch")});
    connect(p, &QProcess::readyReadStandardOutput, this, [this, p] {
        if (cameraStream_ != p) return;
        while (p->canReadLine()) {
            const auto state = QJsonDocument::fromJson(p->readLine()).object().value(QStringLiteral("camera_closed"));
            if (state.isUndefined()) continue;
            const QString text = state.isBool()
                ? (state.toBool() ? tr("Camera blocked") : tr("Camera unblocked"))
                : tr("Unknown");
            const bool changed = cameraBaseline_ && state.isBool() && *cameraBaseline_ != state.toBool();
            cameraBaseline_ = state.isBool() ? std::optional<bool>(state.toBool()) : std::nullopt;
            cameraSwitch_->setText(text);
            if (changed && state.isBool() && cameraNotify_->isChecked())
                Q_EMIT alert(tr("Camera privacy switch"), text);
        }
    });
    QPointer<HomeTab> self(this);
    const auto started = monoMs();
    const auto stopped = [self, p, started] {
        if (self && self->cameraStream_ == p) {
            // One that keeps ending at once is refused or not supported: not again this session.
            self->cameraFailures_ = monoMs() - started >= 30000 ? 0 : self->cameraFailures_ + 1;
            self->cameraStream_ = nullptr;
            self->cameraBaseline_.reset();
            self->cameraSwitch_->setText(tr("Unknown"));
            self->cameraRetryAt_ = monoMs() + 30000;
            QTimer::singleShot(30000, self.data(), &HomeTab::updateCameraDemand);
        }
        p->deleteLater();
    };
    connect(p, &QProcess::finished, p, stopped);
    connect(p, &QProcess::errorOccurred, p, [stopped](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) stopped();
    });
    p->start();
}

void HomeTab::stopCameraStream() {
    if (auto *p = std::exchange(cameraStream_, nullptr)) {
        disconnect(p, &QProcess::readyReadStandardOutput, this, nullptr);
        p->closeWriteChannel();
        if (p->state() == QProcess::Starting) p->kill();
    }
    cameraBaseline_.reset();
    if (cameraSwitch_) cameraSwitch_->setText(tr("Unknown"));
}

void HomeTab::updateCameraDemand() {
    // Without silent access every start asks for the password: the stream of the first visit then stays.
    if (!cameraSwitch_ || !silentAccess()) return;
    if (!sleeping_ && (onscreen::visible(this) || (cameraNotify_ && cameraNotify_->isChecked()))) startCameraStream();
    else stopCameraStream();
}

void HomeTab::onCameraPrepareForSleep(bool sleeping) {
    // The IdeaPad driver does not synthesize a fresh switch state on resume.
    sleeping_ = sleeping;
    if (sleeping) {
        ++deviceReadEpoch_;
        ++panelGen_;
        deviceReadAgain_ = false;
        fanInfoAt_ = -1;
        ++fwLimitsGen_;
        fwLimits_.clear();
        fwLimitsAt_ = std::numeric_limits<qint64>::min() / 2;
        liveContext_.reset();
        if (livePhase_ == LivePhase::WaitingForTelemetry) livePhase_ = LivePhase::Idle;
        invalidateEc();
        if (silentAccess()) { stopCameraStream(); stopEcStream(); }
        else {  // kept: a new start would ask for the password
            cameraBaseline_.reset();
            if (cameraSwitch_) cameraSwitch_->setText(tr("Unknown"));
        }
    }
    else {
        if ((onscreen::visible(this) || monitorVisible()) && !liveContext_) liveContext_ = std::make_shared<QObject>();
        ecRetryAt_ = 0;
        cameraRetryAt_ = 0;
        ecStartedAt_ = sysinfo::presentationClock().count();  // a kept stream gets its full time to answer again
        ecLastValidAt_ = 0;
        updateCameraDemand();
        if (onscreen::visible(this)) readPanelExtras();
        if (onscreen::visible(this) || monitorVisible() || keepEcStream()) startEcStream();
    }
}

bool HomeTab::ecFresh() const {
    const auto age = sysinfo::presentationClock().count() - ecAt_;
    if (!dgpuRuntimeStatus_.isEmpty() && dgpuIdentity_) {
        const auto pci = QDir::cleanPath(QFileInfo(dgpuRuntimeStatus_).absolutePath() + QStringLiteral("/.."));
        if (!sensorincarnation::same(QFile::encodeName(pci).constData(), dgpuIdentity_)) return false;
    }
    return !sleeping_ && !ecClosing_ && ecAt_ > 0 && age >= 0 && age < 5000 &&
        sysinfo::sameAwakePeriod(ecSuspendNs_, sysinfo::suspendOffsetNs());
}

void HomeTab::checkEcStream() {
    if (!ecStream_ || ecClosing_ || sleeping_) return;
    if (!ecFresh()) invalidateEc();
    const auto now = sysinfo::presentationClock().count();
    const auto last = ecLastValidAt_ > 0 ? ecLastValidAt_ : ecStartedAt_;
    if (now - last < 15000) return;
    // No sample within the watchdog window. Closing stdin is the privileged
    // helper's documented cancellation protocol. Do not run a second helper
    // until the old process actually exits.
    invalidateEc();
    ecClosing_ = true;
    ecStream_->closeWriteChannel();
    if (ecStream_->state() == QProcess::Starting) ecStream_->kill();
}

void HomeTab::invalidateEc() {
    ecGpuTemp_ = 0;
    ecAt_ = 0;
    for (QLabel *l : {ecFansKey_, ecFansValue_, chargerKey_, chargerValue_}) if (l) l->hide();
}

void HomeTab::startEcStream(bool interactive) {
    if (sleeping_ || ecStream_ || ecGaveUp_ || monoMs() < ecRetryAt_ || (!interactive && !silentAccess())) return;
    QString pkexec;
    for (const char *c : {"/usr/bin/pkexec", "/bin/pkexec"})
        if (QFileInfo(QString::fromLatin1(c)).isFile()) { pkexec = QString::fromLatin1(c); break; }
    const QString helper = privileged::helperPath(QStringLiteral("legion-ec-sensors"));
    if (pkexec.isEmpty() || !QFileInfo(helper).isExecutable()) { ecRetryAt_ = monoMs() + 60000; return; }
    // Parented to the app, not the tab: once pkexec has exec'd the root helper
    // we can't kill it (EPERM) — it exits on its own when stdin closes.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    ecStream_ = p;
    ecClosing_ = false;
    ecStartedAt_ = sysinfo::presentationClock().count();
    ecLastValidAt_ = 0;
    p->setProgram(pkexec);
    p->setArguments({QStringLiteral("--disable-internal-agent"), helper});
    connect(p, &QProcess::readyReadStandardOutput, this, [this, p] {
        if (ecStream_ != p || sleeping_ || ecClosing_) return;
        QByteArray last;
        while (p->canReadLine()) last = p->readLine();
        const QJsonObject o = QJsonDocument::fromJson(last).object();
        const qint64 at = o.value("captured_boottime_ms").toInteger(-1);
        const auto offset = o.value("suspend_offset_ms").toInteger(-1);
        const qint64 now = sysinfo::presentationClock().count();
        const auto currentOffset = sysinfo::suspendOffsetNs();
        if (o.contains("error") || at <= 0 || at > now || now - at >= 5000 ||
            offset < 0 || currentOffset < 0 || std::abs(currentOffset / 1000000 - offset) > 100) {
            invalidateEc(); return;
        }
        ecGpuTemp_ = o.value("gpu_temp_c").toInt(0);
        ecAt_ = at;
        ecSuspendNs_ = currentOffset;
        ecLastValidAt_ = now;
        ecWorked_ = true;
        ecFailures_ = 0;
        applyEcExtras(o);
    });
    QPointer<HomeTab> self(this);
    connect(p, &QProcess::finished, p, [self, p](int code) {
        if (self && self->ecStream_ == p) {
            self->ecStream_ = nullptr;
            self->invalidateEc();
            self->ecStreamFailed(code != 0);
        }
        p->deleteLater();
    });
    connect(p, &QProcess::errorOccurred, p, [self, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        if (self && self->ecStream_ == p) {
            self->ecStream_ = nullptr;
            self->invalidateEc();
            self->ecStreamFailed(true);
        }
        p->deleteLater();
    });
    p->start();
}

/// Tried again later, with growing pauses. Not where the user was asked for a password and it failed, nor on firmware
/// that never gave a reading.
void HomeTab::ecStreamFailed(bool error) {
    ++ecFailures_;
    ecRetryAt_ = monoMs() + std::min(120000, 5000 * (1 << std::min(ecFailures_, 5)));
    if (error && (!silentAccess() || (!ecWorked_ && ecFailures_ >= STREAM_ATTEMPTS))) ecGaveUp_ = true;
}

// Fan speeds / charger verdict the EC stream carries on firmware that offers them.
void HomeTab::applyEcExtras(const QJsonObject &o) {
    if (!ecFansKey_ || !ecFansValue_ || !chargerKey_ || !chargerValue_) return;
    QStringList parts;
    if (ecFansWanted_) {
        const QJsonObject fans = o.value("fans").toObject();
        static const struct { const char *key, *name; } ORDER[] = {{"cpu", "CPU"}, {"gpu", "GPU"}, {"pch", "System"}, {"sys2", "System 2"}};
        for (const auto &f : ORDER)
            if (fans.value(QLatin1String(f.key)).isDouble())
                parts << tr("%1 %2 RPM").arg(QLatin1String(f.name)).arg(fans.value(QLatin1String(f.key)).toInt());
    }
    const QString t = parts.join(QStringLiteral("  ·  "));
    if (ecFansValue_->text() != t) ecFansValue_->setText(t);
    ecFansKey_->setVisible(!t.isEmpty());
    ecFansValue_->setVisible(!t.isEmpty());
    const bool weak = o.value("charger_weak").toBool(false);
    if (weak && chargerValue_->text().isEmpty())
        chargerValue_->setText(tr("<span style='color:%1'>low-wattage charger — the firmware limits CPU/GPU power</span>").arg(theme::WARN));
    chargerKey_->setVisible(weak);
    chargerValue_->setVisible(weak);
}

void HomeTab::stopEcStream() {
    if (!ecStream_) return;
    QProcess *p = ecStream_;
    ecStream_ = nullptr;
    invalidateEc();
    disconnect(p, &QProcess::readyReadStandardOutput, this, nullptr);
    p->closeWriteChannel();  // helper sees EOF and exits; finished() deletes it
    if (p->state() == QProcess::Starting) p->kill();
}

// ── Device box ──────────────────────────────────────────────────────────────

static QString rdText(const QString &p) { return pp::readText(p).value_or(QString()); }

static QString findDir(const QString &base, const std::function<bool(const QString &)> &pred) {
    const QDir d(base);
    for (const QString &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System, QDir::Name))
        if (pred(d.filePath(e))) return d.filePath(e);
    return {};
}

/// A WMI block with this GUID is on the kernel's WMI bus.
static bool wmiHas(const char *guid) {
    return !QDir(QStringLiteral("/sys/bus/wmi/devices")).entryList({QString::fromLatin1(guid) + '*'},
                                                                   QDir::Dirs | QDir::System | QDir::NoDotAndDotDot).isEmpty();
}

static QString panelCacheFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/centurion/panel.json");
}

std::optional<bool> HomeTab::panelOdSupported() {
    QFile f(panelCacheFile());
    if (!f.open(QIODevice::ReadOnly) || f.size() > 4096) return std::nullopt;
    const QJsonValue v = QJsonDocument::fromJson(f.readAll()).object().value("od_supported");
    return v.isBool() ? std::optional<bool>(v.toBool()) : std::nullopt;
}

void HomeTab::notePanelOd(bool supported) {
    if (panelOdSupported() == supported) return;
    QDir().mkpath(QFileInfo(panelCacheFile()).absolutePath());
    QFile f(panelCacheFile());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QJsonDocument(QJsonObject{{"od_supported", supported}}).toJson(QJsonDocument::Compact));
}

int HomeTab::kbdBacklightMax() {
    const QString led = QStringLiteral("/sys/class/leds/platform::kbd_backlight");
    const int max = rdText(led + "/max_brightness").toInt();
    return max >= 1 && max <= 10 && QFileInfo(led + "/brightness").isFile() && !lighting::present() && !lighting::zone4Present() ? max : 0;
}

/// A switch as it was read; unset = the partial mark. setChecked() alone would leave that mark on screen: a partly
/// checked box already counts as checked, and Qt does not draw it again.
static void showKnown(QCheckBox *box, std::optional<bool> on) {
    box->setTristate(!on.has_value());
    box->setCheckState(!on ? Qt::PartiallyChecked : *on ? Qt::Checked : Qt::Unchecked);
}

// A label asks for a new page layout with every text unless its size is fixed. This gives it the room its number of
// digits can need, so a changing speed neither moves its neighbours nor measures the page again.
static void holdReading(QLabel *label, const QString &text) {
    const QFontMetrics metrics = label->fontMetrics();
    int width = 0;
    for (char digit = '0'; digit <= '9'; ++digit) {
        QString widest = text;
        for (QChar &c : widest) if (c.isDigit()) c = QLatin1Char(digit);
        width = std::max(width, metrics.horizontalAdvance(widest));
    }
    label->setFixedSize(width + 1, metrics.height());
}

QGroupBox *HomeTab::buildDeviceBox() {
    const QString bat = findDir("/sys/class/power_supply", [](const QString &p) {
        return rdText(p + "/type") == "Battery" && QFileInfo(p + "/charge_types").isFile(); });
    if (!bat.isEmpty()) chargeFile_ = bat + "/charge_types";
    ideapadDir_ = findDir("/sys/bus/platform/drivers/ideapad_acpi", [](const QString &p) {
        return QFileInfo(p).fileName().startsWith("VPC"); });
#ifdef CENTURION_HOME_TEST
    extern QString testFanHwmon;
    fanHwmon_ = testFanHwmon;
#else
    fanHwmon_ = findDir("/sys/class/hwmon", [](const QString &p) { return rdText(p + "/name") == "lenovo_wmi_other"; });
#endif

    auto *box = new QGroupBox(tr("Device"));
    // Classic: one grid. Experimental: three equal columns, so the switches no longer stretch over the page.
    const bool columns = theme::experimentalEnabled();
    QGridLayout *g = nullptr, *fanGrid = nullptr, *powerGrid = nullptr;
    experimentalui::SwitchBoard *board = nullptr;
    experimentalui::ColumnBox *columnBox = nullptr;
    if (columns) {
        auto *outer = new QVBoxLayout(box);
        outer->setContentsMargins(0, theme::GAP_XS, 0, 0);
        outer->addWidget(columnBox = new experimentalui::ColumnBox(theme::GAP_M, true));
        fanGrid = columnBox->addColumn(tr("Fans"), "fan");
        powerGrid = columnBox->addColumn(tr("Battery and graphics"), "battery");
        board = columnBox->addSwitches(tr("Switches"), "switch");
    } else {
        g = new QGridLayout(box);
        g->setContentsMargins(6, 2, 6, 4);
        g->setHorizontalSpacing(8);
        g->setVerticalSpacing(4);
    }
    int row = 0;
    // Row labels never wrap: a wrapped "Battery charge" made column 0 jump in width.
    auto label = [](const QString &t) { QLabel *l = muted(t); l->setWordWrap(false); return l; };

    // A caption and its control as one cell of the switch board.
    auto captioned = [](QLabel *caption, QWidget *control) {
        auto *cell = new QWidget;
        auto *h = new QHBoxLayout(cell);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(theme::GAP_S);
        h->addWidget(caption);
        h->addWidget(control, 1);
        return cell;
    };

    // The driver advertises the switch bit on the shared IdeaPad keymap. On
    // this Legion the physical switch and its WMI notifications are verified.
    if (!ideapadDir_.isEmpty() && sysinfo::dmi(QStringLiteral("product_name")) == QStringLiteral("83RU")
        && wmiHas("8FC0DE0C-B4E4-43FD-B0F3-8871711C1294")) {
        const QDir inputs(ideapadDir_ + QStringLiteral("/input"));
        for (const QString &entry : inputs.entryList({QStringLiteral("input*")}, QDir::Dirs)) {
            const QString base = inputs.filePath(entry);
            bool ok = false;
            const auto bits = rdText(base + QStringLiteral("/capabilities/sw")).section(QLatin1Char(' '), -1).toULongLong(&ok, 16);
            if (rdText(base + QStringLiteral("/name")) != QLatin1String("Ideapad extra buttons") || !ok || !(bits & (1ULL << 9))) continue;
            cameraSwitch_ = new QLabel(tr("Unknown"));
            // A hardware notification must not move the controls beside it.
            const auto metrics = cameraSwitch_->fontMetrics();
            cameraSwitch_->setMinimumWidth(std::max({metrics.horizontalAdvance(tr("Unknown")),
                metrics.horizontalAdvance(tr("Camera blocked")), metrics.horizontalAdvance(tr("Camera unblocked"))}));
            cameraSwitch_->setToolTip(tr("The status appears after Linux reports a physical switch change."));
            cameraNotify_ = new QCheckBox(tr("Notify on change"));
            QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
            cameraNotify_->setChecked(settings.value(QStringLiteral("home/camera_switch_notifications"), false).toBool());
            connect(cameraNotify_, &QCheckBox::toggled, this, [this](bool enabled) {
                QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
                settings.setValue(QStringLiteral("home/camera_switch_notifications"), enabled);
                if (enabled && onscreen::visible(this)) startCameraStream();
                updateCameraDemand();
            });
            if (board) {
                // A reading, not a switch: on the middle axis over them, so that both columns start with a switch.
                auto *state = new QWidget;
                auto *line = new QHBoxLayout(state);
                line->setContentsMargins(0, 0, 0, 0);
                line->setSpacing(theme::GAP_S);
                line->addStretch(1);
                line->addWidget(label(tr("Camera privacy switch")));
                line->addWidget(cameraSwitch_);
                line->addStretch(1);
                cameraSwitch_->setMinimumWidth(0);
                board->add(state, true);
                cameraNotify_->setText(tr("Notify on camera switch"));
                board->add(cameraNotify_);
                ++row;
            } else {
                g->addWidget(label(tr("Camera privacy switch")), row, 0);
                g->addWidget(cameraSwitch_, row, 1);
                g->addWidget(cameraNotify_, row++, 2, 1, 3);
            }
            onFirstShow_.append([this] { if (onscreen::visible(this)) startCameraStream(); });
            if (cameraNotify_->isChecked()) QTimer::singleShot(0, this, &HomeTab::updateCameraDemand);
            break;
        }
    }

    if (columns) g = powerGrid;
    if (!chargeFile_.isEmpty()) {
        charge_ = columns ? new homeparts::SegmentCombo : new QComboBox;
        navigationtargets::mark(charge_, QStringLiteral("home.charge"), QStringLiteral("Battery charge mode"), QStringLiteral("battery conservation pil şarj"));
        charge_->setToolTip(tr("Battery charge mode.\nLong_Life = stop around 80% (conservation), best while mostly plugged in.\n"
                            "Standard = full charge.  Fast = rapid charge, more heat and wear."));
        for (const QString &w : rdText(chargeFile_).split(' ', Qt::SkipEmptyParts)) {
            const QString o = QString(w).remove('[').remove(']');
            charge_->addItem(QString(o).replace('_', ' '), o);
        }
        connect(charge_, &QComboBox::activated, this, [this](int i) { setDevice("charge_type", charge_->itemData(i).toString()); });
        g->addWidget(label(tr("Battery charge")), row, 0);
        g->addWidget(charge_, row++, 1, 1, 4);
    }

    // A percentage limit and "hold the charge" exist only where a driver adds them. On Legion that is
    // lenovo_wmi_other's battery extension, which it loads only with force_load_psy_ext=Y; Centurion
    // never sets that (the module recommends blacklisting ideapad_laptop with it), it only explains it.
    if (const QString b = bat.isEmpty() ? findDir("/sys/class/power_supply", [](const QString &p) {
            return rdText(p + "/type") == "Battery"; }) : bat; !b.isEmpty()) {
        if (QFileInfo(b + "/charge_control_end_threshold").isFile()) {
            chargeLimitFile_ = b + "/charge_control_end_threshold";
            chargeLimit_ = new QSpinBox;
            chargeLimit_->setSuffix(QStringLiteral(" %"));
            showChargeLimit(rdText(chargeLimitFile_));
            chargeLimit_->setToolTip(tr("Charging stops at this level. 80 % or less is kind to a battery that is mostly plugged in."));
            connect(chargeLimit_, &QSpinBox::valueChanged, this, [this] { chargeLimitEdited_ = true; });
            connect(chargeLimit_, &QSpinBox::editingFinished, this, [this] {
                if (!chargeLimitEdited_) return;  // focus left without a change
                chargeLimitEdited_ = false;
                if (chargeLimit_->value() < 50) return;  // left on "Unknown"
                setDevice("charge_end_threshold", QString::number(chargeLimit_->value()));
            });
            g->addWidget(label(tr("Charge limit")), row, 0);
            g->addWidget(chargeLimit_, row++, 1, 1, 4);
        }
        if (QFileInfo(b + "/charge_behaviour").isFile()) {
            chargeBehaviourFile_ = b + "/charge_behaviour";
            chargeBehaviour_ = new QComboBox;
            const QString raw = rdText(b + "/charge_behaviour");
            for (const QString &w : raw.split(' ', Qt::SkipEmptyParts)) {
                const QString o = QString(w).remove('[').remove(']');
                chargeBehaviour_->addItem(o, o);
                if (w.startsWith('[')) chargeBehaviour_->setCurrentIndex(chargeBehaviour_->count() - 1);
            }
            chargeBehaviour_->setToolTip(tr("auto = charge normally. inhibit-charge = run from the adapter and leave the battery where it is. "
                                            "force-discharge = run from the battery although the adapter is plugged in."));
            connect(chargeBehaviour_, &QComboBox::activated, this, [this](int i) { setDevice("charge_behaviour", chargeBehaviour_->itemData(i).toString()); });
            g->addWidget(label(tr("Charge behaviour")), row, 0);
            g->addWidget(chargeBehaviour_, row++, 1, 1, 4);
        }
        if (!chargeLimit_ && QFileInfo::exists(QStringLiteral("/sys/module/lenovo_wmi_other/parameters/force_load_psy_ext"))) {
            const QString noteText = tr("Custom charge limit (%) and \"hold charge\": not offered by the loaded drivers. "
                                  "lenovo_wmi_other adds both when loaded with force_load_psy_ext=Y.");
            const QString noteTip = tr("The module skips its safety checks with this option and recommends blacklisting ideapad_laptop, "
                                "which removes the camera power, Fn lock and USB charging switches on this page. "
                                "Long_Life above already stops charging at about 80 %. Centurion does not change module options.");
            if (columns && charge_) {
                // Background for a setting this machine does not offer: with the setting, not a line of its own.
                charge_->setToolTip(charge_->toolTip() + QStringLiteral("\n\n") + noteText + QLatin1Char('\n') + noteTip);
            } else {
                auto *note = muted(noteText);
                note->setWordWrap(true);
                note->setToolTip(noteTip);
                g->addWidget(note, row++, 0, 1, 5);
            }
        }
    }

    // GPU mode (MUX) — only where the Legion GameZone WMI interface exists.
    if (wmiHas("887B54E3-DDDC-4B2C-8B88-68A26A8835D0")) {
        gpuMode_ = new QComboBox;
        navigationtargets::mark(gpuMode_, QStringLiteral("home.mux"), QStringLiteral("GPU mode"), QStringLiteral("MUX hybrid discrete ekran kartı modu"));
        gpuMode_->addItem(tr("Hybrid (iGPU + NVIDIA)"), "hybrid");
        gpuMode_->addItem(tr("dGPU only (MUX → NVIDIA)"), "dgpu");
        gpuMode_->setEnabled(false);
        gpuMode_->setToolTip("Which GPU drives the internal display — switched by the firmware at the next boot.\n"
                             "Hybrid: the iGPU drives the panel and the NVIDIA GPU can power off (much longer\n"
                             "battery life); games render on NVIDIA through PRIME offload. Needs the iGPU driver (amdgpu, or i915/xe on Intel).\n"
                             "dGPU only: the panel is wired straight to NVIDIA (lowest latency, G-SYNC on the\n"
                             "internal panel), the iGPU is hidden and the NVIDIA GPU never sleeps.");
        gpuMode_->setPlaceholderText(tr("Unknown — awaiting firmware read-back"));
        gpuMode_->setCurrentIndex(-1);
        connect(gpuMode_, &QComboBox::activated, this, [this](int i) { setGpuMode(gpuMode_->itemData(i).toString(), false); });
        g->addWidget(label(tr("GPU mode")), row, 0);
        g->addWidget(gpuMode_, row++, 1, 1, 4);

        // Firmware extras: shown only when WMAA says the machine supports them.
        // Over Drive is refused by the firmware itself on panels without it (OLED).
        igpuLabel_ = label(tr("iGPU mode"));
        auto *ig = igpuMode_ = new QComboBox;
        ig->addItem(tr("Default"), 0);
        ig->addItem(tr("iGPU only (NVIDIA cut off)"), 1);
        ig->addItem(tr("Auto (iGPU only on battery)"), 2);
        ig->setPlaceholderText(tr("Unknown"));
        ig->setToolTip("Hybrid-mode behaviour of the NVIDIA GPU (firmware setting, Lenovo \"iGPU mode\").\n"
                       "iGPU only disconnects the dGPU entirely: best battery life, but no NVIDIA until you switch back.\n"
                       "Has no effect in dGPU-only (MUX) mode.");
        auto *od = panelOd_ = new QCheckBox(tr("Panel Over Drive"));
        navigationtargets::mark(od, QStringLiteral("home.overdrive"), QStringLiteral("Panel Over Drive"), QStringLiteral("display response ekran tepki süresi"));
        od->setToolTip("Faster pixel response on LCD panels (less ghosting, possible overshoot).\n"
                       "Only offered when the firmware reports the panel supports it — never on OLED.");
        auto *nvBack = dgpuBack_ = new QPushButton(tr("Bring NVIDIA back"));
        nvBack->setToolTip("Rescans the PCI bus if the NVIDIA GPU is missing and loads its driver again.\n"
                           "Use it after switching iGPU mode back to Default or after plugging in AC.\n"
                           "iGPU only / Auto unload the NVIDIA driver first (the card is cut off by the firmware and a\n"
                           "still-bound driver can hang the kernel's PCI bus); this button is the way back.");
        for (QWidget *w : {static_cast<QWidget *>(igpuLabel_), static_cast<QWidget *>(ig), static_cast<QWidget *>(od), static_cast<QWidget *>(nvBack)}) w->hide();
        g->addWidget(igpuLabel_, row, 0);
        g->addWidget(ig, row, 1, 1, 3);
        g->addWidget(nvBack, row++, 4);
        g->addWidget(od, row++, 1, 1, 4);
        onFirstShow_.append([this] { readPanelExtras(true); });
        connect(&unlock::Manager::instance(), &unlock::Manager::changed, ig, [this] { syncPanelLock(); });
        connect(&operations::events(), &operations::Events::changed, ig, [this] { syncPanelLock(); });
        syncPanelLock();
        connect(ig, &QComboBox::activated, this, [this](int i) { setIgpuMode(i, false); });
        connect(nvBack, &QPushButton::clicked, this, [this] { restoreDgpu(true); });
        connect(od, &QCheckBox::clicked, this, &HomeTab::setPanelOd);
    }

    if (columns && powerGrid->count()) {
        // Why some of the controls on this page are dim. Its place is kept when it goes, so nothing moves.
        auto *hint = new glyphs::Caption(tr("Dimmed controls need the administrator unlock"), QStringLiteral("lock"), 13);
        hint->setProperty("role", "muted");
        auto keep = hint->sizePolicy();
        keep.setRetainSizeWhenHidden(true);
        hint->setSizePolicy(keep);
        const auto sync = [hint] { hint->setVisible(!unlock::Manager::instance().unlocked()); };
        connect(&unlock::Manager::instance(), &unlock::Manager::changed, hint, sync);
        g->addWidget(hint, row++, 0, 1, 5, Qt::AlignCenter);
        sync();
    }

    if (!ideapadDir_.isEmpty()) {
        const QList<QPair<QString, QString>> spec{
            {"fn_lock", tr("Fn lock")}, {"camera_power", tr("Camera")}, {"usb_charging", tr("USB charging when off")}};
        auto *h = board ? nullptr : new QHBoxLayout;
        if (h) h->setSpacing(8);
        // IdeaPad-style keyboards: the EC bit means "F1–F12 primary" there, the opposite of Fn lock.
        fnLockInverted_ = sysinfo::fnLockInverted();
        for (const auto &[key, label] : spec) {
            if (!QFileInfo(ideapadDir_ + '/' + key).isFile()) continue;
            auto *cb = new QCheckBox(label);
            const bool inv = fnLockInverted_ && key == QLatin1String("fn_lock");
            connect(cb, &QCheckBox::clicked, this, [this, key, inv](bool on) { setDevice(key, (on != inv) ? "1" : "0"); });
            toggles_.insert(key, cb);
            if (board) { board->add(cb); ++row; }
            else h->addWidget(cb);
        }
        if (h) h->addStretch(1);
        if (h && !toggles_.isEmpty()) {
            g->addWidget(label(tr("Switches")), row, 0);
            g->addLayout(h, row++, 1, 1, 4);
        }
    }


    // White keyboard backlight (ideapad_laptop's LED). Not on RGB keyboards: there the
    // Lighting tab owns the backlight and this LED, where it exists, does nothing useful.
    {
        const QString led = QStringLiteral("/sys/class/leds/platform::kbd_backlight");
        const int max = rdText(led + "/max_brightness").toInt();
        if (max >= 1 && max <= 10 && QFileInfo(led + "/brightness").isFile() && !lighting::present() && !lighting::zone4Present()) {
            kbdLed_ = led;
            kbdBl_ = new QComboBox;
            kbdBl_->addItem(tr("Off"), 0);
            if (max == 1) kbdBl_->addItem(tr("On"), 1);
            else if (max == 2) { kbdBl_->addItem(tr("Low"), 1); kbdBl_->addItem(tr("High"), 2); }
            else for (int i = 1; i <= max; ++i) kbdBl_->addItem(tr("Level %1").arg(i), i);
            kbdBl_->setToolTip("Keyboard backlight level (the same setting Fn+Space cycles).");
            connect(kbdBl_, &QComboBox::activated, this, [this](int i) { setDevice("kbd_backlight", QString::number(kbdBl_->itemData(i).toInt())); });
            if (board) {
                board->add(captioned(label(tr("Keyboard light")), kbdBl_), true);
                ++row;
            } else {
                g->addWidget(label(tr("Keyboard light")), row, 0);
                g->addWidget(kbdBl_, row++, 1, 1, 4);
            }
        }
    }

    if (columns) g = fanGrid;
    if (!fanHwmon_.isEmpty()) {
        const QDir d(fanHwmon_);
        QHBoxLayout *fanCells = nullptr;
        for (const QString &f : d.entryList({"fan*_target"}, QDir::Files | QDir::System, QDir::Name)) {
            const QString n = f.mid(3, f.indexOf('_') - 3);
            const int lo = rdText(d.filePath("fan" + n + "_min")).toInt(), hi = rdText(d.filePath("fan" + n + "_max")).toInt();
            const int top = std::max(0, hi);  // no invented hardware maximum
            auto *edit = new QLineEdit;
            edit->setValidator(new QIntValidator(0, std::max(1, top), edit));
            edit->setPlaceholderText(tr("RPM"));
            edit->setMaximumWidth(80);
            edit->setToolTip(tr("Type a target RPM (%2–%1) and press Enter or Set.\n"
                                "0 means Auto: this firmware has no value that stops a fan.\n"
                                "The RPM column shows what it really runs at.\n"
                                "Fan targets are usually honoured only in the Custom profile.").arg(top).arg(std::max(1, lo)));
            auto *autoBox = new QCheckBox(tr("Auto"));
            autoBox->setToolTip(tr("Hand the fan back to the EC (writes 0). The EC resumes its own curve only when\n"
                                "every fan is on Auto; while another fan is manual this one keeps its last speed."));
            auto *set = new QPushButton(tr("Set"));
            set->setFixedWidth(columns ? std::max(46, set->sizeHint().width()) : 46);
            auto *rpm = muted(QString());
            // Keep a single line even while the first reading is pending or the fans spin up.
            rpm->setWordWrap(false);
            rpm->setMinimumWidth(rpm->fontMetrics().horizontalAdvance(QStringLiteral("00000 RPM")));
            const QString key = f;
            auto apply = [this, key, edit, autoBox, lo, top] {
                const int rpm = edit->text().toInt();
                if (edit->hasAcceptableInput() && rpm == 0) {
                    // The firmware reads 0 as "Auto", so a fan cannot be stopped from here.
                    edit->clear();
                    edit->clearFocus();
                    autoBox->setChecked(true);
                    setFanDraft(key, false);
                    setFanAuto(key);
                    showStatus(tr("A fan cannot be stopped here: the firmware takes 0 as Auto, so Auto was requested."), 10000);
                    return;
                }
                // The helper refuses a speed under the fan's own minimum; said here before it is asked.
                if (!edit->hasAcceptableInput() || rpm < lo) {
                    showStatus(tr("Enter a speed from %1 to %2 RPM, or 0 for Auto.").arg(std::max(1, lo)).arg(top), 8000);
                    return;
                }
                setFanDraft(key, false);
                setDevice(key, QString::number(rpm));
                edit->clearFocus();
            };
            connect(set, &QPushButton::clicked, this, apply);
            connect(edit, &QLineEdit::returnPressed, this, apply);
            connect(edit, &QLineEdit::textEdited, this, [this, key] { setFanDraft(key, true); });
            auto *maxBox = new QCheckBox(tr("Max"));
            maxBox->setToolTip(tr("Run this fan at its maximum, %1 RPM.").arg(top));
            connect(maxBox, &QCheckBox::clicked, this, [this, key, edit, set, autoBox, top](bool on) {
                setFanDraft(key, false);
                if (on) {
                    autoBox->setChecked(false);
                    edit->setEnabled(false);
                    set->setEnabled(false);
                    setDevice(key, QString::number(top));
                    return;
                }
                // Leaving Max: back to Auto (the safe state), user can untick Auto to type.
                // If the EC's own Full Speed flag is what keeps it at max, clear that too.
                autoBox->setChecked(true);
                setFanAuto(key);
            });
            connect(autoBox, &QCheckBox::clicked, this, [this, key, edit, set, maxBox, lo, top](bool on) {
                setFanDraft(key, !on);
                maxBox->setChecked(false);
                edit->setEnabled(!on);
                set->setEnabled(!on);
                if (on) { setFanAuto(key); return; }
                // Leaving Auto: start from something sane and let the user adjust.
                if (edit->text().isEmpty()) edit->setText(QString::number(lo > 0 ? lo : 2000));
                edit->setFocus();
                edit->selectAll();
                // Nobody can know what the firmware makes of a 0, so it is said while the speed is chosen.
                showStatus(tr("Fixed speed: %1 to %2 RPM. 0 means Auto; a fan cannot be stopped.").arg(std::max(1, lo)).arg(top), 15000);
            });
            dials::Rotor *rotor = nullptr;
            if (columns) {
                // A fan as a drawing with its share of the maximum round it, its controls centred underneath.
                if (!fanCells) {
                    auto *cells = new QWidget;
                    fanCells = new QHBoxLayout(cells);
                    fanCells->setContentsMargins(0, 0, 0, 0);
                    fanCells->setSpacing(theme::GAP_S);
                    g->addWidget(cells, row++, 0, 1, 5);
                }
                auto *cell = new QVBoxLayout;
                cell->setSpacing(theme::GAP_XS);
                cell->setContentsMargins(0, 0, 0, theme::GAP_XS);
                rotor = new dials::Rotor;
                cell->addWidget(rotor, 1);
                auto *name = new QHBoxLayout;
                name->setSpacing(theme::GAP_XS + 2);
                name->addStretch(1);
                auto *caption = label(tr("Fan %1").arg(n));
                name->addWidget(caption);
                rpm->setProperty("role", "rowValue");
                name->addWidget(rpm);
                name->addStretch(1);
                cell->addLayout(name);
                for (QCheckBox *mode : {autoBox, maxBox}) { mode->setObjectName(QStringLiteral("segment")); mode->setCursor(Qt::PointingHandCursor); }
                edit->setObjectName(QStringLiteral("fanTarget"));
                edit->setAlignment(Qt::AlignCenter);
                edit->setMinimumWidth(48);
                edit->setMaximumWidth(QWIDGETSIZE_MAX);
                edit->setSizePolicy(QSizePolicy::Ignored, edit->sizePolicy().verticalPolicy());  // as wide as the key over it
                set->setObjectName(QStringLiteral("fanSet"));
                set->setMinimumWidth(0);
                set->setMaximumWidth(QWIDGETSIZE_MAX);
                set->setSizePolicy(QSizePolicy::Minimum, set->sizePolicy().verticalPolicy());
                // Two rows of two on common edges.
                auto *keys = new QGridLayout;
                keys->setSpacing(theme::GAP_XS);
                keys->setColumnStretch(0, 1);
                keys->setColumnStretch(3, 1);
                keys->addWidget(autoBox, 0, 1);
                keys->addWidget(maxBox, 0, 2);
                keys->addWidget(edit, 1, 1);
                keys->addWidget(set, 1, 2);
                cell->addLayout(keys);
                fanCells->addLayout(cell, 1);
                // Room for the longest speed from the start, so the card keeps its width when a fan speeds up.
                caption->ensurePolished();
                rpm->ensurePolished();
                holdReading(rpm, QStringLiteral("00000 RPM"));  // before the first speed: an empty label is not as high as a number in every font
                cell->addStrut(caption->sizeHint().width() + name->spacing()
                               + rpm->fontMetrics().horizontalAdvance(QStringLiteral("00000 RPM")));
            } else {
                g->addWidget(label(tr("Fan %1").arg(n)), row, 0);
                g->addWidget(rpm, row, 1);
                auto *modes = new QHBoxLayout;
                modes->setSpacing(5);
                modes->addWidget(autoBox);
                modes->addWidget(maxBox);
                g->addLayout(modes, row, 2);
                g->addWidget(edit, row, 3);
                g->addWidget(set, row++, 4);
            }
            fans_.append({key, rpm, edit, autoBox, maxBox, set, top, rotor});
            fans_.last().min = lo;
        }
    }

    // EC Full Speed flag. Upstream lenovo_wmi_other exposes it as pwm1_enable only
    // where the kernel knows the feature (0 = full speed, 2 = auto); LenovoLegionLinux's
    // legion_laptop module as fan_fullspeed (1/0). Without either, Linux cannot
    // read or clear it, and fanN_target keeps reading 0 while the fans run flat out.
    if (!fanHwmon_.isEmpty() && QFileInfo(fanHwmon_ + "/pwm1_enable").isFile()) {
        fullSpeedFile_ = fanHwmon_ + "/pwm1_enable";
        fullSpeedPwm_ = true;
    } else {
        const QString d = findDir("/sys/bus/platform/drivers/legion", [](const QString &p) {
            return QFileInfo(p + "/fan_fullspeed").isFile(); });
        if (!d.isEmpty()) fullSpeedFile_ = d + "/fan_fullspeed";
    }
    // No sysfs interface: the Legion WMAE fallback (EC FNST) is probed through the
    // helper; the checkbox appears once the firmware answers.
    int fullSpeedRow = -1;  // Studio puts the fan buttons on this row, beside the checkbox
    if (!fullSpeedFile_.isEmpty() || !fanHwmon_.isEmpty() || wmiHas("DC2A8805-3A8C-41BA-A6F7-092E0089CD3B")
        || wmiHas("92549549-4BDE-4F06-AC04-CE8BF898DBAA")) {
        fullSpeed_ = new QCheckBox(tr("Turbo fan (EC full speed)"));
        navigationtargets::mark(fullSpeed_, QStringLiteral("home.fan.turbo"), QStringLiteral("Turbo fan"), QStringLiteral("EC full speed fan tam hız"));
        fullSpeed_->setToolTip("The embedded controller's own Full Speed mode (the switch in Lenovo Vantage /\n"
                               "Legion Space). It overrides every fan target and stays on across reboots and OS\n"
                               "changes until it is turned off. Source: "
                               + (fullSpeedFile_.isEmpty() ? QStringLiteral("Lenovo firmware (capability 0x04020000, or the fan method on older models) via acpi_call")
                                                           : fullSpeedFile_));
        connect(fullSpeed_, &QCheckBox::clicked, this, [this](bool on) { setDevice("fan_fullspeed", on ? "1" : "0"); });
        auto *fsLabel = label(tr("Fans"));
        fullSpeedRow = row;
        if (columns) {
            fsLabel->setParent(box);
            fsLabel->setFixedSize(0, 0);  // the column's title already says it
            g->addWidget(fullSpeed_, row++, 0, 1, 5);
        } else {
            g->addWidget(fsLabel, row, 0);
            g->addWidget(fullSpeed_, row++, 1, 1, 4);
        }
        if (fullSpeedFile_.isEmpty()) {
            fullSpeed_->hide();
            fsLabel->hide();
            onFirstShow_.append([this, fsLabel] { privileged::run(helperPath(), QJsonObject{{"fan_fullspeed", "get"}}, this, [this, fsLabel](const privileged::Result &r) {
                const QString be = r.json.value("backend").toString();
                if (!r.ok() || (be != QLatin1String("wmae") && be != QLatin1String("fanmethod"))) {
                    fullSpeed_->deleteLater(); fullSpeed_ = nullptr; fsLabel->deleteLater();
                    return;
                }
                fullSpeedWmae_ = true;
                if (const auto on = r.json.value("on"); on.isBool()) wmaeFullSpeed_ = on.toBool();
                fullSpeed_->show();
                fsLabel->show();
                if (fanWarn_) fanWarn_->hide();
                refreshDevice();
            }); });
        }
    }
    if (!fans_.isEmpty()) {
        maxBannerText_ = new FanModeLabel;
        auto disableButton = [this](const QString &caption) {
            auto *button = new QPushButton(caption);
            button->setObjectName("btnAccent");
            button->setToolTip("Return every fan to Auto (the EC only resumes its curve when all targets are 0).");
            connect(button, &QPushButton::clicked, this, &HomeTab::exitMaxMode);
            return button;
        };
        maxBannerBtn_ = disableButton(tr("Disable max fans"));
        fullSpeedOffBtn_ = disableButton(tr("Disable full speed"));
        fanRetryBtn_ = disableButton(tr("Retry Auto"));

        // Entry point: one click puts every fan at max (and so into the mode above).
        maxAllBtn_ = new QPushButton(tr("Max all fans"));
        navigationtargets::mark(maxAllBtn_, QStringLiteral("home.fan.max"), QStringLiteral("Max all fans"), QStringLiteral("maximum RPM fan maksimum devir"));
        maxAllBtn_->setToolTip(tr("Set every fan to its maximum RPM. Controls lock until you press Disable max fans."));
        connect(maxAllBtn_, &QPushButton::clicked, this, &HomeTab::setAllFansMax);
        QPushButton *curveBtn = nullptr;
        if (fanCurveSupported()) {
        curveBtn = new QPushButton(tr("Fan curve…"));
        navigationtargets::mark(curveBtn, QStringLiteral("home.fan.curve"), QStringLiteral("Fan curve"), QStringLiteral("EC custom fan eğrisi"));
        curveBtn->setToolTip(tr("Edit the Custom-mode fan curve the EC follows (all fans, 10 temperature steps)."));
        connect(curveBtn, &QPushButton::clicked, this, [this] {
            const auto prof = currentProfile();
            auto *dlg = new FanCurveDialog(helperPath(), prof.value_or(QStringLiteral("unknown")), this);
            connect(dlg, &FanCurveDialog::customRequested, this, [this] { applyProfile(QStringLiteral("custom")); });
            dlg->show();
        });
        }
        auto *mh = new QHBoxLayout;
        mh->setSpacing(6);
        mh->addWidget(maxBannerText_, 1);
        if (curveBtn) mh->addWidget(curveBtn);
        // Reserve the largest translated action, including the accent font, in every mode.
        fanActions_ = new QStackedWidget;
        fanActions_->addWidget(maxAllBtn_);
        fanActions_->addWidget(maxBannerBtn_);
        fanActions_->addWidget(fullSpeedOffBtn_);
        fanActions_->addWidget(fanRetryBtn_);
        fanActions_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        mh->addWidget(fanActions_);
        connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] {
            refreshFanLock();
        });
        refreshFanLock();
        if (theme::experimentalEnabled() && fullSpeedRow >= 0) {
            // One "Fans" row: Turbo on the left, curve / max on the right.
            g->removeWidget(fullSpeed_);
            mh->insertWidget(0, fullSpeed_);
            g->addLayout(mh, fullSpeedRow, 0, 1, 5);
        } else {
            g->addLayout(mh, row++, 0, 1, 5);
        }
    }
    if (!fans_.isEmpty() || fullSpeed_) {
        fanWarn_ = new QLabel;
        fanWarn_->setWordWrap(true);
        fanWarn_->setTextFormat(Qt::RichText);
        fanWarn_->hide();
        g->addWidget(fanWarn_, row++, 0, 1, 5);
    }

    // Firmware on/off switches (Instant Boot, Fn+Q Custom, flip to start, key / touchpad
    // lock, USB charging on battery, power light sync): probed through the helper, shown only for what
    // the firmware reports.
    {
        // Experimental: more cells of the switch board. Classic: a row of their own.
        QWidget *wrap = nullptr;
        QGridLayout *wl = nullptr;
        QLabel *wLabel = nullptr;
        if (!board) {
            wrap = new QWidget;
            wl = new QGridLayout(wrap);
            wl->setContentsMargins(0, 0, 0, 0);
            wl->setHorizontalSpacing(12);
            wl->setVerticalSpacing(4);
            wLabel = label(tr("Firmware"));
            wrap->hide(); wLabel->hide();
            g->addWidget(wLabel, row, 0);
            g->addWidget(wrap, row, 1, 1, 4);
        }
        ++row;
        onFirstShow_.append([this, board, wrap, wl, wLabel] { privileged::run(helperPath(), QJsonObject{{"wmae_toggle", "get"}}, this, [this, board, wrap, wl, wLabel](const privileged::Result &r) {
            if (!r.ok()) return;
            const QJsonObject t = r.json.value("toggles").toObject();
            static const struct { const char *key, *text, *tip; } DEFS[] = {
                {"instant_boot_ac", QT_TRANSLATE_NOOP("HomeTab", "Boot on AC"), QT_TRANSLATE_NOOP("HomeTab", "Power on automatically when the charger is plugged in (lid open).")},
                {"instant_boot_usbpd", QT_TRANSLATE_NOOP("HomeTab", "Boot on USB-PD"), QT_TRANSLATE_NOOP("HomeTab", "Power on automatically from a USB-C PD charger.")},
                {"fnq_custom", QT_TRANSLATE_NOOP("HomeTab", "Custom in Fn+Q"), QT_TRANSLATE_NOOP("HomeTab", "Include the Custom profile in the Fn+Q cycle.")},
                {"flip_to_start", QT_TRANSLATE_NOOP("HomeTab", "Flip to start"), QT_TRANSLATE_NOOP("HomeTab", "Power on when the lid is opened.")},
                {"super_key_lock", QT_TRANSLATE_NOOP("HomeTab", "Super key lock"), QT_TRANSLATE_NOOP("HomeTab", "Disable the Super (Windows) key of the built-in keyboard — e.g. while gaming.")},
                {"touchpad_lock", QT_TRANSLATE_NOOP("HomeTab", "Touchpad lock"), QT_TRANSLATE_NOOP("HomeTab", "Disable the touchpad in the embedded controller.")},
                {"fan_cooling", QT_TRANSLATE_NOOP("HomeTab", "Fan cooling"), QT_TRANSLATE_NOOP("HomeTab", "Firmware fan-cooling run (GameZone SetFanCooling).\n"
                 "The firmware may end it by itself; the switch then reads off again.")},
                {"usb_charge_battery", QT_TRANSLATE_NOOP("HomeTab", "USB charging on battery"),
                 QT_TRANSLATE_NOOP("HomeTab", "Keep the always-on USB port powered while the laptop is off or asleep on battery too\n"
                 "(needs \"USB charging when off\").")},
                {"power_led_sync", QT_TRANSLATE_NOOP("HomeTab", "Power light sync"),
                 QT_TRANSLATE_NOOP("HomeTab", "The power-button light follows the keyboard backlight (on/off and level).\n"
                 "Off: it no longer follows the keyboard; its own brightness cannot be set from here.")},
                {"panel_logo", QT_TRANSLATE_NOOP("HomeTab", "Logo light (firmware)"),
                 QT_TRANSLATE_NOOP("HomeTab", "The light the firmware lists as the lid logo. On models whose logo is part of the\n"
                 "RGB lighting, the Lighting page controls it and this switch may do nothing visible.")},
            };
            const auto place = [board, wl](QWidget *cell, bool wide) {
                if (board) board->add(cell, wide);
                else wl->addWidget(cell, wl->count() / 3, wl->count() % 3);
            };
            for (const auto &d : DEFS) {
                if (!t.contains(d.key)) continue;
                auto *cb = new QCheckBox(tr(d.text));
                cb->setToolTip(tr(d.tip));
                cb->setChecked(t.value(d.key).toBool());
                auto syncLock = [cb](bool unlocked) {
                    cb->setEnabled(unlocked && !cb->property("writePending").toBool());
                };
                connect(&unlock::Manager::instance(), &unlock::Manager::changed, cb, syncLock);
                syncLock(unlock::Manager::instance().unlocked());
                const QString key = d.key;
                firmwareToggles_.insert(key, cb);
                connect(cb, &QCheckBox::clicked, this, [this, cb, key, syncLock](bool on) {
                    ++firmwareToggleGen_;
                    cb->setProperty("writePending", true);
                    syncLock(false);
                    privileged::run(helperPath(), QJsonObject{{"wmae_toggle", "set"}, {"key", key}, {"on", on}}, this,
                                    [this, cb, key, on, syncLock](const privileged::Result &r) {
                        ++firmwareToggleGen_;
                        cb->setProperty("writePending", false);
                        const QSignalBlocker b(cb);
                        const auto actual = r.json.value("on"); // helper verifies the underlying write
                        const bool known = r.ok() && actual.isBool();
                        showKnown(cb, known ? std::optional<bool>(actual.toBool()) : std::nullopt);
                        if (known) {
                            if (actual.toBool() == on) showStatus(tr("%1 → %2").arg(key, on ? tr("on") : tr("off")));
                            else showStatus(tr("%1: firmware kept a different state.").arg(key), 8000);
                        } else {
                            showStatus(tr("%1: state unknown — %2").arg(key, r.message()), 8000);
                        }
                        syncLock(unlock::Manager::instance().unlocked());
                        nextFirmwareToggleRead_ = 0;
                        refreshFirmwareToggles();
                    });
                });
                place(cb, false);
            }
            nextFirmwareToggleRead_ = monoMs() + 30000;
            addFirmwareLevels(place, r.json.value("levels").toObject());
            if (wl && wl->count()) { wl->setColumnStretch(3, 1); wrap->show(); wLabel->show(); }
        }); });
    }

    if (row == 0) { delete box; return nullptr; }
    if (!theme::experimentalEnabled()) {
        g->setRowStretch(row++, 1);
        g->addWidget(status_, row, 0, 1, 5);
    }
    if (columnBox) columnBox->dropEmpty();
    else g->setColumnStretch(1, 1);
    refreshDevice();
    return box;
}

// Firmware toggles are separate from the unprivileged sysfs snapshot. Refresh
// only in a visible session with silent helper access; never background-prompt.
void HomeTab::refreshFirmwareToggles() {
    if (firmwareToggles_.isEmpty() || firmwareToggleReadPending_ || !onscreen::visible(this)
        || !silentAccess() || monoMs() < nextFirmwareToggleRead_) return;
    for (auto *cb : std::as_const(firmwareToggles_))
        if (cb->property("writePending").toBool()) return;
    nextFirmwareToggleRead_ = monoMs() + 30000;
    firmwareToggleReadPending_ = true;
    const auto gen = firmwareToggleGen_;
    privileged::run(helperPath(), QJsonObject{{"wmae_toggle", "get"}}, this, [this, gen](const privileged::Result &r) {
        firmwareToggleReadPending_ = false;
        if (gen != firmwareToggleGen_) return;
        const auto states = r.json.value("toggles").toObject();
        for (auto it = firmwareToggles_.cbegin(); it != firmwareToggles_.cend(); ++it) {
            auto *cb = it.value();
            const auto v = states.value(it.key());
            const bool known = r.ok() && v.isBool();
            const QSignalBlocker b(cb);
            showKnown(cb, known ? std::optional<bool>(v.toBool()) : std::nullopt);
        }
    });
}

// Firmware settings with more than two states: the profile's power sub-level and the white backlight level.
void HomeTab::addFirmwareLevels(const std::function<void(QWidget *, bool)> &place, const QJsonObject &levels) {
    QList<QLabel *> captions;
    const auto add = [&place, &captions](const QString &text, const QString &tip) {
        auto *cell = new QWidget;
        auto *h = new QHBoxLayout(cell);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(theme::GAP_S);
        auto *box = new pageparts::Choice;
        box->setToolTip(tip);
        if (theme::experimentalEnabled()) {
            // A long choice is cut in a narrow card, not the card made wider.
            box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            box->setMinimumContentsLength(4);
        }
        h->addWidget(captions.emplace_back(new QLabel(text)));
        h->addWidget(box, 1);
        place(cell, true);
        return box;
    };
    // Reads the state back after every write, refused or not; `show` puts it into the box.
    const auto wire = [this](QComboBox *box, const QString &key, std::function<void(const QJsonObject &)> show) {
        const auto lock = [box] {
            box->setEnabled(unlock::Manager::instance().unlocked() && box->property("usable").toBool()
                && !box->property("pending").toBool());
        };
        const auto reload = [box, key, show, lock] {
            if (box->property("writing").toBool()) return;
            const auto gen = box->property("generation").toULongLong() + 1;
            box->setProperty("generation", gen);
            box->setProperty("pending", true);
            lock();
            privileged::run(helperPath(), QJsonObject{{"wmae_toggle", "get"}}, box, [box, key, show, lock, gen](const privileged::Result &r) {
                if (box->property("generation").toULongLong() != gen) return;
                show(r.ok() ? r.json.value("levels").toObject().value(key).toObject() : QJsonObject{});
                box->setProperty("pending", false);
                lock();
            });
        };
        connect(&unlock::Manager::instance(), &unlock::Manager::changed, box, lock);
        connect(box, &QComboBox::activated, this, [this, box, key, reload, lock] {
            if (box->property("pending").toBool() || box->currentIndex() < 0) return;
            box->setProperty("generation", box->property("generation").toULongLong() + 1);
            box->setProperty("writing", true);
            box->setProperty("pending", true);
            lock();
            const QString choice = box->currentText();
            privileged::run(helperPath(), QJsonObject{{"wmae_toggle", "set_level"}, {"key", key}, {"value", box->currentData().toInt()},
                                                      {"mode", box->property("mode").toString()}}, box,
                            [this, box, key, choice, reload](const privileged::Result &r) {
                showStatus(r.ok() ? tr("%1 → %2").arg(key, choice)
                                  : tr("%1 failed: %2").arg(key, r.message()), r.ok() ? 4000 : 8000);
                box->setProperty("writing", false);
                reload();
            });
        });
        return std::pair(lock, reload);
    };
    if (levels.contains("sub_level")) {
        auto *box = add(tr("Power sub-level"),
                        tr("A finer CPU power limit inside the Balanced or Performance profile (sustained watts, read from the\n"
                           "firmware's tables; not measured). The firmware may move the GPU limit as well.\n"
                           "Changing the profile or restarting returns to the normal limits. Off in the other profiles."));
        const auto show = [box](const QJsonObject &o) {
            const QString mode = o.value("mode").toString();
            QStringList watts;
            if (mode == QLatin1String("balanced")) watts = {"55 W", "60 W", "65 W", "70 W", "40 W"};
            if (mode == QLatin1String("performance")) watts = {"100 W", "100–105 W", "90 W", "80–85 W", "75 W"};
            const int value = o.value("value").toInt(-1);
            const bool valid = !watts.isEmpty() && value >= 0 && value <= watts.size();
            QSignalBlocker block(box);
            box->clear();
            if (valid) {
                box->addItem(tr("Normal"), 0);
                for (int i = 0; i < watts.size(); ++i) box->addItem(QStringLiteral("%1 · %2").arg(i + 1).arg(watts[i]), i + 1);
                box->setCurrentIndex(box->findData(value));
            } else box->addItem(o.isEmpty() || !watts.isEmpty() ? tr("Unknown") : tr("Balanced / Performance only"));
            box->setProperty("mode", mode);
            box->setProperty("usable", valid);
        };
        const auto [lock, reload] = wire(box, QStringLiteral("sub_level"), show);
        show(levels.value("sub_level").toObject());
        lock();
        connect(&pp::Watcher::instance(), &pp::Watcher::changed, box, reload);
    }
    if (levels.contains("kbd_white_level")) {
        auto *box = add(tr("White backlight level"),
                        tr("Brightness of the light the firmware lists as the white keyboard backlight.\n"
                           "On RGB keyboards the Lighting page controls the brightness and this may do nothing visible."));
        for (int i = 1; i <= 3; ++i) box->addItem(QString::number(i), i);
        box->setProperty("usable", true);
        const auto show = [box](const QJsonObject &o) {
            const int at = box->findData(o.value("value").toInt(-1));
            box->setCurrentIndex(at);
            box->setProperty("usable", at >= 0);
        };
        const auto [lock, reload] = wire(box, QStringLiteral("kbd_white_level"), show);
        show(levels.value("kbd_white_level").toObject());
        lock();
    }
    // The lists under each other start at one line.
    int wide = 0;
    for (QLabel *l : std::as_const(captions)) { l->ensurePolished(); wide = std::max(wide, l->sizeHint().width()); }
    for (QLabel *l : std::as_const(captions)) l->setMinimumWidth(wide);
}

HomeTab::DevicePaths HomeTab::devicePaths() const {
    DevicePaths p{chargeFile_, ideapadDir_, fanHwmon_, fullSpeedWmae_ ? QString() : fullSpeedFile_, toggles_.keys(), {}, kbdLed_,
                  chargeLimitFile_, chargeBehaviourFile_};
    for (const FanRow &f : fans_) p.fanKeys << f.key;
    return p;
}

// Pure reads of plain strings: safe on a worker thread.
HomeTab::DeviceSnap HomeTab::readDevice(const DevicePaths &p) {
    DeviceSnap s;
    s.capturedAt = sysinfo::presentationClock().count();
    s.suspendOffset = sysinfo::suspendOffsetNs();
#ifdef CENTURION_HOME_TEST
    extern std::function<QString()> testCharge;
    if (testCharge) s.charge = testCharge();  // unset in the tests that do not look at it
    extern bool testDeviceReads;
    if (!testDeviceReads) return s;
#endif
    if (!p.chargeFile.isEmpty()) s.charge = rdText(p.chargeFile);
    if (!p.chargeLimitFile.isEmpty()) s.chargeLimit = rdText(p.chargeLimitFile);
    if (!p.chargeBehaviourFile.isEmpty()) s.chargeBehaviour = rdText(p.chargeBehaviourFile);
    for (const QString &k : p.toggleKeys) {
        const auto raw = pp::readText(p.ideapadDir + '/' + k);
        std::optional<bool> on;
        if (raw && (*raw == QLatin1String("0") || *raw == QLatin1String("1"))) on = *raw == QLatin1String("1");
        s.toggles.append({k, on});
    }
    for (const QString &key : p.fanKeys) {
        // Each attribute exactly once per poll: the old code read every fan's
        // input up to twice and its target three times (heuristic, max check,
        // row update) — each one a WMI call into the EC.
        const QString n = key.mid(3, key.indexOf('_') - 3);
        bool okIn = false, okT = false;
        const int in = rdText(p.fanHwmon + QStringLiteral("/fan") + n + QStringLiteral("_input")).toInt(&okIn);
        const int tgt = rdText(p.fanHwmon + '/' + key).toInt(&okT);
        s.fans.append({okIn && in >= 0 ? in : -1, okT && tgt >= 0 ? tgt : -1});
    }
    if (!p.fullSpeedFile.isEmpty()) s.fullSpeedRaw = rdText(p.fullSpeedFile);
    if (!p.kbdLed.isEmpty()) { bool ok = false; const int v = rdText(p.kbdLed + QStringLiteral("/brightness")).toInt(&ok); s.kbdLevel = ok ? v : -1; }
    return s;
}

void HomeTab::refreshDevice() {
    if (devicePending_ > 0 || !hasDeviceRows()) return;  // a write is in flight; its callback refreshes
    ++deviceReadEpoch_; // a presentation read started earlier cannot overwrite this readback
    applyDevice(readDevice(devicePaths()));
}

void HomeTab::refreshDeviceAsync() {
    if (sleeping_ || fanRecovery_ || devicePending_ > 0 || !hasDeviceRows()) return;
    if (deviceReadBusy_) { deviceReadAgain_ = true; return; }
    deviceReadBusy_ = true;
    const auto paths = devicePaths();
    const auto gen = deviceGen_, epoch = deviceReadEpoch_;
    QPointer<HomeTab> self(this);
    QThreadPool::globalInstance()->start([self, paths, gen, epoch] {
        const auto snap = readDevice(paths);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, snap, gen, epoch] {
            if (!self) return;
            self->deviceReadBusy_ = false;
            const bool again = std::exchange(self->deviceReadAgain_, false);
            if (!self->sleeping_ && gen == self->deviceGen_ && epoch == self->deviceReadEpoch_ && self->devicePending_ == 0)
                self->applyDevice(snap);
            // A queued request comes only from an actual consumer/explicit action.
            if (again && !self->sleeping_) self->refreshDeviceAsync();
        }, Qt::QueuedConnection);
    });
}

// 50–100 %; an unreadable limit is "Unknown", one step below the range.
void HomeTab::showChargeLimit(const QString &raw) {
    bool ok = false;
    const int v = raw.toInt(&ok);
    const QSignalBlocker blk(chargeLimit_);
    chargeLimit_->setSpecialValueText(ok ? QString() : tr("Unknown"));
    chargeLimit_->setRange(ok ? 50 : 49, 100);
    chargeLimit_->setValue(ok ? std::clamp(v, 50, 100) : 49);
}

void HomeTab::applyDevice(const DeviceSnap &snap) {
    if (devicePending_ > 0) return;  // a write started while the snapshot was taken: its callback refreshes
    if (snap.fans.size() != fans_.size() || snap.toggles.size() != toggles_.size()) return;  // rows rebuilt meanwhile
    const auto now = sysinfo::presentationClock().count();
    const auto offset = sysinfo::suspendOffsetNs();
    if (snap.capturedAt >= 0 && (now < snap.capturedAt || now - snap.capturedAt >= 6000 ||
        !sysinfo::sameAwakePeriod(snap.suspendOffset, offset))) {
        fanInfoAt_ = -1;
        // Stale observations may add a conservative guard, but must never
        // remove one or certify Auto. Recheck on the next fresh transaction.
        for (int i = 0; i < fans_.size(); ++i) {
            const auto &f = fans_[i];
            const int target = snap.fans[i].second;
            if (target > 0 && (f.max <= 0 || target < f.max)) noteFanTarget(f.key, target);
        }
        return;
    }
    fanInfoGen_ = deviceGen_;
    fanInfoAt_ = snap.capturedAt >= 0 ? snap.capturedAt : now;
    fanInfoSuspend_ = snap.capturedAt >= 0 ? snap.suspendOffset : offset;
    for (int i = 0; i < fans_.size(); ++i) {
        const int target = snap.fans[i].second;
        fans_[i].backToAuto = fans_[i].knownTarget > 0 && target == 0;
        fans_[i].knownTarget = target;
    }
    if (charge_ && !charge_->view()->isVisible()) {
        const QString &raw = snap.charge;
        const int a = raw.indexOf('['), b = raw.indexOf(']');
        QSignalBlocker blk(charge_);
        charge_->setPlaceholderText(tr("Unknown"));
        charge_->setCurrentIndex(a >= 0 && b > a ? charge_->findData(raw.mid(a + 1, b - a - 1)) : -1);
    }
    // The charge limit and behaviour follow the hardware too: a refused write or a change made elsewhere
    // used to leave the requested value on screen.
    if (chargeLimit_ && !chargeLimitEdited_) showChargeLimit(snap.chargeLimit);
    if (chargeBehaviour_ && !chargeBehaviour_->view()->isVisible()) {
        const QString &raw = snap.chargeBehaviour;
        const int a = raw.indexOf('['), b = raw.indexOf(']');
        QSignalBlocker blk(chargeBehaviour_);
        chargeBehaviour_->setPlaceholderText(tr("Unknown"));
        chargeBehaviour_->setCurrentIndex(a >= 0 && b > a ? chargeBehaviour_->findData(raw.mid(a + 1, b - a - 1)) : -1);
    }
    if (kbdBl_ && !kbdBl_->view()->isVisible()) {
        QSignalBlocker blk(kbdBl_);
        kbdBl_->setPlaceholderText(tr("Unknown"));
        kbdBl_->setCurrentIndex(snap.kbdLevel >= 0 ? kbdBl_->findData(snap.kbdLevel) : -1);
    }
    for (const auto &[key, on] : snap.toggles) {
        if (QCheckBox *c = toggles_.value(key)) {
            QSignalBlocker blk(c);
            showKnown(c, on ? std::optional<bool>(*on != (fnLockInverted_ && key == QLatin1String("fn_lock"))) : std::nullopt);
        }
    }
    auto rpmOf = [&](int i) { return snap.fans[i].first; };
    auto targetOf = [&](int i) { return snap.fans[i].second; };
    // "Looks full" = every target 0 (= "auto"), every fan ≥ 92 % of its max.
    auto looksFull = [&] {
        bool looks = true;
        for (int i = 0; i < fans_.size(); ++i) {
            const FanRow &f = fans_[i];
            looks &= targetOf(i) == 0 && f.max > 0 && rpmOf(i) >= f.max * 92 / 100;
        }
        return looks;
    };
    // Full Speed: read it where the kernel exposes it; otherwise infer it —
    // every target 0 (= "auto") yet every fan at ≥ 92 % of its max for two polls in a row.
    std::optional<bool> fs;
    if (fullSpeedWmae_) fs = wmaeFullSpeed_;
    else if (snap.fullSpeedRaw) {
        const auto &raw = *snap.fullSpeedRaw;
        if (fullSpeedPwm_ && (raw == QLatin1String("0") || raw == QLatin1String("2")))
            fs = raw == QLatin1String("0");
        else if (!fullSpeedPwm_ && (raw == QLatin1String("0") || raw == QLatin1String("1")))
            fs = raw == QLatin1String("1");
    }
    fullSpeedOn_ = fs;
    bool suspect = false;
    if (fs) {
        fullSpeedGuess_ = 0;
        // Cached WMAE state: re-read it when the fans disagree (Fn hotkey, Windows, another tool).
        if (fullSpeedWmae_ && silentAccess()) queryFullSpeed();
    } else if (!fans_.isEmpty()) {
        const bool looks = looksFull();
        fullSpeedGuess_ = looks ? std::min(fullSpeedGuess_ + 1, 2) : 0;
        if (!fanTouched_ && fullSpeedGuess_ >= 2) fullSpeedAtStart_ = true;
        if (!looks) fullSpeedAtStart_ = false;  // fans slowed down: whatever held them is gone
        suspect = fullSpeedAtStart_;
        // RPM alone cannot prove the hardware Full Speed flag.
    }
    if (fullSpeedWmae_ && !fs && silentAccess()) queryFullSpeed();
    if (fullSpeed_) {
        QSignalBlocker b(fullSpeed_);
        showKnown(fullSpeed_, fs);
    }
    // EC Full Speed only drives the fans in Custom; elsewhere targets still work.
    const bool ecFs = fs && *fs && currentProfile() == QStringLiteral("custom");
    if (fanWarn_) {
        if (suspect) {
            fanWarn_->setText(tr("<span style='color:%1'>Fans are near maximum with Auto targets. EC Full Speed is possible, "
                "but the firmware flag could not be verified; the normal thermal curve can produce the same readings.</span>").arg(theme::WARN));
        }
        fanWarn_->setVisible(suspect);
    }

    bool allAuto = !fans_.isEmpty() || fullSpeed_ != nullptr;
    bool allMax = !fans_.isEmpty(), targetsKnown = true;
    for (int i = 0; i < fans_.size(); ++i) {
        allAuto &= targetOf(i) == 0;
        targetsKnown &= targetOf(i) >= 0;
        allMax &= fans_[i].max > 0 && targetOf(i) >= fans_[i].max;
    }
    for (int i = 0; i < fans_.size(); ++i) {
        // A zero target can retain the last speed until ALL targets are zero.
        // Never disarm an existing guard on an unreadable or mixed-Auto snapshot.
        if (targetOf(i) > 0 || allAuto) noteFanTarget(fans_[i].key, targetOf(i));
    }
    const bool fullSpeedVerifiedOff = (!fullSpeedWmae_ && fullSpeedFile_.isEmpty()) || (fs && !*fs);
    // The guard leaves a Full Speed that is on alone: the fans run at their maximum, and it steps in because of heat.
    const bool fullSpeedKept = fanRecoveryKeepsFullSpeed_ && fs && *fs;
    if (fanRecovery_ && allAuto && (fullSpeedVerifiedOff || fullSpeedKept)) {
        fanRecovery_ = false;
        fanRecoveryAttempts_ = 0;
        fanGuardMisses_ = 0;
        if (fanGuard_ && lowManualFans_.isEmpty()) fanGuard_->stop();
        syncFanWatch(false);
        const QString msg = fullSpeedKept ? tr("All fan targets verified as Auto; EC Full Speed stays on.")
            : fs ? tr("All fans back to Auto — verified by firmware read-back.")
            : tr("All fan targets verified as Auto; EC Full Speed flag is not available.");
        showStatus(msg, 10000);
        guardGpuTemperature();
        // Answers an earlier warning. An Auto the user just asked for needs no notification.
        if (std::exchange(fanRecoveryAlerted_, false)) Q_EMIT alert(tr("Fan Auto targets verified"), msg);
    }
    setMaxMode((targetsKnown && allMax) || ecFs, ecFs && !allMax);
    if (fanRecovery_ && fanWarn_) {
        fanWarn_->setText(tr("Auto recovery is unverified. Fixed fan speed requests remain blocked."));
        fanWarn_->show();
    }

    for (int i = 0; i < fans_.size(); ++i) {
        FanRow &f = fans_[i];
        const QString rpmText = (snap.fans[i].first >= 0 ? QString::number(snap.fans[i].first) : QStringLiteral("—")) + QStringLiteral(" RPM");
        if (f.rotor) holdReading(f.rpm, QStringLiteral("00000 RPM"));  // each time: the font can change under a speed that does not
        if (f.rpm->text() != rpmText) f.rpm->setText(rpmText);
        if (f.rotor) f.rotor->setShare(f.max > 0 ? std::clamp(double(snap.fans[i].first) / f.max, 0.0, 1.0) : 0.0);  // no reading (-1): empty
        const int target = targetOf(i);
        // What the user began to enter stays until the hardware has another target than the one it was begun over.
        // A fixed speed that ended ends it too, also with the cursor in the field.
        if (f.backToAuto) f.target->clearFocus();
        if (maxMode_ || f.backToAuto || (!f.target->hasFocus() && (f.target->text().isEmpty() || (target >= 0 && f.draftOver != target)))) f.draftOver.reset();
        if (target < 0 && !ecFs) {
            showKnown(f.autoBox, std::nullopt);
            f.maxBox->setChecked(false);
            f.target->setEnabled(false);
            f.set->setEnabled(false);
            continue;
        }
        if (f.autoBox->checkState() == Qt::PartiallyChecked) showKnown(f.autoBox, false);
        // Only a verified firmware flag can blame Full Speed for it.
        f.maxBox->setToolTip(ecFs
            ? tr("Held at maximum by the EC's Full Speed mode%1.")
                .arg(fullSpeed_ ? QString() : QStringLiteral(" (detected from RPM; cannot be cleared from this kernel)"))
            : tr("Run this fan at its maximum, %1 RPM.").arg(f.max));
        // Full Speed too: target 0 would otherwise be shown as "Auto" while the EC holds the fans at max.
        if (maxMode_) { f.maxBox->setChecked(true); f.autoBox->setChecked(false); continue; }
        if (!f.target->hasFocus()) {
            f.maxBox->setChecked(f.max > 0 && target >= f.max);
            if (!f.draftOver) {
                f.autoBox->setChecked(target == 0);
                f.target->setText(target > 0 ? QString::number(target) : QString());
            }
            const bool locked = fanRecovery_ || f.max <= 0 || !unlock::Manager::instance().unlocked() || f.autoBox->isChecked() || f.maxBox->isChecked();
            f.target->setEnabled(!locked);
            f.set->setEnabled(!locked);
        }
    }
}

void HomeTab::setFanDraft(const QString &key, bool on) {
    for (FanRow &f : fans_) if (f.key == key) f.draftOver = on ? std::optional<int>(f.knownTarget) : std::nullopt;
}

void HomeTab::setMaxMode(bool on, bool ecFullSpeed) {
    maxMode_ = on;
    if (!fanActions_) return;
    maxModeEcFullSpeed_ = ecFullSpeed;
    refreshFanLock();
    auto *disable = ecFullSpeed ? fullSpeedOffBtn_ : maxBannerBtn_;
    fanActions_->setCurrentWidget(fanRecovery_ ? fanRetryBtn_ : on ? disable : maxAllBtn_);
    QString message;
    if (on) {
        message = ecFullSpeed
            ? tr("<span style='color:%1'><b>EC Full Speed on</b> — all fans at maximum</span>").arg(theme::WARN)
            : tr("<span style='color:%1'><b>Max fans on</b> — all fans at maximum</span>").arg(theme::WARN);
    }
    if (maxBannerText_->text() != message) {
        maxBannerText_->setText(message);
        maxBannerText_->setToolTip(message);
        maxBannerText_->setAccessibleName(QTextDocumentFragment::fromHtml(message).toPlainText());
        if (on) disable->setAccessibleDescription(maxBannerText_->accessibleName());
    }
    if (fullSpeed_) fullSpeed_->setEnabled(!fanRecovery_ && (!on || ecFullSpeed));
}

void HomeTab::refreshFanLock() {
    const bool unlocked = unlock::Manager::instance().unlocked();
    if (fanRetryBtn_) fanRetryBtn_->setEnabled(devicePending_ == 0);
    if (maxBannerBtn_) maxBannerBtn_->setEnabled(unlocked);
    if (fullSpeedOffBtn_) fullSpeedOffBtn_->setEnabled(unlocked || maxModeEcFullSpeed_);
    if (maxAllBtn_) maxAllBtn_->setEnabled(unlocked && !fanRecovery_ && std::all_of(fans_.cbegin(), fans_.cend(), [](const FanRow &f) { return f.max > 0; }));
    const bool editable = unlocked && !maxMode_ && !fanRecovery_;
    for (const FanRow &f : std::as_const(fans_)) {
        f.autoBox->setEnabled(editable);
        f.maxBox->setEnabled(editable && f.max > 0);
        const bool manual = editable && f.max > 0 && f.autoBox->checkState() == Qt::Unchecked && !f.maxBox->isChecked();
        f.target->setEnabled(manual);
        f.set->setEnabled(manual);
    }
}

// Not behind the unlock PIN: the helper takes Auto from a locked window too (needs_unlock), and the tray and the
// emergency safe mode ask for it while the window is hidden, which locks it.
void HomeTab::exitMaxMode() {
    if (fanRecovery_ && devicePending_ > 0) return;
    fanRecoveryAttempts_ = 0;
    fanRecoveryKeepsFullSpeed_ = false;
    requestFanRecovery();
}

bool HomeTab::returnFixedFans() {
    if (!hasGuardedFans() || !silentAccess()) return false;
    exitMaxMode();
    return true;
}

QList<HomeTab::FanInfo> HomeTab::fanInfo(bool cached) const {
    QList<FanInfo> out;
    const auto age = sysinfo::presentationClock().count() - fanInfoAt_;
    const bool fresh = fanInfoGen_ == deviceGen_ && age >= 0 && age < 6000 &&
        sysinfo::sameAwakePeriod(fanInfoSuspend_, sysinfo::suspendOffsetNs());
    for (const FanRow &f : fans_) {
        const QString n = f.key.mid(3, f.key.indexOf('_') - 3);
        int target = fresh ? f.knownTarget : -1;
        if (!cached || !fresh) {
            bool ok = false;
            const int raw = rdText(fanHwmon_ + '/' + f.key).toInt(&ok);
            target = ok && raw >= 0 ? raw : -1;
        }
        out.append({f.key, tr("Fan %1").arg(n), f.min, f.max, target});
    }
    return out;
}

bool HomeTab::setAllFansMax() {
    if (!unlock::Manager::instance().unlocked() || fanRecovery_ || fans_.isEmpty()
        || std::any_of(fans_.cbegin(), fans_.cend(), [](const FanRow &f) { return f.max <= 0; })) return false;
    for (const FanRow &f : std::as_const(fans_)) setDevice(f.key, QString::number(f.max));
    return true;
}

void HomeTab::setFanTarget(const QString &key, int rpm) {
    if (rpm <= 0) { setFanAuto(key); return; }
    if (fanRecovery_) { showStatus(tr("Fan recovery is not yet verified; manual request blocked."), 8000); return; }
    for (const FanRow &f : std::as_const(fans_))
        if (f.key == key) {
            if (f.max > 0) { clearFullSpeed(); setDevice(key, QString::number(std::min(rpm, f.max))); }
            else showStatus(tr("Fan maximum unavailable; fixed speed not requested."), 8000);
            return;
        }
}

void HomeTab::setFanAuto(const QString &key) {
    QStringList manual;
    for (const FanRow &f : std::as_const(fans_)) {
        if (f.key == key) continue;
        bool ok = false;
        const int target = rdText(fanHwmon_ + '/' + f.key).toInt(&ok);
        if (!ok || target != 0) manual << f.key;
    }
    int choice = manual.isEmpty() ? 2 : autoAllChoice_;
    if (choice == 0) {
        QMessageBox mb(QMessageBox::Question, tr("Fan to Auto"),
            tr("The EC hands the fans back to its own curve only when ALL fan targets are Auto.\n\n"
               "While another fan stays manual, this fan keeps running at its current speed (e.g. max) "
               "instead of slowing down. To slow only this fan, set a fixed RPM instead."),
            QMessageBox::NoButton, this);
        auto *all = mb.addButton(tr("All fans to Auto"), QMessageBox::AcceptRole);
        auto *one = mb.addButton(tr("Only this fan"), QMessageBox::ActionRole);
        mb.addButton(QMessageBox::Cancel);
        auto *remember = new QCheckBox(tr("Remember for this session"));
        mb.setCheckBox(remember);
        mb.setDefaultButton(all);
        mb.exec();
        choice = mb.clickedButton() == all ? 1 : mb.clickedButton() == one ? 2 : 0;
        if (choice && remember->isChecked()) autoAllChoice_ = choice;
        if (!choice) { refreshDeviceAsync(); return; }  // cancelled: show the real state again
    }
    if (choice == 1 || manual.isEmpty()) { exitMaxMode(); return; }
    clearFullSpeed();
    setDevice(key, "0");
    if (!manual.isEmpty())
        showStatus(tr("Auto requested; the fan may keep its last speed until every fan is on Auto (EC behaviour)."), 8000);
}

void HomeTab::queryFullSpeed() {
    if (!fullSpeedWmae_ || fsQueryPending_ || devicePending_ > 0) return;
    const qint64 now = monoMs();
    if (now < nextFsQueryAt_) return;
    nextFsQueryAt_ = now + (wmaeFullSpeed_ ? 30000 : 6000); // low-rate verified state refresh, faster retry if unknown
    fsQueryPending_ = true;
    const quint64 gen = deviceGen_;
    privileged::run(helperPath(), QJsonObject{{"fan_fullspeed", "get"}}, this, [this, gen](const privileged::Result &r) {
        fsQueryPending_ = false;
        if (gen != deviceGen_ || devicePending_ > 0) return;
        const std::optional<bool> on = r.ok() && r.json.value("on").isBool()
            ? std::optional<bool>(r.json.value("on").toBool()) : std::nullopt;
        if (!on) nextFsQueryAt_ = monoMs() + 6000;  // was scheduled for a state that was still known
        if (wmaeFullSpeed_ != on) { wmaeFullSpeed_ = on; refreshDevice(); }
    });
}

void HomeTab::clearFullSpeed() {
    if (fullSpeedOn_ == false) return;
    // Unknown is not off: the target would have no effect under a Full Speed that is on.
    if (fullSpeed_ && (fullSpeedWmae_ || !fullSpeedFile_.isEmpty())) { setDevice("fan_fullspeed", "0"); return; }
    if (fullSpeedOn_) showStatus(tr("The EC's Full Speed mode is on and this kernel cannot turn it off — see the note under the fans."), 10000);
}

void HomeTab::setDevice(const QString &key, const QString &value) {
    if (privileged::coSearchActive() && key.startsWith(QLatin1String("charge_"))) {
        showStatus(privileged::coSearchUnavailable(), 5000);
        return;
    }
    if (key.startsWith(QLatin1String("fan"))) {
        if (fanRecovery_ && value != QLatin1String("0")) {
            showStatus(tr("Fan recovery is not yet verified; manual request blocked."), 8000);
            return;
        }
        fanTouched_ = true;
        fanWatchFailed_ = false;
        const int rpm = value.toInt();
        // Arm conservatively for a low target request; disarm only on read-back.
        const auto row = std::find_if(fans_.cbegin(), fans_.cend(), [&](const FanRow &f) { return f.key == key; });
        if (row != fans_.cend()) {
            if (rpm > 0 && row->max <= 0) { showStatus(tr("Fan maximum unavailable."), 8000); return; }
            if (rpm > 0 && rpm < row->max) noteFanTarget(key, rpm);
        }
    }
    // One pkexec at a time: rapid clicks would otherwise stack polkit dialogs
    // and race on the same sysfs file. Later clicks on a key replace earlier ones.
    if (devicePending_ > 0) {
        for (auto &q : deviceQueue_) if (q.first == key) { q.second = value; return; }
        deviceQueue_.append({key, value});
        return;
    }
    ++devicePending_;
    if (fanRetryBtn_) fanRetryBtn_->setEnabled(false);
    operations::notifyChanged();
    ++deviceGen_;
    const QJsonObject req{{"device", key}, {"value", value}};
    privileged::run(helperPath(), req, this, [this, key, value](const privileged::Result &r) {
        --devicePending_;
        operations::notifyChanged();
        ++deviceGen_;
        if (fanRetryBtn_) fanRetryBtn_->setEnabled(devicePending_ == 0);
        if (key == QLatin1String("fan_fullspeed") && fullSpeedWmae_) {
            const QString eff = r.json.value("effective").toString();
            if (r.ok() && (eff == QLatin1String("0") || eff == QLatin1String("1"))) wmaeFullSpeed_ = eff == QLatin1String("1");
            else wmaeFullSpeed_.reset();
        }
        if (r.ok()) {
            const QString eff = r.json.value("effective").toString();
            // charge_types reads back as "Standard [Fast] Long_Life": the bracketed word is what the firmware
            // really selected. A write that the EC accepted but did not keep (e.g. Fast refused on battery)
            // used to look like a success and then silently snap back.
            const int a = eff.indexOf('['), b = eff.indexOf(']');
            const bool bracketed = key == QLatin1String("charge_type") || key == QLatin1String("charge_behaviour");
            QString got = bracketed ? ((a >= 0 && b > a) ? eff.mid(a + 1, b - a - 1) : QString()) : eff;
            // The limit reads back as a number: a firmware that rounds or refuses it shows here, not as success.
            if (key == QLatin1String("charge_end_threshold") && !eff.trimmed().isEmpty()) got = eff.trimmed();
            if (got.isEmpty()) showStatus(tr("%1: requested %2; effective state is unknown").arg(key, value), 10000);
            else if (got != value) showStatus(tr("%1: asked for %2, the firmware kept %3").arg(key, value, got), 10000);
            else showStatus(QStringLiteral("%1 → %2").arg(key, eff));
        }
        else showStatus(tr("%1 failed: %2").arg(key, r.message()), 8000);
        // The write was just authorised, so starting the watch asks for nothing more.
        if (r.ok() && key.startsWith(QLatin1String("fan"))) syncFanWatch(true);
        if (!deviceQueue_.isEmpty()) {
            const auto next = deviceQueue_.takeFirst();
            setDevice(next.first, next.second);
            return;
        }
        if (key.startsWith(QLatin1String("fan")) || fanRecovery_) refreshDevice(); // safety readback
        else refreshDeviceAsync();
        if (fanRecovery_) {
            const auto msg = tr("Fan Auto recovery is not verified. Check fan targets; manual writes remain blocked.");
            showStatus(msg, 0);
            fanRecoveryAlerted_ = true;
            Q_EMIT alert(tr("Fan recovery unverified"), msg);
        }
    });
}

void HomeTab::noteFanTarget(const QString &key, int rpm) {
    const auto row = std::find_if(fans_.cbegin(), fans_.cend(), [&](const FanRow &f) { return f.key == key; });
    if (row == fans_.cend() || rpm < 0) return;  // missing data never clears the guard
    if (rpm > 0 && (row->max <= 0 || rpm < row->max)) lowManualFans_.insert(key);
    else lowManualFans_.remove(key);
    if (!fanGuard_) {
        fanGuard_ = new QTimer(this);
        fanGuard_->setInterval(FAN_GUARD_POLL_MS);
        connect(fanGuard_, &QTimer::timeout, this, &HomeTab::checkFanGuard);
    }
    if (lowManualFans_.isEmpty() && !fanRecovery_) { fanGuard_->stop(); fanGuardMisses_ = 0; }
    else if (!fanGuard_->isActive()) fanGuard_->start();
    syncFanWatch(silentAccess());  // without it, starting would raise a password prompt nobody asked for
    guardGpuTemperature();
}

void HomeTab::syncFanWatch(bool mayStart) {
    if (!hasGuardedFans()) {
        if (!fanWatch_) return;
        fanWatch_->stop("release\n");
        std::exchange(fanWatch_, nullptr)->deleteLater();
        return;
    }
    if (fanWatch_ || fanWatchFailed_ || !mayStart) return;
    QString launcher = privileged::pkexecPath();
#ifdef CENTURION_HOME_TEST
    launcher = QCoreApplication::applicationFilePath();  // the test binary plays the helper
#endif
    fanWatch_ = new HelperStream(this);
    connect(fanWatch_, &HelperStream::ended, this, [this, watch = fanWatch_](const QString &) {
        if (fanWatch_ != watch) return;
        std::exchange(fanWatch_, nullptr)->deleteLater();
        fanWatchFailed_ = true;
        showStatus(tr("The fan crash guard is not running: if Centurion crashes, a fixed fan speed stays."), 10000);
    });
    fanWatch_->start(launcher, QStringLiteral("legion-profile-helper"), {}, {QStringLiteral("--fan-guard")});
}

/// A fixed speed nobody can check against a temperature is not left standing.
bool HomeTab::fanGuardBlind(bool readable) {
    fanGuardMisses_ = readable ? 0 : fanGuardMisses_ + 1;
    if (fanGuardMisses_ < FAN_GUARD_BLIND_POLLS) return false;
    fanGuardMisses_ = 0;
    return true;
}

void HomeTab::checkFanGuard() {
    if (fanRecovery_) {
        // Never stack recovery requests or repeatedly prompt for authentication.
        if (devicePending_ == 0) {
            // A later read can confirm recovery without another privileged write.
            refreshDevice();
            if (fanRecovery_ && silentAccess() && fanRecoveryAttempts_ < 3)
                requestFanRecovery();
        }
        return;
    }
    if (lowManualFans_.isEmpty()) { fanGuard_->stop(); return; }
    guardGpuTemperature();
    refreshGuardLimits();
    const auto cpuTemp = sysinfo::cpuTempC();
    const double cpu = cpuTemp.value_or(0);
    probeDgpu();
    // A device absent at startup can be restored later. Keep this passive
    // discovery local to the guard; the dashboard's card lifetime is separate.
    QString runtimePath = dgpuRuntimeStatus_;
    if (runtimePath.isEmpty() || !QFileInfo::exists(QDir::cleanPath(QFileInfo(runtimePath).absolutePath() + QStringLiteral("/..")))) {
        const auto pci = nvidiaPciDir();
        runtimePath = pci.isEmpty() ? QString() : pci + QStringLiteral("/power/runtime_status");
    }
    const auto runtime = runtimePath.isEmpty() ? std::optional<QString>{} : pp::readText(runtimePath);
    const bool gpuAbsent = runtimePath.isEmpty();
    const bool gpuRequired = !gpuAbsent && (!runtime || *runtime != QLatin1String("suspended"));
    const bool gpuFresh = runtimePath == dgpuRuntimeStatus_ && runtime && *runtime == QLatin1String("active") && ecGpuTemp_ > 0 && ecFresh();
    const int gpu = gpuFresh ? ecGpuTemp_ : 0;
    const bool blind = fanGuardBlind(cpuTemp.has_value() && (!gpuRequired || gpuFresh));
    const auto limit = [&](const char *key) {
        const int value = fwLimits_.value(QString::fromLatin1(key));
        return value > 0 && monoMs() - fwLimitsAt_ < 15000 ? std::min(FAN_GUARD_C, double(value)) : FAN_GUARD_C;
    };
    const bool cpuHot = cpuTemp && cpu >= limit("cpu_temp");
    const bool gpuHot = gpuFresh && gpu >= limit("gpu_temp");
    if (!cpuHot && !gpuHot && !blind) return;
    const QString msg = blind ? tr("A required temperature is unavailable with a fixed fan speed; requesting Auto recovery.")
        : tr("%1 reached %2 °C with a fixed fan speed; requesting Auto recovery.")
            .arg(gpuHot && (!cpuHot || gpu > cpu) ? QStringLiteral("GPU") : QStringLiteral("CPU"))
            .arg(gpuHot && (!cpuHot || gpu > cpu) ? double(gpu) : cpu, 0, 'f', 0);
    fanRecoveryAlerted_ = true;
    Q_EMIT alert(tr("Fan recovery requested"), msg);
    // Full Speed drives the fans in the Custom profile only.
    fanRecoveryKeepsFullSpeed_ = (fullSpeedWmae_ ? wmaeFullSpeed_.value_or(false) : fullSpeedOn_.value_or(false))
        && currentProfile() == QStringLiteral("custom");
    requestFanRecovery();
}

void HomeTab::requestFanRecovery() {
    if (fans_.isEmpty() && !fullSpeedWmae_ && fullSpeedFile_.isEmpty()) return;
    fanRecovery_ = true;
    ++fanRecoveryAttempts_;
    refreshFanLock();
    if (fanActions_ && fanRetryBtn_) fanActions_->setCurrentWidget(fanRetryBtn_);
    // Drop queued fan writes; the in-flight command cannot be cancelled safely,
    // so follow it immediately with the recovery batch, ahead of unrelated writes.
    QList<QPair<QString, QString>> recovery;
    if (!fanRecoveryKeepsFullSpeed_ && (fullSpeedWmae_ || !fullSpeedFile_.isEmpty())) recovery.append({QStringLiteral("fan_fullspeed"), QStringLiteral("0")});
    for (const FanRow &f : std::as_const(fans_)) recovery.append({f.key, QStringLiteral("0")});
    for (const auto &q : std::as_const(deviceQueue_))
        if (!q.first.startsWith(QLatin1String("fan"))) recovery.append(q);
    deviceQueue_ = std::move(recovery);
    if (!fanGuard_) {
        fanGuard_ = new QTimer(this);
        fanGuard_->setInterval(FAN_GUARD_POLL_MS);
        connect(fanGuard_, &QTimer::timeout, this, &HomeTab::checkFanGuard);
    }
    if (!fanGuard_->isActive()) fanGuard_->start();
    showStatus(tr("Requesting all fans to Auto; waiting for firmware verification."), 0);
    if (devicePending_ == 0 && !deviceQueue_.isEmpty()) {
        const auto next = deviceQueue_.takeFirst();
        setDevice(next.first, next.second);
    }
}

// ── Profile buttons ─────────────────────────────────────────────────────────

void HomeTab::showStatus(const QString &msg, int timeoutMs) {
    status_->setText(msg);
    status_->setToolTip(msg);
    if (statusTimer_) { statusTimer_->stop(); if (timeoutMs > 0) statusTimer_->start(timeoutMs); }
}

void HomeTab::updateDescription(const std::optional<QString> &p) {
    if (description_) description_->setText(p ? profileDescription(*p) : QString());
    if (medal_) medal_->setProfile(pp::meaning(p.value_or(QString())));
    if (medalName_) medalName_->setText(p ? profileLabel(*p) : QStringLiteral("—"));
}

void HomeTab::rebuild() {
    for (QPushButton *b : std::as_const(buttons_)) group_->removeButton(b);
    buttons_.clear();
    description_ = nullptr;
    limiter_ = nullptr;
    medal_ = nullptr;
    medalName_ = nullptr;
    for (int row = 0; row < grid_->rowCount(); ++row) grid_->setRowStretch(row, 0);
    for (int column = 0; column < grid_->columnCount(); ++column) grid_->setColumnStretch(column, 0);
    while (QLayoutItem *it = grid_->takeAt(0)) {
        if (QWidget *w = it->widget()) { w->hide(); w->deleteLater(); }
        delete it;
    }
    handler_ = pp::primaryHandler();

    if (!pp::available()) {
        grid_->addWidget(muted(
            tr("No power-profile interface found. This usually means the lenovo-wmi-gamezone (or legion-laptop) "
               "platform driver is not loaded. CPU and GPU limits can still be set from the Firmware Attributes tab.")), 0, 0);
        return;
    }
    const QStringList profiles = pp::offeredProfiles(handler_);
    const auto current = pp::currentProfile(handler_);
    int i = 0;
    const bool studio = theme::experimentalEnabled();
    // Experimental: medallion, name and words in the middle, the keys as one row of round ones along the foot.
    // Alone on its row the card keeps the keys and the words only.
    const int keyRow = studio && !profilesAcross_ ? 4 : 0;
    for (const QString &name : profiles) {
        auto *b = profileButton(profileLabel(name), name);
        b->setProperty("profile", name);
        b->setToolTip(profileDescription(name, name));
        b->setChecked(current == name);
        b->setEnabled(!applying_ && !privileged::coSearchActive());
        group_->addButton(b);
        buttons_.insert(name, b);
        if (profilesAcross_ || studio) {
            grid_->setColumnStretch(i, 1);
            grid_->addWidget(b, keyRow, i++);
            continue;
        }
        grid_->setRowStretch(i, 1);
        grid_->addWidget(b, i++, 0);
    }
    const int span = profilesAcross_ || studio ? std::max(1, i) : 1;
    if (keyRow) {
        medal_ = new homeparts::PowerMedal;
        grid_->addWidget(medal_, 0, 0, 1, span);
        grid_->setRowStretch(0, 1);
        medalName_ = new QLabel;
        medalName_->setProperty("role", "hero");
        medalName_->setAlignment(Qt::AlignCenter);
        grid_->addWidget(medalName_, 1, 0, 1, span);
        i = 2;
    } else if (profilesAcross_) i = 1;
    else grid_->setColumnStretch(0, 1);
    description_ = muted(QString());
    grid_->addWidget(description_, i, 0, 1, span);
    limiter_ = new QLabel(limiterText_);
    limiter_->setTextFormat(Qt::PlainText);
    limiter_->setWordWrap(true);
    limiter_->setProperty("tone", limiterTone_);
    limiter_->setToolTip(tr("Compares the live CPU and GPU temperatures with the firmware's temperature targets "
                            "and the CPU package power with its sustained limit (PL1). Firmware Attributes tab: the values."));
    limiter_->setVisible(!limiterText_.isEmpty());
    grid_->addWidget(limiter_, i + 1, 0, 1, span);
    if (studio) for (QLabel *l : {description_, limiter_}) l->setAlignment(Qt::AlignCenter);
    if (!studio) grid_->setRowStretch(i + 2, 1);
    updateDescription(current);
    if (!current) showStatus(tr("Could not read the current power profile."));
}

void HomeTab::refreshSelection() {
    if (applying_) return;  // don't move the checkmark under a pending polkit dialog
    const auto current = pp::currentProfile(handler_);
    if (!current) {
        group_->setExclusive(false);
        for (auto *b : std::as_const(buttons_)) b->setChecked(false);
        group_->setExclusive(true);
        updateDescription(std::nullopt);
        return;
    }
    if (QPushButton *b = buttons_.value(*current)) {
        if (!b->isChecked()) { b->setChecked(true); updateDescription(current); if (!fans_.isEmpty()) refreshDeviceAsync(); }
    } else {
        rebuild();  // a hidden mode became active (hotkey) — give it a button
    }
}

void HomeTab::applyProfile(const QString &profile) {
    if (privileged::coSearchActive()) { showStatus(privileged::coSearchUnavailable(), 5000); return; }
    if (applying_) return;
    const auto previous = pp::currentProfile(handler_);
    QJsonObject req{{"profile", profile}};
    if (handler_) req.insert("handler", handler_->node);

    applying_ = true;
    operations::notifyChanged();
    for (QPushButton *b : std::as_const(buttons_)) b->setEnabled(false);
    showStatus(tr("Switching to %1…").arg(profileLabel(profile)), 0);

    privileged::run(helperPath(), req, this, [this, profile, previous](const privileged::Result &r) {
        applying_ = false;
        operations::notifyChanged();
        for (QPushButton *b : std::as_const(buttons_)) b->setEnabled(!privileged::coSearchActive());
        pp::Watcher::instance().check();  // don't wait for the notification to update everyone
        if (!r.reached) {
            showStatus(QString());
            QMessageBox::critical(this, tr("Authorization failed"), r.error);
            refreshSelection();
            return;
        }
        if (!r.ok()) {
            showStatus(QString());
            QMessageBox::critical(this, tr("Could not switch profile"), r.message().isEmpty() ? tr("unknown error") : r.message());
            rebuild();
            return;
        }
        // The final observation, not the requested value or the earlier helper
        // read-back, owns the displayed profile and the firmware readiness signal.
        const auto readBack = pp::currentProfile(handler_);
        if (!readBack || readBack->isEmpty()) {
            group_->setExclusive(false);
            for (auto *b : std::as_const(buttons_)) b->setChecked(false);
            group_->setExclusive(true);
            updateDescription(std::nullopt);
            showStatus(tr("Requested %1, but the final profile read-back is unknown.").arg(profileLabel(profile)), 8000);
            return;
        }
        const QString effective = *readBack;
        if (QPushButton *b = buttons_.value(effective)) {
            b->setChecked(true);
            updateDescription(effective);
        } else rebuild();
        if (effective != profile)
            showStatus(tr("Requested %1, but the firmware settled on %2.").arg(profileLabel(profile), profileLabel(effective)));
        else
            showStatus(tr("Power profile set to %1 — in effect now (read back).").arg(profileLabel(effective)));
        if (previous != effective) Q_EMIT profileChanged(effective);
    }, 60000);
}

// ── first show: GPU mode read-back, guard banner ─────────────────────────────

void HomeTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
#ifndef CENTURION_HOME_TEST
    // Start-up helper reads wait for the first show: with the app starting hidden in the
    // tray they raised a password prompt out of nowhere at security levels 2/3.
    for (const auto &f : std::exchange(onFirstShow_, {})) f();
    refreshSelection();
#endif
    if (!liveContext_) liveContext_ = std::make_shared<QObject>();
    startLive();
    updateCameraDemand();
#ifndef CENTURION_HOME_TEST
    refreshGuard();
    if (gpuMode_ && !gpuModeRead_ && !gpuMode_->property("writePending").toBool()) readGpuMode();
#endif
}

void HomeTab::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    live_->stop();
    deviceReadAgain_ = false;
    // Only a window of its own keeps the session: a chart on this page goes with it.
    const bool monitor = monitorVisible() && temperaturePlot_->window() != window();
    if (!monitor) liveContext_.reset();
    updateCameraDemand();
    QTimer::singleShot(0, this, &HomeTab::updateCameraDemand);
    limiterText_.clear();
    if (limiter_) limiter_->hide();
    // Queued telemetry is cancelled immediately. Keep the device worker slot
    // occupied until completion so rapid tab changes cannot stack EC reads.
    if (!monitor && livePhase_ == LivePhase::WaitingForTelemetry) livePhase_ = LivePhase::Idle;
    if (!keepEcStream()) stopEcStream();
}

// The guard needs the GPU temperature as well while Home is hidden (tray, minimized window).
void HomeTab::guardGpuTemperature() {
#ifndef CENTURION_HOME_TEST
    if (onscreen::visible(this)) return;  // Home runs the stream itself
    if (!keepEcStream()) { stopEcStream(); return; }
    probeDgpu();
    checkEcStream();
    // Unattended: never a password prompt.
    if (!dgpuRuntimeStatus_.isEmpty() && !ecStream_ && silentAccess()) startEcStream();
#endif
}

void HomeTab::startLive() {
    readPanelExtras();
    refreshLive();
    live_->start();
#ifndef CENTURION_HOME_TEST
    // refreshLive() probed the dGPU; the EC stream only makes sense next to one.
    // …or next to the Lenovo capability interface (EC fan speeds, charger check).
    if ((!dgpuRuntimeStatus_.isEmpty() || wmiHas("DC2A8805-3A8C-41BA-A6F7-092E0089CD3B")) && !ecStream_) startEcStream(true);
#endif
}

// Nobody looks at Home, but something else still reads the stream: the quick panel's GPU temperature, or the
// fan guard, which watches the GPU temperature while a fixed fan speed below the maximum is set.
bool HomeTab::keepEcStream() const {
    return monitorVisible() || (gpuLease_ && gpuLease_->isActive()) || !lowManualFans_.isEmpty() || fanRecovery_;
}

void HomeTab::setSceneEngine(SceneEngine *eng) {
    if (!eng) return;
    connect(eng, &SceneEngine::powerSourceChanged, this, [this](bool) {
        ++fwLimitsGen_;
        fwLimits_.clear();
        fwLimitsAt_ = std::numeric_limits<qint64>::min() / 2;
        limiterText_.clear();
        if (limiter_) limiter_->hide();
    });
    if (!pauseBanner_) return;
    pauseBanner_->setVisible(eng->paused());
    connect(eng, &SceneEngine::pausedChanged, pauseBanner_, &QWidget::setVisible);
    connect(resumeScenes_, &QPushButton::clicked, this, [this, eng] {
        QString err;
        if (!eng->setPaused(false, &err)) showStatus(tr("Could not resume scenes: %1").arg(err), 8000);
    });
}

void HomeTab::refreshGuard() {
    const QString boot = scenes::bootGuardReason(), login = scenes::loginGuardReason();
    QStringList lines;
    if (!boot.isEmpty()) lines << tr("<b>Boot presets paused</b> — %1.").arg(boot.toHtmlEscaped());
    if (!login.isEmpty()) lines << tr("<b>Automatic scenes paused</b> — %1.").arg(login.toHtmlEscaped());
    guardText_->setText(lines.join("<br>") + (lines.isEmpty() ? QString()
                : tr("<br><span style='color:%1'>Lower the offending undervolt / curve, then resume.</span>").arg(theme::FG_DIM)));
    resumeBoot_->setVisible(!boot.isEmpty());
    resumeLogin_->setVisible(!login.isEmpty());
    guardBanner_->setVisible(!lines.isEmpty());
}

static QString modeLabel(const QString &m) { return m == QLatin1String("dgpu") ? HomeTab::tr("dGPU only") : HomeTab::tr("hybrid"); }

void HomeTab::readGpuMode() {
    if (!gpuMode_ || gpuMode_->property("writePending").toBool()) return;
    gpuModeRead_ = true;
    const auto gen = ++gpuModeReadGen_;
    gpuMode_->setProperty("modeAvailable", false);
    gpuMode_->setEnabled(false);
    privileged::run(privileged::helperPath("legion-gpu-helper"), QJsonObject{{"op", "gpu_mode"}}, this,
                    [this, gen](const privileged::Result &r) {
        if (gen != gpuModeReadGen_ || gpuMode_->property("writePending").toBool()) return;
        if (muxWriting_) { muxWriting_ = false; operations::notifyChanged(); }
        const QJsonObject j = r.json;
        const QString active = j.value("active").toString(), next = j.value("next_boot").toString();
        const bool pending = j.value("reboot_pending").toBool();
        if (!r.ok() || !j.value("supported").toBool() || gpuMode_->findData(active) < 0 || gpuMode_->findData(next) < 0) {
            const QSignalBlocker b(gpuMode_);
            gpuMode_->setCurrentIndex(-1);
            gpuMode_->setPlaceholderText(tr("GPU mode unavailable"));
            gpuMode_->setToolTip(r.ok() ? tr("GPU mode not supported or not readable.") : r.message());
            theme::setSheet(gpuMode_, QString());
            gpuModeRead_ = r.ok() && !j.value("supported").toBool(); // retry transient/invalid reads on next show
            return;
        }
        {
            const QSignalBlocker b(gpuMode_);
            gpuMode_->setItemText(0, tr("Hybrid (iGPU + NVIDIA)"));
            gpuMode_->setItemText(1, tr("dGPU only (MUX → NVIDIA)"));
            const int i = gpuMode_->findData(next);
            if (pending) gpuMode_->setItemText(i, gpuMode_->itemText(i) + tr("  — after reboot (running %1)").arg(modeLabel(active)));
            gpuMode_->setCurrentIndex(i);
        }
        theme::setSheet(gpuMode_, pending ? QStringLiteral("QComboBox { color: %1; }").arg(theme::WARN) : QString());
        gpuMode_->setProperty("modeAvailable", true);
        gpuMode_->setEnabled(!privileged::coSearchActive() && !gpuMode_->property("writePending").toBool());
    }, 60000);
}

void HomeTab::setGpuMode(const QString &mode, bool force) {
    if (!gpuMode_ || (mode != QLatin1String("hybrid") && mode != QLatin1String("dgpu"))) return;
    if (privileged::coSearchActive()) { showStatus(privileged::coSearchUnavailable(), 5000); return; }
    if (!force) {
        const QString msg = mode == QLatin1String("hybrid")
            ? tr("Switch to Hybrid at the next boot?\n\nThe AMD iGPU will drive the internal display; the NVIDIA GPU can "
                 "power off when idle. Games run on NVIDIA via PRIME render offload (prime-run / __NV_PRIME_RENDER_OFFLOAD=1).\n\n"
                 "An X11 config that forces the NVIDIA GPU as primary can leave the desktop black in Hybrid — "
                 "Wayland sessions are unaffected. If anything goes wrong, the BIOS setup (F2) has the same switch.")
            : tr("Switch to dGPU only at the next boot?\n\nThe internal display is wired straight to the NVIDIA GPU (lowest "
                 "latency, G-SYNC on the panel). The iGPU is hidden and the NVIDIA GPU never powers off — shorter battery life.");
        if (QMessageBox::question(this, tr("GPU mode"), msg) != QMessageBox::Yes) { readGpuMode(); return; }
    }
    if (privileged::coSearchActive()) { readGpuMode(); return; }
    ++gpuModeReadGen_;
    muxWriting_ = true;
    gpuMode_->setProperty("modeAvailable", false);
    gpuMode_->setProperty("writePending", true);
    gpuMode_->setEnabled(false);
    { const QSignalBlocker b(gpuMode_); gpuMode_->setCurrentIndex(-1); }
    operations::notifyChanged();
    // A MUX change persists in firmware: legion-firmware-helper, password every time, after a safety copy.
    prewrite::backupThen(QStringLiteral("gpumux"), this, [this, mode, force] {
        if (privileged::coSearchActive()) {
            gpuMode_->setProperty("writePending", false);
            readGpuMode();
            return;
        }
        privileged::run(privileged::helperPath(privileged::FIRMWARE_HELPER), QJsonObject{{"op", "set_gpu_mode"}, {"mode", mode}, {"force", force}}, this,
                        [this, mode](const privileged::Result &r) {
            gpuMode_->setProperty("writePending", false);
            // Keep disabled until an authoritative read succeeds.
            if (r.reached && r.json.value("needs_force").toBool()) {
                const auto a = QMessageBox::warning(this, tr("GPU mode — iGPU driver missing"), r.message() +
                    tr("\n\nSwitch anyway? Only do this if you are about to boot a kernel that has the iGPU driver, "
                       "or you know how to switch back in the BIOS setup (F2)."), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                if (a == QMessageBox::Yes && !privileged::coSearchActive()) setGpuMode(mode, true); else readGpuMode();
                return;
            }
            // A dialog, not the 10 s status line: after a password prompt a failure
            // that only flashes by looks as if the switch was silently ignored.
            if (!r.ok()) { QMessageBox::warning(this, tr("GPU mode"), tr("The GPU mode was not changed:\n\n%1").arg(r.message())); readGpuMode(); return; }
            const QString note = r.json.value("note").toString();
            showStatus(!note.isEmpty() ? note : r.json.value("reboot_pending").toBool() ? tr("GPU mode requested — reboot to switch.") : tr("GPU mode unchanged."), 10000);
            readGpuMode();
        }, privileged::FIRMWARE_TIMEOUT_MS);
    });
}

// ── iGPU mode, Panel Over Drive ─────────────────────────────────────────────

static void showIgpuMode(QComboBox *box, int index) {
    box->setCurrentIndex(index);
    box->setProperty("applied", index);
}

void HomeTab::syncPanelLock() {
    const bool unlocked = unlock::Manager::instance().unlocked(), searching = privileged::coSearchActive();
    // One at a time: iGPU only takes the card away that the other one brings back.
    const bool busy = igpuMode_->property("writePending").toBool() || dgpuBack_->property("writePending").toBool();
    igpuMode_->setEnabled(unlocked && !searching && !busy);
    dgpuBack_->setEnabled(!searching && !busy);
    panelOd_->setEnabled(unlocked && !panelOd_->property("writePending").toBool());
}

// Both can change elsewhere (scenes, Windows, Fn keys, sleep): read whenever Home comes on screen and after a resume.
// Only the first read may ask for a password.
void HomeTab::readPanelExtras(bool first) {
    if (!igpuMode_ || panelReadPending_ || sleeping_ || (!first && !silentAccess())
        || igpuMode_->property("writePending").toBool() || panelOd_->property("writePending").toBool()) return;
    panelReadPending_ = true;
    const auto gen = panelGen_;
    privileged::run(privileged::helperPath("legion-gpu-helper"), QJsonObject{{"op", "panel_extras"}}, this, [this, gen, first](const privileged::Result &r) {
        panelReadPending_ = false;
        if (gen != panelGen_) { readPanelExtras(); return; }  // a write or a suspend since: the answer is old
        const auto mode = r.json.value("igpu_mode"), od = r.json.value("od");
        const bool modeKnown = r.ok() && r.json.value("igpu_supported").toBool() && mode.isDouble();
        const bool odKnown = r.ok() && od.isBool();
        // The helper calls an unreadable Over Drive unsupported: a later miss does not take the Scenes row away.
        if (r.ok() && (first || odKnown)) notePanelOd(odKnown);
        // A row appears with its first reading; from then on a missing one is shown as unknown.
        if (modeKnown) { igpuLabel_->show(); igpuMode_->show(); dgpuBack_->show(); }
        if (odKnown) panelOd_->show();
        if (!igpuMode_->view()->isVisible()) showIgpuMode(igpuMode_, modeKnown ? igpuMode_->findData(mode.toInt()) : -1);
        panelOdOn_ = odKnown ? std::optional<bool>(od.toBool()) : std::nullopt;
        showKnown(panelOd_, panelOdOn_);
    });
}

void HomeTab::setIgpuMode(int i, bool force) {
    const auto revert = [this] { igpuMode_->setCurrentIndex(igpuMode_->property("applied").toInt()); };
    if (privileged::coSearchActive() || igpuMode_->property("writePending").toBool()) { revert(); return; }
    const auto pending = [this](bool on) {
        ++panelGen_;
        igpuMode_->setProperty("writePending", on);
        syncPanelLock();
    };
    pending(true);
    // The helper refuses "iGPU only" where it would black the screen
    // (dGPU/MUX mode, no amdgpu); the user can still insist.
    // The forced override is a firmware-helper call: it asks for the password, after a safety copy.
    auto send = [this, i, force, revert, pending] {
        privileged::run(privileged::helperPath(force ? privileged::FIRMWARE_HELPER : "legion-gpu-helper"),
                        QJsonObject{{"op", "set_igpu_mode"}, {"mode", igpuMode_->itemData(i).toInt()}, {"force", force}}, this,
                        [this, i, revert, pending](const privileged::Result &r) {
            pending(false);
            if (r.ok()) {
                showIgpuMode(igpuMode_, i);
                // Back to Default: the firmware returns the card; rescan + load the driver.
                if (igpuMode_->itemData(i).toInt() == 0) restoreDgpu(false);
                return;
            }
            revert();
            if (r.reached && r.json.value("needs_force").toBool()) {
                if (QMessageBox::warning(this, tr("iGPU mode"), r.message() + tr("\n\nApply anyway? (asks for the administrator password)"),
                                         QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes) {
                    igpuMode_->setCurrentIndex(i);
                    setIgpuMode(i, true);
                }
                return;
            }
            QMessageBox::warning(this, tr("iGPU mode"), r.message());
        }, force ? privileged::FIRMWARE_TIMEOUT_MS : 60000);
    };
    if (force) prewrite::backupThen(QStringLiteral("igpu"), this, send);
    else send();
}

/// `announce`: the user pressed the button, so success is reported as well. A failure always is.
void HomeTab::restoreDgpu(bool announce) {
    if (privileged::coSearchActive() || dgpuBack_->property("writePending").toBool()) return;
    dgpuBack_->setProperty("writePending", true);
    syncPanelLock();
    privileged::run(privileged::helperPath("legion-gpu-helper"), QJsonObject{{"op", "dgpu_restore"}}, this, [this, announce](const privileged::Result &r) {
        dgpuBack_->setProperty("writePending", false);
        syncPanelLock();
        if (!r.ok()) {
            if (QMessageBox::warning(this, QStringLiteral("NVIDIA"), tr("The NVIDIA GPU was not brought back:\n\n%1").arg(r.message()),
                                     QMessageBox::Retry | QMessageBox::Close, QMessageBox::Close) == QMessageBox::Retry) restoreDgpu(announce);
            return;
        }
        Q_EMIT dgpuRestored();
        const QString note = r.json.value("note").toString();
        if (announce) QMessageBox::information(this, QStringLiteral("NVIDIA"), note.isEmpty() ? tr("NVIDIA driver loaded.") : tr("%1; driver loaded.").arg(note));
    }, 90000);
}

void HomeTab::setPanelOd(bool on) {
    ++panelGen_;
    panelOd_->setProperty("writePending", true);
    syncPanelLock();
    privileged::run(privileged::helperPath("legion-gpu-helper"), QJsonObject{{"op", "set_panel_od"}, {"on", on}}, this, [this, on](const privileged::Result &r) {
        ++panelGen_;
        panelOd_->setProperty("writePending", false);
        if (r.ok()) panelOdOn_ = on;
        showKnown(panelOd_, panelOdOn_);
        syncPanelLock();
        if (!r.ok()) QMessageBox::warning(this, tr("Panel Over Drive"), r.message());
    });
}
