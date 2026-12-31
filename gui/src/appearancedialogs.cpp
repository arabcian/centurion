#include "appearancedialogs.h"

#include "pageparts.h"
#include "theme.h"
#include "themepicker.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

static QString tr(const char *text) { return QCoreApplication::translate("HomeTab", text); }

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

}  // namespace

QString appearance::pickTheme(QWidget *parent, const QString &current) {
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("themeGallery")); dlg.setWindowTitle(tr("Theme Gallery")); dlg.resize(712, 560);
    auto *layout = new QVBoxLayout(&dlg);
    auto *search = new QLineEdit; search->setPlaceholderText(tr("Search themes…")); search->setClearButtonEnabled(true); layout->addWidget(search);
    auto *family = new QComboBox; family->addItems({tr("All themes"), tr("Dark themes"), tr("Light themes"), theme::experimentalEnabled() ? tr("Futuristic themes") : tr("Pastel themes")}); layout->addWidget(family);
    auto *list = new QListWidget; layout->addWidget(list, 1);
    list->setViewMode(QListView::IconMode); list->setMovement(QListView::Static); list->setResizeMode(QListView::Adjust);
    list->setUniformItemSizes(true); list->setMouseTracking(true); list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setItemDelegate(new themepicker::CardDelegate(list));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel); layout->addWidget(buttons);
    const auto rebuild = [=] {
        const auto previous = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : current;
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
    QObject::connect(search, &QLineEdit::textChanged, &dlg, rebuild); QObject::connect(family, &QComboBox::currentIndexChanged, &dlg, rebuild);
    QObject::connect(list, &QListWidget::currentItemChanged, &dlg, [=](QListWidgetItem *item) { buttons->button(QDialogButtonBox::Ok)->setEnabled(item!=nullptr); });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept); QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(list, &QListWidget::itemDoubleClicked, &dlg, &QDialog::accept);
    rebuild(); QTimer::singleShot(0, list, [list] { list->scrollToItem(list->currentItem(), QAbstractItemView::PositionAtCenter); });
    if (dlg.exec()!=QDialog::Accepted || !list->currentItem()) return {};
    return list->currentItem()->data(Qt::UserRole).toString();
}

void appearance::auditContrast(QWidget *parent, const QString &palette) {
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("paletteContrastAudit")); dlg.setWindowTitle(tr("Palette Contrast Audit")); dlg.resize(840, 560);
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
    QObject::connect(showAll, &QPushButton::clicked, onlyFail, [onlyFail] { onlyFail->setChecked(false); });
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
    QObject::connect(picker, &QComboBox::currentIndexChanged, &dlg, rebuild); QObject::connect(onlyFail, &QCheckBox::toggled, &dlg, rebuild);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); layout->addWidget(buttons);
    picker->setCurrentIndex(qMax(0, picker->findData(palette))); rebuild(); dlg.exec();
}

