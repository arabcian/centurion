#include "testingknobdialog.h"

#include "privileged.h"
#include "operationevents.h"
#include "testingmodel.h"
#include "trialbar.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QDoubleSpinBox>
#include <QtMath>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {
QString token(const QJsonObject &item) {
    return item.value("kind").toString() + QLatin1Char('/') + item.value("id").toString()
        + QLatin1Char('/') + item.value("identity").toString();
}

QLabel *label(const QString &text, QWidget *owner) {
    auto *out = new QLabel(text, owner);
    out->setTextFormat(Qt::PlainText);
    out->setWordWrap(true);
    return out;
}

bool equalValues(const QJsonArray &a, const QJsonArray &b) {
    if (a == b) return true;
    // NVIDIA's writer normalizes hexadecimal/boolean text to decimal.
    if (a.size() != 1 || b.size() != 1 || !a.at(0).isString() || !b.at(0).isString()) return false;
    const auto parse = [](QString text, bool *ok) {
        if (text.compare(QLatin1String("y"), Qt::CaseInsensitive) == 0) text = QStringLiteral("1");
        if (text.compare(QLatin1String("n"), Qt::CaseInsensitive) == 0) text = QStringLiteral("0");
        return text.toLongLong(ok, text.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? 16 : 10);
    };
    bool aOk = false, bOk = false;
    const auto left = parse(a.at(0).toString(), &aOk), right = parse(b.at(0).toString(), &bOk);
    return aOk && bOk && left == right;
}

QString choiceText(const QJsonValue &value) {
    const auto text = value.toString();
    return value.isDouble() ? QStringLiteral("Gen %1").arg(value.toInt())
        : text == QLatin1String("0") ? TestingKnobDialog::tr("Disabled")
        : text == QLatin1String("1") ? TestingKnobDialog::tr("Enabled") : text;
}
}

TestingKnobDialog::TestingKnobDialog(const QString &section, QWidget *parent)
    : QDialog(parent), section_(section), target_(new QComboBox(this)), status_(label({}, this)),
      hint_(label({}, this)), form_(new QFormLayout), trialRow_(new QWidget(this)),
      trialText_(label({}, trialRow_)), trialTimer_(new QTimer(this)) {
    setWindowTitle(tr("Experimental Settings"));
    resize(580, 330);
    auto *outer = new QVBoxLayout(this);
    auto *selection = new QFormLayout;
    selection->addRow(tr("Setting or device"), target_);
    outer->addLayout(selection);
    outer->addWidget(hint_);
    outer->addLayout(form_);
    if (section_ == QLatin1String("pcie")) {
        observeTrace_ = new QCheckBox(tr("Record kernel PCIe link events for this change"), this);
        observeTrace_->hide();
        outer->addWidget(observeTrace_);
    }
    outer->addWidget(status_);
    if (section_ == QLatin1String("pcie")) {
        detailsButton_ = new QPushButton(tr("Show PCIe change details"), this);
        detailsButton_->setCheckable(true);
        detailsButton_->hide();
        outer->addWidget(detailsButton_);
        details_ = new QPlainTextEdit(this);
        details_->setReadOnly(true);
        details_->setMinimumHeight(130);
        details_->hide();
        outer->addWidget(details_);
        connect(detailsButton_, &QPushButton::toggled, this, [this](bool expanded) {
            detailsButton_->setText(expanded ? tr("Hide PCIe change details") : tr("Show PCIe change details"));
            details_->setVisible(expanded);
            adjustSize();
        });
    }
    outer->addStretch(1);
    auto *trial = new QHBoxLayout(trialRow_);
    trial->setContentsMargins(0, 0, 0, 0);
    keep_ = new QPushButton(tr("Keep"), trialRow_);
    revert_ = new QPushButton(tr("Revert now"), trialRow_);
    trial->addWidget(trialText_, 1);
    trial->addWidget(revert_);
    trial->addWidget(keep_);
    trialRow_->hide();
    outer->addWidget(trialRow_);
    trialTimer_->setInterval(250);
    connect(trialTimer_, &QTimer::timeout, this, &TestingKnobDialog::updateTrial);
    connect(keep_, &QPushButton::clicked, this, [this] { control(QStringLiteral("testing_keep")); });
    connect(revert_, &QPushButton::clicked, this, [this] { control(QStringLiteral("testing_revert")); });

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    refresh_ = buttons->addButton(tr("Refresh"), QDialogButtonBox::ActionRole);
    undo_ = buttons->addButton(tr("Restore original value"), QDialogButtonBox::ActionRole);
    undo_->setToolTip(tr("The value before the first change in Testing. All L1 states of a PCIe link are restored together."));
    if (section_ == QLatin1String("pcie")) {
        compare_ = buttons->addButton(tr("Run A/B…"), QDialogButtonBox::ActionRole);
        compare_->setToolTip(tr("Measure battery draw with the running value (A) and the selected value (B), then return to A."));
        connect(compare_, &QPushButton::clicked, this, &TestingKnobDialog::compare);
    }
    apply_ = buttons->addButton(tr("Apply"), QDialogButtonBox::ApplyRole);
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &TestingKnobDialog::reject);
    connect(refresh_, &QPushButton::clicked, this, [this] { refresh(token(selected_)); });
    connect(apply_, &QPushButton::clicked, this, &TestingKnobDialog::apply);
    connect(undo_, &QPushButton::clicked, this, [this] { control(QStringLiteral("testing_restore")); });
    connect(target_, &QComboBox::currentIndexChanged, this, [this] { showFields(); });
    connect(&operations::events(), &operations::Events::changed, this, [this] {
        syncButtons();
        if (privileged::coSearchActive()) status_->setText(privileged::coSearchUnavailable());
    });
    refresh();
}

