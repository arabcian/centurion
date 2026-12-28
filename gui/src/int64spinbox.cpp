#include "int64spinbox.h"
#include "integerunits.h"
#include <QRegularExpression>

#include <QLineEdit>
#include <algorithm>

namespace {

bool integerPrefixCanReach(qint64 prefix, bool negative, qint64 min, qint64 max) {
    if (negative ? min >= 0 : max < 0) return false;
    qint64 first = negative ? min : qMax(qint64{0}, min);
    qint64 last = negative ? qMin(qint64{0}, max) : max;
    // The quotients are precisely the prefixes obtained by removing digits
    // from the ends of integers in the range. Division also handles INT64_MIN.
    while (first || last) {
        first /= 10;
        last /= 10;
        if (first <= prefix && prefix <= last) return true;
    }
    return false;
}

}

Int64SpinBox::Int64SpinBox(QWidget *parent) : QAbstractSpinBox(parent) {
    // Typed text becomes the value on Enter / focus-out (or per keystroke with keyboard tracking).
    connect(this, &QAbstractSpinBox::editingFinished, this, &Int64SpinBox::commitText);
    connect(lineEdit(), &QLineEdit::textEdited, this, [this] { if (keyboardTracking()) commitText(); });
    showValue();
}

void Int64SpinBox::setRange(qint64 min, qint64 max) {
    if (max < min) max = min;
    min_ = min;
    max_ = max;
    if (hasWord()) value_ = qBound(min_, value_, max_);  // a new range is no choice of a number
    else setValue(value_);
    showValue();
}

void Int64SpinBox::setWord(const QString &token, const QString &shown) {
    word_ = token;
    shown_ = shown;
    showValue();
}

void Int64SpinBox::setValue(qint64 v) {
    v = qBound(min_, v, max_);
    const bool changed = v != value_ || hasWord();
    value_ = v;
    word_.clear();
    shown_.clear();
    showValue();
    if (changed) Q_EMIT valueChanged(value_);
}

bool Int64SpinBox::parse(const QString &text, qint64 *out) {
    bool ok = false;
    const qint64 n = text.trimmed().toLongLong(&ok);  // fails on overflow instead of wrapping
    if (ok && out) *out = n;
    return ok;
}

void Int64SpinBox::enableByteUnits() {
    byteUnits_ = true;
    timeUnit_ = integerunits::TimeUnit::None;
    // An opt-in editor must accept the full suffix before committing; otherwise
    // keyboard tracking would replace it with the canonical value mid-keystroke.
    setKeyboardTracking(false);
    lineEdit()->setToolTip(tr("Bytes. Enter an integer in B, KiB, MiB, GiB or TiB; stored as exact bytes."));
    setAccessibleDescription(lineEdit()->toolTip());
}

void Int64SpinBox::enableTimeUnits(integerunits::TimeUnit canonical) {
    const auto unit = integerunits::unitName(canonical);
    if (unit.empty()) return;
    byteUnits_ = false;
    timeUnit_ = canonical;
    setKeyboardTracking(false);
    lineEdit()->setToolTip(tr("Canonical unit: %1. Enter ns, us, ms or s (decimal point allowed only for exact conversions). Negative special values must be entered without a unit.")
        .arg(QString::fromLatin1(unit.data(), qsizetype(unit.size()))));
    setAccessibleDescription(lineEdit()->toolTip());
}

QString Int64SpinBox::bare(const QString &text) const {
    const QString t = text.trimmed();
    if (unit_.isEmpty() || hasExplicitUnits()) return t;
    const qsizetype end = std::find_if(t.cbegin() + (t.startsWith(QLatin1Char('-')) ? 1 : 0), t.cend(), [](QChar c) { return !c.isDigit(); }) - t.cbegin();
    return end > 0 && unit_.startsWith(t.mid(end).trimmed(), Qt::CaseInsensitive) ? t.left(end) : t;
}

