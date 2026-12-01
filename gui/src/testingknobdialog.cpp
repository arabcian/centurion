#include "testingknobdialog.h"

#include "privileged.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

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
}

TestingKnobDialog::TestingKnobDialog(const QString &section, UndoLog &undoLog, QWidget *parent)
    : QDialog(parent), section_(section), target_(new QComboBox(this)), status_(label({}, this)),
      hint_(label({}, this)), form_(new QFormLayout), undoLog_(undoLog) {
    setWindowTitle(tr("Experimental Settings"));
    resize(580, 330);
    auto *outer = new QVBoxLayout(this);
    auto *selection = new QFormLayout;
    selection->addRow(tr("Setting or device"), target_);
    outer->addLayout(selection);
    outer->addWidget(hint_);
    outer->addLayout(form_);
    outer->addWidget(status_);
    outer->addStretch(1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    refresh_ = buttons->addButton(tr("Refresh"), QDialogButtonBox::ActionRole);
    undo_ = buttons->addButton(tr("Restore previous value"), QDialogButtonBox::ActionRole);
    apply_ = buttons->addButton(tr("Apply"), QDialogButtonBox::ApplyRole);
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &TestingKnobDialog::reject);
    connect(refresh_, &QPushButton::clicked, this, [this] { refresh(token(selected_)); });
    connect(apply_, &QPushButton::clicked, this, [this] { apply(false); });
    connect(undo_, &QPushButton::clicked, this, [this] { apply(true); });
    connect(target_, &QComboBox::currentIndexChanged, this, [this] { showFields(); });
    refresh();
}

void TestingKnobDialog::reject() {
    if (!writing_) QDialog::reject();
}

void TestingKnobDialog::revoke() {
    allowed_ = false;
    reject();
}

void TestingKnobDialog::refresh(const QString &selected, const QString &confirmed) {
    if (!allowed_ || reading_ || writing_) return;
    reading_ = true;
    status_->setText(tr("Checking writable settings…"));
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
                    const auto items = result.json.value("items").toArray();
                    for (const auto &entry : items) {
                        const auto row = entry.toObject();
                        target_->addItem(row.value("label").toString(), row);
                        if (token(row) == selected) target_->setCurrentIndex(target_->count() - 1);
                    }
                }
            }
            if (!result.ok()) status_->setText(result.message());
            else if (target_->count() == 0) status_->setText(tr("No writable settings in this section are available on the running device."));
            else status_->setText(confirmed);
            showFields();
        }, 60000);
}

void TestingKnobDialog::showFields() {
    inputs_.clear();
    while (form_->rowCount()) form_->removeRow(0);
    selected_ = target_->currentData().toJsonObject();
    const QString kind = selected_.value("kind").toString();
    if (kind == QLatin1String("pcie"))
        hint_->setText(tr("A live speed change can retrain the link and temporarily interrupt the device. A GPU driving the display can briefly blank or freeze it."));
    else if (kind == QLatin1String("pcie-aspm"))
        hint_->setText(tr("Linux can change L1 and its substates together. The current ASPM policy can limit which states become active."));
    else if (kind == QLatin1String("pcie-runtime"))
        hint_->setText(tr("auto lets the driver suspend an idle device. on keeps runtime power management disabled for this device."));
    else if (kind == QLatin1String("nvme"))
        hint_->setText(tr("Temperatures are in kelvin. Set a threshold to 0 to disable it. Active thresholds must be within the controller range, and T1 must be below T2 when both are active."));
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
            for (const auto &choice : choices) {
                const auto value = choice.toString();
                input->addItem(value == QLatin1String("0") ? tr("Disabled") :
                               value == QLatin1String("1") ? tr("Enabled") : value, value);
            }
            input->setCurrentIndex(input->findData(current.at(i).toString()));
            form_->addRow(name, input);
            connect(input, &QComboBox::currentIndexChanged, this, [this] { syncButtons(); });
            inputs_.append(input);
        } else if (field.value("text").toBool()) {
            auto *input = new QLineEdit(current.at(i).toString(), this);
            input->setMaxLength(24);
            input->setPlaceholderText(tr("No Centurion override"));
            const auto running = field.value("running").toString();
            form_->addRow(tr("Running value"), label(running.isEmpty() ? tr("Unknown") : running, this));
            form_->addRow(name, input);
            connect(input, &QLineEdit::textChanged, this, [this] { syncButtons(); });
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
            out.append(line->text().trimmed());
        } else if (const auto *choice = qobject_cast<QComboBox *>(inputs_.at(i))) {
            if (choice->currentIndex() < 0) return {};
            out.append(choice->currentData().toString());
        } else {
            const int value = qobject_cast<QSpinBox *>(inputs_.at(i))->value();
            const auto spec = fields.at(i).toObject();
            const int min = spec.value("min").toInt(), step = qMax(1, spec.value("step").toInt());
            if (!(spec.value("zero").toBool() && value == 0) && (value < min || (value - min) % step)) return {};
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
    const bool locked = !allowed_ || writing_ || reading_;
    const auto now = selected_.value("values").toArray();
    const auto edit = editedValues();
    const auto previous = undoLog_.value(token(selected_));
    target_->setEnabled(!locked && target_->count() > 0);
    for (auto *input : inputs_) input->setEnabled(!locked && !stale_);
    refresh_->setEnabled(!locked);
    apply_->setEnabled(!locked && !stale_ && !edit.isEmpty() && edit.size() == now.size() && !equalValues(edit, now));
    undo_->setEnabled(!locked && !stale_ && !previous.original.isEmpty() && equalValues(previous.applied, now));
}

void TestingKnobDialog::apply(bool restore) {
    if (!allowed_ || reading_ || writing_ || stale_ || selected_.isEmpty()) return;
    const QString key = token(selected_);
    const QString kind = selected_.value("kind").toString();
    const auto original = selected_.value("values").toArray();
    const auto previous = undoLog_.value(key);
    if (restore && !equalValues(original, previous.applied)) return;
    const auto values = restore ? previous.original : editedValues();
    if (values.isEmpty() || values.size() != original.size() || equalValues(values, original)) return;

    const auto id = selected_.value("id");
    QString helper = QStringLiteral("sysadmin-config-helper");
    QJsonObject request{{"op", "testing_write"}, {"kind", kind}, {"id", id},
                       {"identity", selected_.value("identity")}, {"expected", original}, {"values", values}};
    if (restore && kind == QLatin1String("pcie-aspm")) {
        request.insert(QStringLiteral("aspm_restore"), previous.aspmOriginal);
        request.insert(QStringLiteral("aspm_expected"), previous.aspmApplied);
    }
    if (kind == QLatin1String("firmware")) {
        helper = QStringLiteral("fwattr-helper");
        request = QJsonObject{{"batch", QJsonArray{QJsonObject{{"path", id}, {"value", values.at(0)}, {"expected", original.at(0)}}}}};
    }

    writing_ = true;
    status_->setText(tr("Applying and checking the value…"));
    syncButtons();
    privileged::runUntilExit(privileged::helperPath(helper), request, this, [this, key, kind, original, values, restore](const privileged::Result &result) {
        writing_ = false;
        if (result.ok()) {
            if (restore) undoLog_.remove(key);
            else undoLog_.insert(key, Undo{original, values, result.json.value("aspm_original").toObject(),
                                            result.json.value("aspm_applied").toObject()});
        }
        if (!allowed_) {
            reject();
            return;
        }
        if (result.ok()) {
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