void TestingKnobDialog::reject() {
    // A trial needs an answer first. Once access is revoked, root's timer ends it.
    if (!writing_ && (trialId_.isEmpty() || !allowed_)) QDialog::reject();
}

void TestingKnobDialog::revoke() {
    allowed_ = false;
    reject();
}

void TestingKnobDialog::refresh(const QString &selected, const QString &confirmed) {
    if (!allowed_ || reading_ || writing_) return;
    reading_ = true;
    status_->setText(confirmed.isEmpty() ? tr("Checking writable settings…") : confirmed);
    syncButtons();
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")),
        QJsonObject{{"op", "testing_knobs"}, {"section", section_}}, this,
        [this, selected, confirmed](const privileged::Result &result) {
            reading_ = false;
            {
                const QSignalBlocker blocker(target_);
                target_->clear();
                if (result.ok()) {
                    stale_ = false;
                    setTrial(result.json.value("trial").toObject());
                    const auto items = result.json.value("items").toArray();
                    for (const auto &entry : items) {
                        const auto row = entry.toObject();
                        target_->addItem(row.value("label").toString(), row);
                        if (token(row) == selected) target_->setCurrentIndex(target_->count() - 1);
                    }
                }
            }
            const QString problem = !result.ok() ? result.message() : target_->count() == 0
                ? tr("No writable settings in this section are available on the running device.") : QString();
            QStringList status{confirmed, problem};
            status.removeAll(QString());
            status_->setText(status.join(QLatin1Char('\n')));
            showFields();
        }, 60000);
}

