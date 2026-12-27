// The cards of a scrolling page at the width where they turn from side by side to one under the other. The page lays itself
// out inside its own resize there: cards that need another width in each arrangement turned until the stack was used up.
#include "../src/experimentalui.h"
#include "../src/pageparts.h"
#include "../src/steadybar.h"
#include "../src/theme.h"

#include <QApplication>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed: %s (line %d)\n", #x, __LINE__); std::exit(1); } } while (false)

struct DepthApplication : QApplication {
    using QApplication::QApplication;
    int depth = 0, deepest = 0;
    bool notify(QObject *o, QEvent *e) override {
        if (e->type() != QEvent::Resize) return QApplication::notify(o, e);
        deepest = std::max(deepest, ++depth);
        CHECK(depth < 200);
        const bool done = QApplication::notify(o, e);
        --depth;
        return done;
    }
};

/// Tall while it is wide and low while it is narrow, as the Firmware page with one side of limits.
class Contrary final : public QWidget {
public:
    QSize minimumSizeHint() const override { return {200, wide_ ? 460 : 300}; }
    QSize sizeHint() const override { return minimumSizeHint(); }
protected:
    bool event(QEvent *e) override {
        if (e->type() == QEvent::Resize && (width() >= 932) != wide_) { wide_ = !wide_; updateGeometry(); }
        return QWidget::event(e);
    }
private:
    bool wide_ = false;
};

int main(int argc, char **argv) {
    qputenv("CENTURION_UI", "experimental");
    QTemporaryDir settings;
    CHECK(settings.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    DepthApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    int turns = 0;
    // The taller neighbour spreads the rows of the card beside it by one more pixel each time, over the grid's own gap too.
    for (int taller = 0; taller <= 12; ++taller) {
        QScrollArea area;
        area.setFrameShape(QFrame::NoFrame);
        area.setWidgetResizable(true);
        auto *page = new QWidget;
        auto *root = new QVBoxLayout(page);
        root->setContentsMargins(0, 0, 0, 0);
        auto *box = new experimentalui::ColumnBox(theme::GAP_M, true);
        root->addWidget(box);
        auto *below = new QWidget;
        below->setMinimumHeight(600);
        root->addWidget(below);
        area.setWidget(page);
        QGridLayout *tall = box->addColumn(QStringLiteral("One"), "offset"), *rows = box->addColumn(QStringLiteral("Two"), "limit");
        for (int i = 0; i < 2; ++i) {
            auto *left = new QWidget;
            left->setFixedSize(160, i ? 30 + taller : 30);
            tall->addWidget(left, i, 0);
            auto *line = new QHBoxLayout;  // no spacing of its own, as a page writes it
            for (int k = 0; k < 5; ++k) { auto *key = new QWidget; key->setFixedSize(60, 30); line->addWidget(key); }
            rows->addWidget(new QLabel(QStringLiteral("Row")), i, 0);
            rows->addLayout(line, i, 1);
        }
        area.resize(1000, 400);
        area.show();
        const auto settle = [&] { for (int i = 0; i < 4; ++i) app.processEvents(); };
        settle();
        const auto beside = [&] { return tall->parentWidget()->y() == rows->parentWidget()->y(); };
        CHECK(beside());
        bool before = true;
        for (int step = 0; step <= 1000; ++step) {
            area.resize(step <= 500 ? 900 - step : step - 100, 400);
            settle();
            if (beside() != before) { before = !before; ++turns; }
        }
        CHECK(before);
        // Whatever the arrangement, a card asks for one width.
        area.resize(1000, 400);
        settle();
        const int across = rows->parentWidget()->minimumSizeHint().width();
        area.resize(450, 400);
        settle();
        CHECK(!beside() && rows->parentWidget()->minimumSizeHint().width() == across);
    }
    CHECK(turns == 2 * 13);  // once on the way down and once on the way back, each time
    CHECK(app.deepest <= 20);
    // The bar of such a page takes one side at every size and then stands still.
    {
        app.deepest = 0;
        app.installEventFilter(new SteadyBars(&app));  // as main() does
        QScrollArea area;
        pageparts::even(&area);
        area.setFrameShape(QFrame::NoFrame);
        area.setWidgetResizable(true);
        auto *page = new QWidget;
        auto *root = new QVBoxLayout(page);
        root->setContentsMargins(0, 0, 0, 0);
        root->addWidget(new Contrary);
        area.setWidget(page);
        area.show();
        for (int step = 0; step <= 160; ++step) for (const int height : {280, 400, 500}) {
            area.resize(step <= 80 ? 980 - step : 820 + step, height);
            for (int i = 0; i < 6; ++i) app.processEvents();
            const QRect rest = page->geometry();
            for (int i = 0; i < 6; ++i) app.processEvents();
            CHECK(page->geometry() == rest && page->width() == area.viewport()->width());
            CHECK(area.verticalScrollBar()->maximum() == std::max(0, page->height() - height));
            if (height == 500) CHECK(!area.verticalScrollBar()->isVisible());  // nothing left over from the size before
            if (height == 280) CHECK(area.verticalScrollBar()->isVisible());
        }
        CHECK(app.deepest <= 30);
    }
    std::puts("columnturn: OK");
}