bool Int64SpinBox::parseEditor(const QString &text, qint64 *out) const {
    if (!hasExplicitUnits()) return parse(bare(text), out);
    QString normalized = text;
    if (timeUnit_ != integerunits::TimeUnit::None) {
        normalized.replace(QChar(0x00b5), QLatin1Char('u'));
        normalized.replace(QChar(0x03bc), QLatin1Char('u'));
    }
    const auto utf8 = normalized.toUtf8();
    const std::string_view view(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    const auto result = byteUnits_ ? integerunits::bytes(view) : integerunits::time(view, timeUnit_);
    if (!result) return false;
    if (out) *out = *result;
    return true;
}

bool Int64SpinBox::parseInRange(const QString &text, qint64 *out) const {
    qint64 n = 0;
    if (!parseEditor(text, &n) || n < min_) return false;
    if (n > max_) { if (!clampAbove_) return false; n = max_; }
    if (out) *out = n;
    return true;
}

qint64 Int64SpinBox::stepped(qint64 v, qint64 step, int steps, qint64 min, qint64 max) {
    qint64 d = 0, r = 0;
    if (__builtin_mul_overflow(step, qint64(steps), &d) || __builtin_add_overflow(v, d, &r))
        return steps > 0 ? max : min;
    return qBound(min, r, max);
}

void Int64SpinBox::stepBy(int steps) {
    commitText();
    qint64 step = 1;
    if (friendly_ && value_ > 0 && hasExplicitUnits()) {  // one of the unit on screen: "256 MiB" goes to "257 MiB"
        const qint64 number = friendly(value_, byteUnits_, timeUnit_).section(QLatin1Char(' '), 0, 0).toLongLong();
        if (number > 0) step = value_ / number;
        if (steps < 0 && number == 1 && step > 1) step /= byteUnits_ ? 1024 : 1000;
    }
    setValue(stepped(value_, step, steps, min_, max_));
    selectAll();
}

QAbstractSpinBox::StepEnabled Int64SpinBox::stepEnabled() const {
    StepEnabled e = StepNone;
    if (value_ < max_) e |= StepUpEnabled;
    if (value_ > min_) e |= StepDownEnabled;
    return e;
}

QValidator::State Int64SpinBox::validate(QString &input, int &) const {
    const QString t = bare(input);
    // The word may be shortened with the keyboard on the way to a number.
    if (hasWord() && std::none_of(t.cbegin(), t.cend(), [](QChar c) { return c.isDigit(); })) return t == shown_ ? QValidator::Acceptable : QValidator::Intermediate;
    if (t.isEmpty()) return QValidator::Intermediate;
    const bool negative = t.startsWith(QLatin1Char('-'));
    static const QRegularExpression digits(QStringLiteral("^[0-9]+$"));
    if (negative || !hasExplicitUnits()) {
        if (negative && (min_ >= 0 || byteUnits_)) return QValidator::Invalid;
        if (t == QLatin1String("-")) return QValidator::Intermediate;
        for (qsizetype i = negative ? 1 : 0; i < t.size(); ++i)
            if (!t.at(i).isDigit()) return QValidator::Invalid;
        qint64 n = 0;
        if (!parseEditor(t, &n)) return QValidator::Invalid;
        if (n >= min_ && n <= max_) return QValidator::Acceptable;
        if (clampAbove_ && n > max_) return QValidator::Intermediate;  // becomes the maximum on Enter or focus-out
        return integerPrefixCanReach(n, negative, min_, max_) ? QValidator::Intermediate : QValidator::Invalid;
    }

    if (parseInRange(t)) return QValidator::Acceptable;
    if (timeUnit_ != integerunits::TimeUnit::None) {
        if (t.size() > 128 || max_ < 0) return QValidator::Invalid;
        static const QRegularExpression timePrefix(QStringLiteral("^([0-9]+)(?:\\.[0-9]*)?\\s*[numµμ]?$"));
        const auto partial = timePrefix.match(t);
        if (!partial.hasMatch()) return QValidator::Invalid;
        // A unit suffix can scale down bare input (1000 ns is 1 us).
        // Beyond the limit expressed in ns, even the smallest unit cannot help.
        QStringView whole = partial.capturedView(1);
        while (whole.startsWith(QLatin1Char('0'))) whole = whole.sliced(1);
        const QString maxNs = max_ == 0 ? QStringLiteral("0")
                                      : QString::number(max_) + QString(int(timeUnit_), QLatin1Char('0'));
        if (whole.size() > maxNs.size() || (whole.size() == maxNs.size() && whole.compare(maxNs) > 0))
            return QValidator::Invalid;
        return QValidator::Intermediate;
    }

    static const QRegularExpression bytePrefix(QStringLiteral("^([0-9]+\\s*)([KMGT])i?$"));
    const auto partial = bytePrefix.match(t);
    if (partial.hasMatch()) {
        const QString complete = partial.captured(1) + partial.captured(2) + QStringLiteral("iB");
        return parseInRange(complete) ? QValidator::Intermediate : QValidator::Invalid;
    }
    qint64 n = 0;
    if (!digits.match(t).hasMatch() || !parseEditor(t, &n) || n > max_) return QValidator::Invalid;
    if (integerPrefixCanReach(n, false, min_, max_)) return QValidator::Intermediate;
    for (const auto *unit : {"KiB", "MiB", "GiB", "TiB"})
        if (parseInRange(t + QLatin1String(unit))) return QValidator::Intermediate;
    return QValidator::Invalid;
}

void Int64SpinBox::fixup(QString &input) const {
    qint64 n = 0;
    if (parseInRange(input, &n)) input = display(n);
    else input = hasWord() ? shown_ : display(value_);
}

QString Int64SpinBox::friendly(qint64 value, bool bytes, integerunits::TimeUnit unit) {
    const bool time = unit != integerunits::TimeUnit::None;
    if (value <= 0 || (!bytes && !time)) return QString::number(value);  // 0 and -1 have meanings of their own
    static constexpr const char *BYTES[] = {"B", "KiB", "MiB", "GiB", "TiB"}, *TIMES[] = {"ns", "µs", "ms", "s"};
    const qint64 step = bytes ? 1024 : 1000;
    int i = bytes ? 0 : int(unit) / 3;
    for (const int last = bytes ? 4 : 3; i < last && value % step == 0; ++i) value /= step;
    return QStringLiteral("%1 %2").arg(value).arg(QString::fromUtf8(bytes ? BYTES[i] : TIMES[i]));
}

void Int64SpinBox::commitText() {
    qint64 n = 0;
    if (parseInRange(lineEdit()->text(), &n)) setValue(n);
    else showValue();
}

void Int64SpinBox::showValue() {
    const QString t = hasWord() ? shown_ : display(value_);
    if (lineEdit()->text() != t) lineEdit()->setText(t);
}