bool appearance::editPalette(QWidget *parent, const QString &from) {
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("customTheme")); dlg.setWindowTitle(tr("Custom Theme")); dlg.resize(620, 620);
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
    fillColors(theme::paletteColors(from)); updateContrast();
    QObject::connect(table, &QTableWidget::cellChanged, &dlg, [table, updateContrast](int row, int column) {
        if (column != 1) return;
        if (row == table->currentRow()) table->viewport()->update();
        updateContrast();
    });
    auto *tools = new QHBoxLayout;
    auto *pick = new QPushButton(tr("Pick Color…")); auto *import = new QPushButton(tr("Import JSON…")); auto *exportBtn = new QPushButton(tr("Export JSON…"));
    tools->addWidget(pick); tools->addWidget(import); tools->addWidget(exportBtn); tools->addStretch();
    auto *repair = new QPushButton(tr("Improve Token Contrast"));
    repair->setToolTip(tr("Adjust only failing foreground tokens. Surface colors are kept; changes stay in this draft until saved."));
    QObject::connect(repair, &QPushButton::clicked, &dlg, [&dlg, readColors, fillColors, updateContrast, table] {
        const auto colors=readColors();
        if (!theme::validCustomPalette(colors)) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Invalid RGB color.")); return; }
        const auto fixed=theme::repairPaletteContrast(colors);
        if (!fixed) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("No correction found without changing the surfaces. Edit the surface colors and try again.")); return; }
        { const QSignalBlocker blocker(table); fillColors(*fixed); }
        table->viewport()->update();
        updateContrast();
    });
    QObject::connect(pick, &QPushButton::clicked, &dlg, [table, &dlg] {
        const int row = table->currentRow(); if (row < 0) return;
        const QColor c = QColorDialog::getColor(QColor(table->item(row,1)->text()), &dlg);
        if (c.isValid()) table->item(row,1)->setText(c.name());
    });
    QObject::connect(import, &QPushButton::clicked, &dlg, [&dlg, fillColors] {
        const QString path = QFileDialog::getOpenFileName(&dlg, tr("Import Palette"), {}, tr("JSON files (*.json)")); if (path.isEmpty()) return;
        QFile f(path); QStringList colors;
        if (f.open(QIODevice::ReadOnly) && f.size() <= 16384) {
            const auto o = QJsonDocument::fromJson(f.read(16385)).object();
            if (o.value("version").toInt() == 1) for (const auto &v : o.value("colors").toArray()) colors << v.toString();
        }
        if (!theme::validCustomPalette(colors)) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Invalid palette file.")); return; }
        fillColors(colors);
    });
    QObject::connect(exportBtn, &QPushButton::clicked, &dlg, [&dlg, readColors] {
        const auto colors = readColors(); if (!theme::validCustomPalette(colors)) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Invalid RGB color.")); return; }
        const auto path = QFileDialog::getSaveFileName(&dlg, tr("Export Palette"), {}, tr("JSON files (*.json)")); if (path.isEmpty()) return;
        const auto bytes = QJsonDocument(QJsonObject{{"version",1},{"colors",QJsonArray::fromStringList(colors)}}).toJson();
        QSaveFile f(path); if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) QMessageBox::warning(&dlg, tr("Custom Theme"), f.errorString());
    });
    layout->addWidget(table,1); layout->addLayout(tools); layout->addWidget(repair); layout->addWidget(contrast);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&dlg, readColors] {
        if (!theme::applyLiveCustomPreference(*qApp, readColors())) { QMessageBox::warning(&dlg, tr("Custom Theme"), tr("Could not save the palette.")); return; }
        dlg.accept();
    });
    layout->addWidget(buttons);
    return dlg.exec() == QDialog::Accepted;
}

void appearance::typography(QWidget *parent) {
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("typography")); dlg.setWindowTitle(tr("Typography"));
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
    QObject::connect(system,&QCheckBox::toggled,&dlg,refresh); QObject::connect(mono,&QCheckBox::toggled,&dlg,refresh); QObject::connect(family,&QFontComboBox::currentFontChanged,&dlg,refresh); QObject::connect(numeric,&QFontComboBox::currentFontChanged,&dlg,refresh); QObject::connect(points,&QSpinBox::valueChanged,&dlg,refresh);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel|QDialogButtonBox::Reset); layout->addWidget(buttons);
    QObject::connect(buttons->button(QDialogButtonBox::Reset),&QPushButton::clicked,&dlg,[=]{system->setChecked(true);mono->setChecked(false);points->setValue(theme::FONT_PT);refresh();});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dlg,[&]{ if (!theme::saveTypography({system->isChecked()?QString():family->currentFont().family(),mono->isChecked()?numeric->currentFont().family():QString(),points->value()})) { QMessageBox::warning(&dlg,tr("Typography"),tr("Could not save typography preferences.")); return; } dlg.accept(); });
    refresh();
    if (dlg.exec() == QDialog::Accepted && QMessageBox::question(parent,tr("Typography"),tr("Restart Centurion to apply typography preferences?")) == QMessageBox::Yes) theme::requestRestart();
}
