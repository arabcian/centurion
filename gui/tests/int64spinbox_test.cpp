// Unit test for the 64-bit editor path of the Optimizations tab:
//   cmake -DCENTURION_BUILD_TESTS=ON .. && make centurion-gui-tests && ctest
// Plain asserts (no QtTest dependency); runs on the offscreen platform.
#include "../src/int64spinbox.h"

#include <QApplication>
#include <QClipboard>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLineEdit>
#include <cstdio>
#include <cstdlib>
#include <limits>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    const qint64 big = 13175391846LL;        // Throughput dirty_bytes on 32166484 kB (wrapped to 290489958 by QSpinBox)
    const qint64 bg = 3293847961LL;          // wrapped / clamped to 8192 by QSpinBox

    Int64SpinBox s;
    s.setRange(8192, 68719476736LL);         // vm.dirty_bytes row range from tune.rs
    qint64 seen = -1;
    QObject::connect(&s, &Int64SpinBox::valueChanged, [&](qint64 v) { seen = v; });
    s.setValue(big);
    CHECK(s.value() == big);
    CHECK(seen == big);
    CHECK(s.text() == QStringLiteral("13175391846"));
    s.setValue(bg);
    CHECK(s.value() == bg && s.value() != 8192);

    // Typed text is committed on editingFinished without truncation.
    s.findChild<QLineEdit *>()->setText(QStringLiteral("17179869184"));
    Q_EMIT s.editingFinished();
    CHECK(s.value() == 17179869184LL);

    // Clamping instead of wrapping.
    s.setValue(1);
    CHECK(s.value() == 8192);
    s.setValue(std::numeric_limits<qint64>::max());
    CHECK(s.value() == 68719476736LL);
    CHECK(Int64SpinBox::stepped(std::numeric_limits<qint64>::max() - 1, 1, 5, 0, std::numeric_limits<qint64>::max()) == std::numeric_limits<qint64>::max());
    CHECK(Int64SpinBox::stepped(10, 1, -20, 0, 100) == 0);

    // Validation: > 64-bit input is rejected, never wrapped.
    QString t = QStringLiteral("99999999999999999999");
    int pos = 0;
    CHECK(s.validate(t, pos) == QValidator::Invalid);
    t = QStringLiteral("100");  // below the minimum but a valid prefix
    CHECK(s.validate(t, pos) == QValidator::Intermediate);
    t = QStringLiteral("13175391846");
    CHECK(s.validate(t, pos) == QValidator::Acceptable);
    auto state = [](const Int64SpinBox &box, QString text) {
        int end = text.size();
        return box.validate(text, end);
    };
    Int64SpinBox negative;
    negative.setKeyboardTracking(false);
    negative.setRange(-250, -120);
    negative.setValue(-180);
    CHECK(state(negative, "-") == QValidator::Intermediate);
    CHECK(state(negative, "-2") == QValidator::Intermediate);
    CHECK(state(negative, "-12") == QValidator::Intermediate);
    CHECK(state(negative, "-3") == QValidator::Invalid);
    CHECK(state(negative, "-251") == QValidator::Invalid);
    CHECK(state(negative, "-250") == QValidator::Acceptable);
    CHECK(state(negative, "-120") == QValidator::Acceptable);
    CHECK(state(negative, "0") == QValidator::Invalid);

    auto *negativeEdit = negative.findChild<QLineEdit *>();
    const auto paste = [&](const QString &value) {
        negativeEdit->selectAll();
        app.clipboard()->setText(value);
        negativeEdit->paste();
    };
    paste("-251");
    CHECK(negativeEdit->text() == "-180");
    paste("-2");
    CHECK(negativeEdit->text() == "-2");
    Q_EMIT negative.editingFinished();
    CHECK(negative.value() == -180 && negative.text() == "-180");
    paste("-249");
    Q_EMIT negative.editingFinished();
    CHECK(negative.value() == -249);
    t = QStringLiteral("-999");
    negative.fixup(t);
    CHECK(t == "-249");

    // A clock cap: more than the CPU can do becomes its highest clock instead of being refused.
    Int64SpinBox clock;
    clock.setRange(400000, 5684932);
    CHECK(state(clock, "6000000") == QValidator::Invalid);
    clock.setClampAbove(true);
    clock.setValue(2500000);
    CHECK(state(clock, "6000000") == QValidator::Intermediate);
    clock.findChild<QLineEdit *>()->setText(QStringLiteral("6000000"));
    Q_EMIT clock.editingFinished();
    CHECK(clock.value() == 5684932 && clock.text() == QStringLiteral("5684932"));

    Int64SpinBox limits;
    limits.setRange(std::numeric_limits<qint64>::min(), std::numeric_limits<qint64>::max());
    CHECK(state(limits, "-9223372036854775808") == QValidator::Acceptable);
    CHECK(state(limits, "-9223372036854775809") == QValidator::Invalid);
    CHECK(state(limits, "9223372036854775807") == QValidator::Acceptable);
    CHECK(state(limits, "9223372036854775808") == QValidator::Invalid);

    // The rest of the path: editor text -> preset JSON -> saved file -> loaded back.
    s.setValue(big);
    const QString editorText = QString::number(s.value());
    QJsonObject preset{{"vm.dirty_bytes", QJsonValue(editorText.toLongLong())}};
    const QJsonObject back = QJsonDocument::fromJson(QJsonDocument(preset).toJson()).object();
    const QJsonValue jv = back.value("vm.dirty_bytes");
    CHECK(jv.toInteger() == big);
    CHECK(QString::number(jv.toVariant().toLongLong()) == QStringLiteral("13175391846"));

    s.enableByteUnits();
    s.findChild<QLineEdit *>()->setText(QStringLiteral("16 GiB"));
    Q_EMIT s.editingFinished();
    CHECK(s.value() == 17179869184LL);
    CHECK(s.text() == QStringLiteral("17179869184"));
    t = QStringLiteral("9999999999999999999 GiB");
    CHECK(s.validate(t, pos) == QValidator::Invalid);
    t = QStringLiteral("1.5 GiB");
    CHECK(s.validate(t, pos) == QValidator::Invalid);
    t = QStringLiteral("4 Mi");
    CHECK(s.validate(t, pos) == QValidator::Intermediate);
    CHECK(state(s, "1 B") == QValidator::Invalid);
    CHECK(state(s, "9999999999999999999 Gi") == QValidator::Invalid);
    CHECK(state(s, "-") == QValidator::Invalid);

    // Real editor: suffixes produce canonical integer values; no write path is invoked.
    using U = integerunits::TimeUnit;
    Int64SpinBox duration;
    duration.setRange(-1, std::numeric_limits<qint64>::max());
    duration.enableTimeUnits(U::Us);
    auto *edit = duration.findChild<QLineEdit *>();
    auto enter = [&](const QString &v) { edit->setText(v); Q_EMIT duration.editingFinished(); };
    enter(QStringLiteral("1.5 ms"));
    CHECK(duration.value() == 1500 && duration.text() == QStringLiteral("1500"));
    enter(QStringLiteral("2000 ns"));
    CHECK(duration.value() == 2);
    enter(QStringLiteral("5 µs"));
    CHECK(duration.value() == 5);
    enter(QStringLiteral("1 ns"));
    CHECK(duration.value() == 5);
    enter(QStringLiteral("-1"));
    CHECK(duration.value() == -1);
    enter(QStringLiteral("-1 ms"));
    CHECK(duration.value() == -1);
    CHECK(state(duration, "-") == QValidator::Intermediate);
    CHECK(state(duration, "-2") == QValidator::Invalid);
    CHECK(state(duration, "-9223372036854775809") == QValidator::Invalid);
    enter(QStringLiteral("9223372036854775807 us"));
    CHECK(duration.value() == std::numeric_limits<qint64>::max());
    const auto full = QJsonDocument::fromJson(QJsonDocument(QJsonObject{{"time", QJsonValue(duration.value())}}).toJson()).object();
    CHECK(full.value("time").toInteger() == std::numeric_limits<qint64>::max());
    duration.setRange(0, 10);
    t = QStringLiteral("1000");
    CHECK(duration.validate(t, pos) == QValidator::Intermediate);
    t = QStringLiteral("1000 ns");
    CHECK(duration.validate(t, pos) == QValidator::Acceptable);
    enter(t);
    CHECK(duration.value() == 1);
    enter(QStringLiteral("1 ms"));
    CHECK(duration.value() == 1);
    t = QStringLiteral("1.5 m");
    CHECK(duration.validate(t, pos) == QValidator::Intermediate);
    CHECK(state(duration, "1.5 ms") == QValidator::Invalid);
    CHECK(state(duration, "99999999999999999999") == QValidator::Invalid);
    t = QStringLiteral("1 ns");
    CHECK(duration.validate(t, pos) == QValidator::Invalid);
    duration.enableByteUnits();
    duration.setRange(0, 1024);
    enter(QStringLiteral("1 KiB"));
    CHECK(duration.value() == 1024);

    // The friendly form: the largest unit that divides the value; what it shows it can read again.
    CHECK(Int64SpinBox::friendly(268435456, true, U::None) == QStringLiteral("256 MiB"));
    CHECK(Int64SpinBox::friendly(1025, true, U::None) == QStringLiteral("1025 B"));
    CHECK(Int64SpinBox::friendly(500000, false, U::Ns) == QStringLiteral("500 µs"));
    CHECK(Int64SpinBox::friendly(2, false, U::Seconds) == QStringLiteral("2 s"));
    CHECK(Int64SpinBox::friendly(0, true, U::None) == QStringLiteral("0") && Int64SpinBox::friendly(-1, false, U::Us) == QStringLiteral("-1"));
    CHECK(Int64SpinBox::friendly(1024, false, U::None) == QStringLiteral("1024"));
    Int64SpinBox size;
    size.enableByteUnits();
    size.setRange(0, std::numeric_limits<qint64>::max());
    size.setFriendly(true);
    size.setValue(268435456);
    CHECK(size.text() == QStringLiteral("256 MiB"));
    size.stepBy(1);
    CHECK(size.value() == 257LL << 20);
    size.setValue(1 << 20);
    size.stepBy(-1);
    CHECK(size.value() == 1023LL << 10 && size.text() == QStringLiteral("1023 KiB"));

    // A word in the place of the number: the state of a setting whose devices differ.
    Int64SpinBox word;
    word.setRange(0, 100);
    word.setValue(40);
    int told = 0;
    QObject::connect(&word, &Int64SpinBox::valueChanged, &word, [&told] { ++told; });
    word.setWord(QStringLiteral("mixed"), QStringLiteral("Mixed"));
    CHECK(word.hasWord() && word.word() == QStringLiteral("mixed") && word.text() == QStringLiteral("Mixed") && !told);
    word.setRange(0, 50);  // a new range chooses nothing
    CHECK(word.hasWord() && !told);
    CHECK(state(word, "Mixed") == QValidator::Acceptable && state(word, "Mix") == QValidator::Intermediate && state(word, "30") == QValidator::Acceptable);
    word.setValue(40);  // the number that stood behind the word is a choice too
    CHECK(!word.hasWord() && word.word().isEmpty() && word.text() == QStringLiteral("40") && told == 1);
    word.setWord(QStringLiteral("mixed"), QStringLiteral("Mixed"));
    word.stepBy(1);
    CHECK(!word.hasWord() && word.value() == 41 && told == 2);

    // A unit that is only named: shown with the number, not needed when typing, never converted.
    Int64SpinBox unit;
    unit.setRange(0, 5000);
    unit.setValue(400);
    unit.setUnit(QStringLiteral("KiB"));
    CHECK(unit.text() == QStringLiteral("400"));  // plain numbers stay plain
    unit.setFriendly(true);
    CHECK(unit.text() == QStringLiteral("400 KiB") && unit.value() == 400);
    CHECK(state(unit, "41") == QValidator::Acceptable && state(unit, "41 K") == QValidator::Acceptable && state(unit, "41kib") == QValidator::Acceptable);
    CHECK(state(unit, "41 MiB") == QValidator::Invalid && state(unit, "KiB") == QValidator::Invalid && state(unit, "9000 KiB") == QValidator::Invalid);
    QString typed = QStringLiteral("41 K");
    unit.fixup(typed);
    CHECK(typed == QStringLiteral("41 KiB"));
    unit.stepBy(1);
    CHECK(unit.value() == 401 && unit.text() == QStringLiteral("401 KiB"));
    unit.setValue(0);
    CHECK(unit.text() == QStringLiteral("0"));

    if (failures) { std::fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    std::puts("int64spinbox: all checks passed");
    return 0;
}