void TestingKnobDialog::showFields() {
    inputs_.clear();
    while (form_->rowCount()) form_->removeRow(0);
    selected_ = target_->currentData().toJsonObject();
    const QString kind = selected_.value("kind").toString();
    if (observeTrace_) observeTrace_->setVisible(kind == QLatin1String("pcie") && selected_.value("trace_available").toBool());
    if (kind == QLatin1String("pcie"))
        hint_->setText(tr("A live speed change can retrain the link and temporarily interrupt the device. A GPU driving the display can briefly blank or freeze it."));
    else if (kind == QLatin1String("pcie-aspm"))
        hint_->setText(tr("Linux can change L1 and its substates together. The current ASPM policy can limit which states become active."));
    else if (kind == QLatin1String("pcie-runtime"))
        hint_->setText(tr("auto lets the driver suspend an idle device. on keeps runtime power management disabled for this device."));
    else if (kind == QLatin1String("pcie-delay"))
        hint_->setText(tr("A negative delay prevents runtime autosuspend. The driver applies this delay when runtime PM is allowed."));
    else if (kind == QLatin1String("nvme-apst"))
        hint_->setText(tr("Enter a latency tolerance in microseconds, auto, or any. A value of 0 disables APST on this controller."));
    else if (kind == QLatin1String("nvme"))
        hint_->setText(tr("Temperatures are in Celsius. Select Off at the bottom of the range to disable a threshold. T1 must be below T2 when both are active."));
    else if (kind == QLatin1String("nvidia"))
        hint_->setText(tr("This saves a modprobe override for the next time NVIDIA loads. Leave the field blank to remove Centurion's override. Rebuild the initramfs first if it carries the module."));
    else if (kind == QLatin1String("firmware") || kind == QLatin1String("wmae"))
        hint_->setText(tr("Use the firmware's Custom power profile. A profile change can replace a limit."));
    else if (kind == QLatin1String("pmf"))
        hint_->setText(tr("Changes apply to the loaded PMF module. A module reload resets these values."));
    else hint_->clear();

    const auto fields = selected_.value("fields").toArray();
    const auto current = selected_.value("values").toArray();
    for (qsizetype i = 0; i < fields.size() && i < current.size(); ++i) {
        const auto field = fields.at(i).toObject();
        const QString name = field.value("label").toString();
        const auto choices = field.value("choices").toArray();
        if (!choices.isEmpty()) {
            auto *input = new QComboBox(this);
            for (const auto &choice : choices) input->addItem(choiceText(choice), choice.toVariant());
            const auto running = current.at(i);
            const int index = input->findData(running.toVariant());
            input->setCurrentIndex(index);
            if (index < 0 && kind == QLatin1String("pcie"))
                form_->addRow(tr("Running value"), label(QStringLiteral("Gen %1").arg(running.toInt()), this));
            form_->addRow(name, input);
            connect(input, &QComboBox::currentIndexChanged, this, [this] { syncButtons(); });
            inputs_.append(input);
        } else if (field.value("text").toBool()) {
            auto *input = new QLineEdit(current.at(i).toString(), this);
            input->setMaxLength(24);
            if (kind != QLatin1String("nvme-apst")) {
                input->setPlaceholderText(tr("No Centurion override"));
                const auto running = field.value("running").toString();
                form_->addRow(tr("Running value"), label(running.isEmpty() ? tr("Unknown") : running, this));
            }
            form_->addRow(name, input);
            connect(input, &QLineEdit::textChanged, this, [this] { syncButtons(); });
            inputs_.append(input);
        } else if (kind == QLatin1String("nvme")) {
            constexpr double kelvinOffset = 273.15;
            const double minimum = field.value("min").toInt() - kelvinOffset;
            auto *input = new QDoubleSpinBox(this);
            input->setDecimals(2);
            input->setRange(minimum - 1, field.value("max").toInt() - kelvinOffset);
            input->setSingleStep(1);
            input->setSuffix(QStringLiteral(" °C"));
            input->setSpecialValueText(tr("Off"));
            const int kelvin = current.at(i).toInt();
            input->setValue(kelvin == 0 ? input->minimum() : kelvin - kelvinOffset);
            form_->addRow(name, input);
            connect(input, &QDoubleSpinBox::valueChanged, this, [this] { syncButtons(); });
            inputs_.append(input);
        } else {
            auto *input = new QSpinBox(this);
            const int lo = field.value("min").toInt(), hi = field.value("max").toInt(), step = field.value("step").toInt(1);
            const bool zero = field.value("zero").toBool();
            input->setRange(zero ? 0 : lo, hi);
            input->setSingleStep(qMax(1, step));
            input->setValue(current.at(i).toInt());
            const auto unit = field.value("unit").toString();
            if (!unit.isEmpty()) input->setSuffix(QLatin1Char(' ') + unit);
            input->setToolTip(tr("Allowed range %1–%2, step %3").arg(lo).arg(hi).arg(step));
            form_->addRow(name, input);
            connect(input, &QSpinBox::valueChanged, this, [this] { syncButtons(); });
            inputs_.append(input);
        }
    }
    apply_->setText(kind == QLatin1String("nvidia") ? tr("Save for next load") : tr("Apply"));
    syncButtons();
}

