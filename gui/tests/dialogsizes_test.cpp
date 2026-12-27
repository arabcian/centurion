// What every dialog and every table shares: a least size that keeps texts and keys whole, never larger than the screen,
// columns that show their names, and a visible box in front of an entry that is not ticked.
#include "../src/dialogsizes.h"
#include "../src/tablefit.h"
#include "../src/theme.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed: %s (line %d)\n", #x, __LINE__); std::exit(1); } } while (false)

static void settle(QWidget &w) { w.show(); for (int i = 0; i < 6; ++i) QApplication::processEvents(); }

int main(int argc, char **argv) {
    qputenv("CENTURION_UI", argc > 1 ? argv[1] : "experimental");
    QTemporaryDir settings;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QApplication app(argc, argv);
    theme::load();
    theme::applyBase(app);
    theme::applySheet(app);
    app.installEventFilter(new DialogSizes(&app));
    const QSize room = app.primaryScreen()->availableGeometry().size();

    {   // A dialog that asks for a name shows a long one.
        const QString name = QStringLiteral("Gaming with a rather long scene name copy");
        QInputDialog ask;
        ask.setLabelText(QStringLiteral("Name"));
        ask.setTextValue(name);
        settle(ask);
        ask.resize(1, 1);
        settle(ask);
        const auto *edit = ask.findChild<QLineEdit *>();
        CHECK(edit && edit->width() >= edit->fontMetrics().horizontalAdvance(name));
    }
    {   // A text that wraps counts with its lines, also after it changed: the keys under it stay whole.
        QDialog dialog;
        auto *layout = new QVBoxLayout(&dialog);
        auto *words = new QLabel(QStringLiteral("One line."));
        words->setWordWrap(true);
        auto *keys = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        layout->addWidget(words);
        layout->addWidget(keys);
        const auto whole = [&] {
            settle(dialog);  // the new text is counted first
            dialog.resize(1, 1);
            settle(dialog);
            CHECK(words->height() >= words->heightForWidth(words->width()));
            for (auto *key : keys->buttons()) CHECK(key->height() >= key->minimumSizeHint().height() && dialog.rect().contains(QRect(key->mapTo(&dialog, QPoint()), key->size())));
            CHECK(words->mapTo(&dialog, QPoint(0, words->height())).y() <= keys->mapTo(&dialog, QPoint()).y());
        };
        settle(dialog);
        whole();
        const int before = dialog.height();
        words->setText(QStringLiteral("A sentence that is long enough to need a line of its own in the dialog. ").repeated(6));
        whole();
        CHECK(dialog.height() > before);
        words->setText(QStringLiteral("One line."));
        whole();
        CHECK(dialog.height() == before);
    }
    {   // A minimum of the dialog's own stays, whether it is set in code or comes from its parts.
        QDialog own, wide;
        own.setMinimumSize(610, 410);
        (new QVBoxLayout(&own))->addWidget(new QLabel(QStringLiteral("x")));
        auto *part = new QWidget;
        part->setMinimumSize(640, 300);
        (new QVBoxLayout(&wide))->addWidget(part);
        for (QDialog *d : {&own, &wide}) { settle(*d); d->resize(1, 1); settle(*d); }
        CHECK(own.size() == QSize(610, 410));
        CHECK(part->width() >= 640 && part->height() >= 300);
    }
    {   // No dialog opens larger than the screen.
        QDialog big;
        (new QVBoxLayout(&big))->addWidget(new QLabel(QStringLiteral("x")));
        big.resize(room * 2);
        settle(big);
        CHECK(big.width() <= room.width() && big.height() <= room.height());
    }
    {   // The names of the columns end where the table ends; without the room it scrolls and no name is cut.
        QTableWidget table(0, 3);
        table.setHorizontalHeaderLabels({QStringLiteral("Setting"), QStringLiteral("Policy conflict and coverage"), QStringLiteral("Saved for the next boot")});
        TableFit::apply(&table);
        const auto check = [&] {
            const auto *header = table.horizontalHeader();
            for (int c = 0; c < 3; ++c) CHECK(header->sectionSize(c) >= header->sectionSizeHint(c));
            CHECK(header->length() >= table.viewport()->width());
        };
        for (const int rows : {0, 3}) for (const int width : {900, 200, 700}) {
            table.setRowCount(rows);
            for (int r = 0; r < rows; ++r) for (int c = 0; c < 3; ++c) table.setItem(r, c, new QTableWidgetItem(QString(c * 12 + 3, QLatin1Char('m'))));
            table.resize(width, 300);
            settle(table);
            check();
            if (rows) for (int c = 0; c < 3; ++c) CHECK(table.columnWidth(c) >= table.fontMetrics().horizontalAdvance(QString(c * 12 + 3, QLatin1Char('m'))));
            if (width == 900 && !rows) CHECK(table.horizontalScrollBar()->maximum() == 0);
        }
    }
    {   // An empty box in a list has an edge that is not the colour of the list.
        QListWidget list;
        auto *entry = new QListWidgetItem(QString(), &list);
        entry->setFlags(entry->flags() | Qt::ItemIsUserCheckable);
        entry->setCheckState(Qt::Unchecked);
        auto *plain = new QListWidgetItem(QString(), &list);
        Q_UNUSED(plain);
        list.resize(200, 120);
        settle(list);
        const QImage shot = list.viewport()->grab().toImage();
        const QRect with = list.visualItemRect(entry), without = list.visualItemRect(plain);
        int strongest = 0;
        for (int x = 0; x < std::min(40, with.width()); ++x)
            strongest = std::max(strongest, std::abs(qGray(shot.pixel(with.x() + x, with.center().y())) - qGray(shot.pixel(without.x() + x, without.center().y()))));
        CHECK(strongest >= 40);
    }
    std::puts("dialogsizes: OK");
}
