#pragma once
// 64-bit integer spin box. QSpinBox is int (32-bit): values above 2^31-1 such
// as vm.dirty_bytes on a 32 GB machine wrapped (13175391846 -> 290489958) or
// were clamped to the row minimum (8192) and were saved that way.
#include <QAbstractSpinBox>
#include <QtGlobal>
#include "integerunits.h"

class Int64SpinBox : public QAbstractSpinBox {
    Q_OBJECT
public:
    explicit Int64SpinBox(QWidget *parent = nullptr);

    qint64 value() const { return value_; }
    qint64 minimum() const { return min_; }
    qint64 maximum() const { return max_; }
    void setRange(qint64 min, qint64 max);
    /// Opt-in only for documented byte-valued keys. Display/storage remain canonical bytes.
    void enableByteUnits();
    void enableTimeUnits(integerunits::TimeUnit canonical);
    /// For limits where "more than possible" means "no limit": a larger number is taken as the maximum instead of refused.
    void setClampAbove(bool on) { clampAbove_ = on; }
    /// Shows a value with the largest unit that divides it ("256 MiB", "500 µs"). Off by default: plain numbers.
    void setFriendly(bool on) { friendly_ = on; showValue(); }
    /// The name of the unit behind a friendly number ("67584 KiB"), for one that is never converted. It need not be typed.
    void setUnit(const QString &unit) { if (unit != unit_) { unit_ = unit; showValue(); } }
    /// The same for a text beside the box. 0 and -1 have meanings of their own.
    static QString withUnit(const QString &number, qint64 value, const QString &unit) { return value > 0 && !unit.isEmpty() ? number + QLatin1Char(' ') + unit : number; }
    /// Shows a word instead of the number, for a value that is none ("mixed"). The number behind it is where the
    /// arrows start. The next number, typed or stepped to, replaces it and counts as a change even if it is the same.
    void setWord(const QString &token, const QString &shown);
    bool hasWord() const { return !shown_.isEmpty(); }
    QString word() const { return word_; }
    static QString friendly(qint64 value, bool bytes, integerunits::TimeUnit unit);
    bool hasExplicitUnits() const { return byteUnits_ || timeUnit_ != integerunits::TimeUnit::None; }
    /// Clamped to [minimum, maximum]; emits valueChanged when it changes.
    void setValue(qint64 v);

    void stepBy(int steps) override;
    QValidator::State validate(QString &input, int &pos) const override;
    void fixup(QString &input) const override;

    /// Pure helpers (unit-tested): saturating step and text parsing.
    static qint64 stepped(qint64 v, qint64 step, int steps, qint64 min, qint64 max);
    static bool parse(const QString &text, qint64 *out);

Q_SIGNALS:
    void valueChanged(qint64 value);

protected:
    StepEnabled stepEnabled() const override;

private:
    bool parseEditor(const QString &text, qint64 *out) const;
    bool parseInRange(const QString &text, qint64 *out = nullptr) const;
    QString word_, shown_;
    QString display(qint64 value) const {
        return !friendly_ ? QString::number(value) : hasExplicitUnits() ? friendly(value, byteUnits_, timeUnit_) : withUnit(QString::number(value), value, unit_);
    }
    QString bare(const QString &text) const;  ///< without the unit, or the part of it typed so far
    QString unit_;
    bool byteUnits_ = false, friendly_ = false, clampAbove_ = false;
    integerunits::TimeUnit timeUnit_ = integerunits::TimeUnit::None;
    void commitText();
    void showValue();
    qint64 min_ = 0, max_ = 99, value_ = 0;
};