QJsonArray TestingKnobDialog::editedValues() const {
    QJsonArray out;
    const auto fields = selected_.value("fields").toArray();
    for (qsizetype i = 0; i < inputs_.size(); ++i) {
        if (const auto *line = qobject_cast<QLineEdit *>(inputs_.at(i))) {
            const auto text = line->text().trimmed();
            if (selected_.value("kind").toString() == QLatin1String("nvme-apst") &&
                text != QLatin1String("auto") && text != QLatin1String("any")) {
                bool numeric = false;
                const auto value = text.toInt(&numeric);
                if (!numeric || value < 0 || !std::all_of(text.cbegin(), text.cend(), [](QChar c) {
                    return c >= QLatin1Char('0') && c <= QLatin1Char('9');
                })) return {};
            }
            out.append(text);
        } else if (const auto *choice = qobject_cast<QComboBox *>(inputs_.at(i))) {
            if (choice->currentIndex() < 0) return {};
            out.append(QJsonValue::fromVariant(choice->currentData()));
        } else if (const auto *temperature = qobject_cast<QDoubleSpinBox *>(inputs_.at(i))) {
            const int kelvin = qRound(temperature->value() + 273.15);
            const auto field = fields.at(i).toObject();
            if (temperature->value() == temperature->minimum()) out.append(0);
            else if (kelvin < field.value("min").toInt() || kelvin > field.value("max").toInt()) return {};
            else out.append(kelvin);
        } else {
            const int value = qobject_cast<QSpinBox *>(inputs_.at(i))->value();
            const auto spec = fields.at(i).toObject();
            const int min = spec.value("min").toInt(), step = qMax(1, spec.value("step").toInt());
            if (!(spec.value("zero").toBool() && value == 0) && (value < min || (qint64(value) - min) % step)) return {};
            out.append(value);
        }
    }
    if (selected_.value("kind").toString() == QLatin1String("nvme") && out.size() == 2) {
        const int first = out.at(0).toInt(), second = out.at(1).toInt();
        if (first && second && first >= second) return {};
    }
    return out;
}

void TestingKnobDialog::syncButtons() {
    const bool locked = !allowed_ || writing_ || reading_ || !trialId_.isEmpty() || privileged::coSearchActive();
    const auto now = selected_.value("values").toArray();
    const auto edit = editedValues();
    target_->setEnabled(!locked && target_->count() > 0);
    for (auto *input : inputs_) input->setEnabled(!locked && !stale_);
    if (observeTrace_) observeTrace_->setEnabled(!locked && !stale_);
    refresh_->setEnabled(!locked);
    apply_->setEnabled(!locked && !stale_ && !edit.isEmpty() && edit.size() == now.size() && !equalValues(edit, now));
    if (compare_) compare_->setEnabled(apply_->isEnabled());
    undo_->setEnabled(!locked && !stale_ && selected_.contains("original"));
    keep_->setEnabled(allowed_ && !writing_ && !reading_);
    revert_->setEnabled(keep_->isEnabled());
}

void TestingKnobDialog::setTrial(const QJsonObject &trial) {
    trialId_ = trial.value("id").toString();
    trialDeadline_ = trial.value("deadline_ms").toInteger();
    // Already over: root's timer is restoring the value or has done it.
    if (trialDeadline_ <= TrialBar::nowMs()) trialId_.clear();
    const bool active = !trialId_.isEmpty();
    trialRow_->setVisible(active);
    if (!active) { trialTimer_->stop(); return; }
    trialTimer_->start();
    updateTrial();
}

void TestingKnobDialog::updateTrial() {
    const qint64 left = trialDeadline_ - TrialBar::nowMs();
    trialText_->setText(tr("Keep this change? The previous value returns in %1 s.").arg(qMax<qint64>(0, (left + 999) / 1000)));
    if (left <= 0) control(QStringLiteral("testing_revert"));
}

void TestingKnobDialog::control(const QString &op) {
    const bool restore = op == QLatin1String("testing_restore");
    if (restore && privileged::coSearchActive()) { status_->setText(privileged::coSearchUnavailable()); return; }
    if (!allowed_ || reading_ || writing_) return;
    QJsonObject request{{"op", op}};
    if (restore) for (const auto &key : {"kind", "id", "identity"}) request.insert(QLatin1String(key), selected_.value(QLatin1String(key)));
    else request.insert(QStringLiteral("trial"), trialId_);
    setTrial({});
    writing_ = true;
    status_->setText(op == QLatin1String("testing_keep") ? tr("Keeping the change…") : tr("Restoring the value…"));
    syncButtons();
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("tune-helper")), request, this,
        [this, op, restore](const privileged::Result &result) {
            writing_ = false;
            if (restore && result.ok() && selected_.value("kind") == QLatin1String("nvidia"))
                Q_EMIT nvidiaSaved(selected_.value("id").toString(), selected_.value("values").toArray().at(0).toString(),
                                   selected_.value("original").toArray().at(0).toString());
            if (!allowed_) { reject(); return; }
            QStringList restored;
            for (const auto &table : healthtesting::restoreReport(result.json.value("results").toArray()).tables)
                for (const auto &row : table.rows)
                    restored << tr("%1: original %2 · set in Testing %3 · now %4. %5").arg(row.at(0), row.at(1), row.at(2), row.at(3), row.at(4));
            refresh(token(selected_), !restored.isEmpty() ? restored.join(QLatin1Char('\n')) : !result.ok() ? result.message()
                : op == QLatin1String("testing_keep") ? tr("Kept. The original value can still be restored.")
                : result.json.value("already_ended").toBool() ? tr("The trial has ended. The running value is shown.")
                : tr("The previous value is back."));
        }, 65000, [this] {
            status_->setText(tr("The helper timed out and is still finishing. Refresh before retrying."));
        });
}

