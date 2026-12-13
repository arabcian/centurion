// KlogPage: the saved kernel log is scanned on a worker thread. 20 filter changes in a row end with the
// text of the last filter (no stale result wins), hide/show puts the same text back, the focused record
// keeps its highlight, and deleting the page while a scan runs is safe.
// Plain asserts (no QtTest dependency); runs on the offscreen platform with XDG_STATE_HOME in a temp dir.
#include "../src/klogpage.h"

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextBrowser>
#include <cstdio>
#include <functional>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static bool waitFor(const std::function<bool()> &done, int ms = 10000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}
/// Letters only: normalize() turns digits into '#', and these lines must not group.
static QString word(int i) {
    QString w;
    do { w.prepend(QChar(u'a' + i % 26)); i /= 26; } while (i);
    return w;
}

int main(int argc, char **argv) {
    QTemporaryDir state;
    qputenv("XDG_STATE_HOME", state.path().toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QDir().mkpath(state.filePath(QStringLiteral("centurion")));

    QFile bootFile(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    CHECK(bootFile.open(QIODevice::ReadOnly));
    const QString boot = QString::fromLatin1(bootFile.readAll().trimmed()).toLower();

    // 4,000 records of this boot: "alpha <word>" and "beta <word>" alternate, ERR and WARN.
    constexpr int N = 4000;
    QByteArray log;
    for (int i = 0; i < N; ++i)
        log += QStringLiteral("2026-12-13 10:%1:%2  boot=%3 seq=%4  %5  [%6.000001] %7 %8\n")
                   .arg(i / 60 % 60, 2, 10, QLatin1Char('0')).arg(i % 60, 2, 10, QLatin1Char('0')).arg(boot).arg(i + 1)
                   .arg(QLatin1String(i % 3 ? "WARN " : "ERR  ")).arg(i).arg(QLatin1String(i % 2 ? "beta" : "alpha"), word(i))
                   .toUtf8();
    {
        QFile f(state.filePath(QStringLiteral("centurion/kernel.log")));
        CHECK(f.open(QIODevice::WriteOnly));
        f.write(log);
    }

    auto *page = new KlogPage;
    page->resize(900, 600);
    page->show();
    auto *text = page->findChild<QTextBrowser *>();
    QLineEdit *filter = nullptr;
    for (auto *e : page->findChildren<QLineEdit *>())
        if (e->placeholderText().startsWith(QStringLiteral("Filter"))) filter = e;
    CHECK(text && filter);
    if (!text || !filter) return 1;
    auto lines = [&] { return text->document()->blockCount(); };
    auto plain = [&] { return text->toPlainText(); };

    CHECK(waitFor([&] { return lines() == N; }));
    CHECK(plain().contains(QStringLiteral("] alpha a\n")));

    // 20 renders in a row (Group repeats renders at once; the text filter after its 250 ms delay), each
    // given no time to finish; the last state wins.
    QCheckBox *group = nullptr;
    for (auto *c : page->findChildren<QCheckBox *>())
        if (c->text() == QStringLiteral("Group repeats")) group = c;
    CHECK(group && group->isChecked());
    for (int i = 0; i < 20; ++i) {
        filter->setText(i % 2 ? QStringLiteral("alpha") : QStringLiteral("beta|zz"));
        group->toggle();
        QCoreApplication::processEvents();
    }
    filter->setText(QStringLiteral("beta"));
    CHECK(waitFor([&] { return lines() == N / 2 && plain().count(QStringLiteral("] beta ")) == N / 2; }));
    waitFor([] { return false; }, 600);  // nothing late may replace it
    CHECK(lines() == N / 2 && !plain().contains(QStringLiteral("] alpha ")));
    const QString filtered = plain();

    // Hide and show: rebuilt from disk, same text.
    page->hide();
    CHECK(plain().isEmpty());
    page->show();
    CHECK(waitFor([&] { return plain() == filtered; }));

    // Focus on one record: its line is bold and the context bar shows it, independent of the filter.
    filter->clear();
    page->showAt(boot, 2001);
    CHECK(waitFor([&] { return lines() > 1 && plain().contains(QStringLiteral("seq=2001 ")); }));
    bool boldFocus = false;
    for (auto b = text->document()->begin(); b.isValid(); b = b.next())
        if (b.text().contains(QStringLiteral("seq=2001 ")) && b.begin().fragment().charFormat().fontWeight() == QFont::Bold) boldFocus = true;
    CHECK(boldFocus);

    // Deleting the page while a scan may be running.
    filter->setText(QStringLiteral("alpha"));
    QCoreApplication::processEvents();
    delete page;
    QCoreApplication::processEvents();

    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