QJsonObject TestingKnobDialog::writeRequest(const QJsonArray &values) const {
    return {{"op", "testing_write"}, {"kind", selected_.value("kind")}, {"id", selected_.value("id")},
            {"identity", selected_.value("identity")}, {"expected", selected_.value("values")}, {"values", values}};
}

void TestingKnobDialog::compare() {
    const auto values = editedValues();
    if (!compare_->isEnabled() || values.size() != 1) return;
    const auto field = selected_.value("fields").toArray().at(0).toObject();
    const auto shown = [&](const QJsonValue &value) {
        if (!field.value("choices").toArray().isEmpty()) return choiceText(value);
        const auto unit = field.value("unit").toString();
        return value.toVariant().toString() + (unit.isEmpty() ? QString() : QLatin1Char(' ') + unit);
    };
    const auto a = shown(selected_.value("values").toArray().at(0)), b = shown(values.at(0));
    if (QMessageBox::question(this, tr("A/B Experiment"),
        tr("A · %1\nB · %2\n\nCenturion measures battery draw in A-B-B-A order and then returns to A. It also times the NVMe drives behind the setting. The run takes three to four minutes. Your password is needed once, after about a minute.\n\nRun on battery. Keep the workload, profile and screen brightness the same, and stop the screen from dimming. If B causes a problem, A returns by itself within three minutes.").arg(a, b),
        QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) return;
    if (!compare_->isEnabled()) return; // access can end while the question is open
    Q_EMIT compareRequested(writeRequest(values), selected_.value("label").toString(), a, b);
    reject();
}

void TestingKnobDialog::apply() {
    if (privileged::coSearchActive()) { status_->setText(privileged::coSearchUnavailable()); return; }
    if (!allowed_ || reading_ || writing_ || stale_ || selected_.isEmpty()) return;
    const QString key = token(selected_);
    const QString kind = selected_.value("kind").toString();
    const auto original = selected_.value("values").toArray();
    const auto values = editedValues();
    if (values.isEmpty() || values.size() != original.size() || equalValues(values, original)) return;

    const auto id = selected_.value("id");
    QString helper = QStringLiteral("sysadmin-config-helper");
    QJsonObject request = writeRequest(values);
    if (kind == QLatin1String("pcie") && observeTrace_ && observeTrace_->isChecked() && selected_.value("trace_available").toBool())
        request.insert(QStringLiteral("observe_trace"), true);
    if (kind == QLatin1String("firmware")) {
        helper = QStringLiteral("fwattr-helper");
        request = QJsonObject{{"testing", true},
            {"batch", QJsonArray{QJsonObject{{"path", id}, {"value", values.at(0)}, {"expected", original.at(0)}}}}};
    }

    writing_ = true;
    status_->setText(kind == QLatin1String("pcie") ? tr("Applying and observing the PCIe link…")
                                                    : tr("Applying and checking the value…"));
    syncButtons();
    privileged::runUntilExit(privileged::helperPath(helper), request, this, [this, key, kind, original, values](const privileged::Result &result) {
        writing_ = false;
        const auto operation = result.json.value("pcie_change").toObject();
        if (result.ok() && kind == QLatin1String("nvidia"))
            Q_EMIT nvidiaSaved(selected_.value("id").toString(), original.at(0).toString(), values.at(0).toString());
        if (!allowed_) {
            reject();
            return;
        }
        setTrial(result.json.value("trial").toObject());
        const auto aspmBefore = result.json.value("aspm_original").toObject();
        const auto aspmAfter = result.json.value("aspm_applied").toObject();
        if (!aspmBefore.isEmpty() && !aspmAfter.isEmpty()) showAspmChange(aspmBefore, aspmAfter);
        if (!operation.isEmpty()) {
            showPcieChange(operation);
            const auto samples = operation.value("samples").toArray();
            const auto latest = samples.isEmpty() ? QJsonObject{} : samples.last().toObject();
            const auto generation = [this](const QJsonValue &value) {
                return value.isDouble() ? QStringLiteral("Gen %1").arg(value.toInt()) : tr("Unknown");
            };
            auto message = tr("Previous %1 · Requested %2 · Target %3 · Link %4").arg(
                generation(operation.value("before").toObject().value("target")),
                generation(operation.value("requested")), generation(latest.value("target")),
                latest.value("speed").toString(tr("Unknown")));
            if (!result.ok()) message += QLatin1Char('\n') + result.message();
            refresh(key, message);
        } else if (result.ok()) {
            const auto confirmed = kind == QLatin1String("nvidia") ? tr("Saved for the next module load.")
                                                                  : tr("Applied and confirmed.");
            refresh(key, confirmed);
        } else {
            stale_ = true;
            const auto rows = result.json.value("results").toArray();
            const auto detail = rows.isEmpty() ? QString() : rows.at(0).toObject().value("error").toString();
            status_->setText(detail.isEmpty() ? result.message() : detail);
            syncButtons();
        }
    }, 65000, [this] {
        status_->setText(tr("The helper timed out and is still finishing. Refresh before retrying."));
    });
}

void TestingKnobDialog::showPcieChange(const QJsonObject &operation) {
    if (!details_) return;
    const auto text = [this](const QJsonValue &value) {
        return value.isString() ? value.toString() : value.isDouble() ? QString::number(value.toInt()) : tr("Unknown");
    };
    QStringList lines, functions;
    for (const auto &item : operation.value("functions").toArray())
        functions << item.toString();
    lines << tr("Port %1").arg(text(operation.value("port")))
          << tr("Requested generation %1").arg(text(operation.value("requested")))
          << tr("Devices on this port %1").arg(functions.isEmpty() ? tr("Unknown") : functions.join(QStringLiteral(", ")))
          << tr("ASPM policy %1").arg(text(operation.value("policy")));
    if (const auto error = operation.value("errno"); error.isDouble())
        lines << tr("Kernel error number %1").arg(error.toInt());
    const auto sample = [&](const QJsonObject &value, const QString &when) {
        if (const auto error = value.value("error"); error.isString()) {
            lines << QStringLiteral("%1 · %2").arg(when, error.toString());
            return;
        }
        lines << tr("%1 · Target Gen %2 · Link %3 · Width %4").arg(
            when, text(value.value("target")), text(value.value("speed")), text(value.value("width")));
    };
    sample(operation.value("before").toObject(), tr("Before apply"));
    for (const auto &item : operation.value("samples").toArray()) {
        const auto value = item.toObject();
        sample(value, tr("+%1 ms").arg(value.value("elapsed_ms").toInt()));
    }
    const auto trace = operation.value("trace").toObject();
    if (!trace.isEmpty()) {
        const auto events = trace.value("events").toArray();
        const auto error = trace.value("error").toString();
        if (!error.isEmpty()) lines << tr("Kernel trace unavailable · %1").arg(error);
        else if (events.isEmpty()) lines << tr("Kernel trace recorded no PCIe link events for this port.");
        else {
            lines << tr("Kernel PCIe link events");
            for (const auto &event : events) lines << event.toString();
        }
    }
    details_->setPlainText(lines.join(QLatin1Char('\n')));
    detailsButton_->show();
}

void TestingKnobDialog::showAspmChange(const QJsonObject &before, const QJsonObject &after) {
    if (!details_) return;
    QStringList lines;
    const auto enabled = [this](const QJsonValue &value) {
        if (value.toString() == QLatin1String("1")) return tr("Enabled");
        return value.toString() == QLatin1String("0") ? tr("Disabled") : tr("Unknown");
    };
    for (auto it = before.begin(); it != before.end(); ++it) {
        const auto current = after.value(it.key());
        if (it.value() != current)
            lines << QStringLiteral("%1 · %2 → %3").arg(it.key(), enabled(it.value()), enabled(current));
    }
    if (!lines.isEmpty()) lines.prepend(selected_.value("label").toString());
    details_->setPlainText(lines.join(QLatin1Char('\n')));
    detailsButton_->setVisible(!lines.isEmpty());
    details_->setVisible(!lines.isEmpty() && detailsButton_->isChecked());
}
