#include "testingpresets.h"

#include "diagsources.h"
#include "glyphs.h"
#include "pcihardware.h"
#include "privileged.h"

#include "pageparts.h"
#include "theme.h"
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
constexpr int NameRole = Qt::UserRole;

/// {hardware, setting} of a journal or preset entry, without the raw addresses.
QStringList describe(const QJsonObject &entry) {
    const auto label = entry.value("label").toString(), kind = entry.value("kind").toString();
    auto hardware = pcihardware::title(entry.value("id").toString());
    if (hardware.isEmpty()) hardware = label.contains(QStringLiteral(" · ")) ? label.section(QStringLiteral(" · "), 0, 0) : kind == QLatin1String("nvme") ? label : TestingPresets::tr("System");
    const auto setting = kind == QLatin1String("nvme") ? QStringLiteral("HCTM T1 / T2") : kind == QLatin1String("pcie-l1") ? QStringLiteral("ASPM L1")
        : label.section(QStringLiteral(" · "), -1);
    return {hardware, setting};
}

QTreeWidget *table(const QStringList &headers, QWidget *parent) {
    auto *out = new QTreeWidget(parent);
    out->setHeaderLabels(headers);
    out->setAlternatingRowColors(true);
    out->setAllColumnsShowFocus(true);
    out->header()->setStretchLastSection(false);
    out->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    out->setTextElideMode(Qt::ElideRight);
    return out;
}

/// The hardware column takes the space the others leave.
void fitColumns(QTreeWidget *tree) {
    for (int i = 1; i < tree->columnCount(); ++i) {
        tree->resizeColumnToContents(i);
        tree->setColumnWidth(i, std::clamp(tree->columnWidth(i), 90, 220));
    }
}

/// The L1 states of a PCIe link are saved together. Only those that differ are worth a cell.
QJsonValue changedOnly(const QJsonValue &value, const QJsonValue &other) {
    if (!value.isObject()) return value;
    QJsonObject out;
    const auto states = value.toObject();
    for (auto it = states.begin(); it != states.end(); ++it) if (other[it.key()] != it.value()) out.insert(it.key(), it.value());
    return out;
}

QTreeWidgetItem *row(const QStringList &texts, const QJsonObject &entry) {
    auto *item = new QTreeWidgetItem(texts);
    for (int i = 0; i < texts.size(); ++i) item->setToolTip(i, i == 0 ? entry.value("label").toString() : texts.at(i));
    return item;
}

/// "label: error" of every setting that failed.
QStringList failures(const QJsonArray &results) {
    QStringList out;
    for (const auto &item : results) {
        const auto entry = item.toObject();
        if (entry.contains("error")) out << QStringLiteral("%1: %2").arg(describe(entry).join(QStringLiteral(" · ")), entry.value("error").toString());
    }
    return out;
}
}

TestingPresets::TestingPresets(QWidget *parent) : QWidget(parent),
    effect_(table({tr("Hardware"), tr("Setting"), tr("Original"), tr("Now")}, this)),
    presets_(table({tr("Preset / hardware"), tr("Setting"), tr("Value")}, this)),
    save_(new QPushButton(tr("Save as preset…"), this)), apply_(new QPushButton(tr("Apply now"), this)),
    boot_(new QPushButton(tr("Load at startup"), this)), delete_(new QPushButton(tr("Delete"), this)), status_(new QLabel(this)) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 4);
    auto *guide = new QLabel(tr("A restart resets every setting changed here. Change settings on the other tabs, keep them, and save them as a preset. A preset can be applied by hand or loaded at every startup. It is written only to the hardware it was saved for."), this);
    guide->setWordWrap(true);
    guide->setProperty("role", "muted");
    layout->addWidget(guide);

    auto *columns = new QHBoxLayout;
    columns->setSpacing(16);
    const auto column = [&](const QString &title, QTreeWidget *tree, const QList<QPushButton *> &buttons) {
        auto *side = new QVBoxLayout;
        auto *heading = new QLabel(QStringLiteral("<b>%1</b>").arg(title), this);
        side->addWidget(heading);
        side->addWidget(tree, 1);
        auto *line = new QHBoxLayout;
        for (auto *button : buttons) line->addWidget(button);
        line->addStretch(1);
        side->addLayout(line);
        tree->setAccessibleName(title);
        columns->addLayout(side, 1);
    };
    effect_->setRootIsDecorated(false);
    column(tr("Settings in Effect"), effect_, {save_});
    column(tr("Saved Presets"), presets_, {apply_, boot_, delete_});
    layout->addLayout(columns, 1);
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    status_->setProperty("role", "muted");
    layout->addWidget(status_);

    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        for (QLabel *text : findChildren<QLabel *>(QString(), Qt::FindDirectChildrenOnly)) text->setAlignment(Qt::AlignCenter);
        delete_->setObjectName(QStringLiteral("btnDanger"));
        tablePage(layout, nullptr, {guide, status_}, new ActionBar(delete_, new Keys(save_, apply_, boot_), nullptr));
    }
    glyphs::button(save_, "save");
    glyphs::button(apply_, "play");
    glyphs::button(boot_, "power");
    glyphs::button(delete_, "trash");
    connect(save_, &QPushButton::clicked, this, &TestingPresets::save);
    connect(apply_, &QPushButton::clicked, this, &TestingPresets::apply);
    connect(boot_, &QPushButton::clicked, this, &TestingPresets::toggleBoot);
    connect(delete_, &QPushButton::clicked, this, &TestingPresets::remove);
    connect(presets_, &QTreeWidget::currentItemChanged, this, &TestingPresets::updateButtons);
    updateButtons();
}

void TestingPresets::refresh(const healthtesting::ChangeLog &log) {
    effect_->clear();
    for (const auto &change : log.changes) {
        const auto kind = change.value("kind").toString();
        const auto original = change.value("original"), applied = change.value("applied");
        effect_->addTopLevelItem(row(describe(change) + QStringList{healthtesting::valueText(kind, changedOnly(original, applied)), healthtesting::valueText(kind, changedOnly(applied, original))}, change));
    }
    if (log.changes.isEmpty()) {
        auto *item = new QTreeWidgetItem(effect_, {tr("No changed setting is in effect.")});
        item->setFirstColumnSpanned(true);
        item->setDisabled(true);
    }
    fitColumns(effect_);

    const auto current = selected();
    store_ = diagsrc::loadJson(QStringLiteral("/etc/centurion/testing-presets.json"));
    const auto boot = store_.value("boot").toString();
    presets_->clear();
    for (const auto &entry : store_.value("presets").toArray()) {
        const auto saved = entry.toObject();
        const auto name = saved.value("name").toString();
        const auto settings = saved.value("settings").toArray();
        auto *item = new QTreeWidgetItem(presets_, {name, tr("Settings: %1").arg(settings.size()), name == boot ? tr("Loaded at startup") : QString()});
        item->setData(0, NameRole, name);
        auto font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        for (const auto &setting : settings) {
            const auto one = setting.toObject();
            auto *child = row(describe(one) + QStringList{healthtesting::valueText(one.value("kind").toString(), one.value("value"))}, one);
            child->setData(0, NameRole, name);
            item->addChild(child);
        }
        item->setExpanded(true);
        if (name == current) presets_->setCurrentItem(item);
    }
    if (!presets_->currentItem() && presets_->topLevelItemCount()) presets_->setCurrentItem(presets_->topLevelItem(0));
    if (!presets_->topLevelItemCount()) {
        auto *item = new QTreeWidgetItem(presets_, {tr("No preset is saved yet.")});
        item->setFirstColumnSpanned(true);
        item->setDisabled(true);
    }
    fitColumns(presets_);

    if (!busy_ && status_->text().isEmpty()) {
        const auto result = diagsrc::loadJson(QStringLiteral("/var/lib/centurion/testing-preset-boot.json"));
        const auto name = result.value("name").toString();
        const auto failed = failures(result.value("results").toArray());
        if (!name.isEmpty() && result.value("boot_id").toString() == diagsrc::bootId())
            status_->setText(result.value("ok").toBool() ? tr("“%1” was loaded at this startup.").arg(name)
                : QStringList{tr("“%1” was not loaded completely at this startup.").arg(name), failed.isEmpty() ? result.value("error").toString() : failed.join(QLatin1Char('\n'))}.join(QLatin1Char('\n')));
        else if (!boot.isEmpty()) status_->setText(tr("“%1” is set to load at startup. It was not loaded at this one.").arg(boot));
    }
    updateButtons();
}

void TestingPresets::setWritable(bool writable) {
    writable_ = writable;
    updateButtons();
}

QString TestingPresets::selected() const {
    const auto *item = presets_->currentItem();
    return item ? item->data(0, NameRole).toString() : QString();
}

QJsonObject TestingPresets::preset(const QString &name) const {
    for (const auto &entry : store_.value("presets").toArray())
        if (entry.toObject().value("name") == name) return entry.toObject();
    return {};
}

void TestingPresets::updateButtons() {
    const auto name = selected();
    const bool any = !name.isEmpty() && !busy_, boot = any && store_.value("boot") == name;
    save_->setEnabled(!busy_ && effect_->topLevelItemCount() && !effect_->topLevelItem(0)->isDisabled());
    apply_->setEnabled(any && writable_);
    boot_->setText(boot ? tr("Stop loading at startup") : tr("Load at startup"));
    boot_->setEnabled(any && (writable_ || boot));
    delete_->setEnabled(any);
    const auto locked = writable_ ? QString() : tr("Unlock the experimental settings first.");
    apply_->setToolTip(locked);
    boot_->setToolTip(boot ? QString() : locked);
}

/// `done` turns a helper reply into the status line. An error without rows is shown as it is.
void TestingPresets::request(const char *helper, const QJsonObject &payload, std::function<QString(const QJsonObject &)> done) {
    if (privileged::coSearchActive()) { status_->setText(privileged::coSearchUnavailable()); return; }
    busy_ = true;
    status_->setText(tr("Working…"));
    updateButtons();
    Q_EMIT changed();
    privileged::runUntilExit(privileged::helperPath(QLatin1String(helper)), payload, this, [this, done = std::move(done)](const privileged::Result &result) {
        busy_ = false;
        status_->setText(result.ok() || result.json.contains("results") ? done(result.json) : result.message());
        Q_EMIT changed();
    }, 175000);
}

void TestingPresets::save() {
    const auto name = QInputDialog::getText(this, tr("Save Preset"), tr("Name of the preset")).trimmed();
    if (name.isEmpty()) return;
    if (!preset(name).isEmpty() && QMessageBox::question(this, tr("Save Preset"), tr("Replace the preset “%1” with the settings in effect now?").arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    request("tune-helper", {{"op", "testing_preset_save"}, {"name", name}}, [name](const QJsonObject &reply) {
        QStringList skipped;
        for (const auto &label : reply.value("skipped").toArray()) skipped << label.toString();
        const auto saved = tr("Saved “%1”. Settings in it: %2.").arg(name).arg(reply.value("saved").toInt());
        return skipped.isEmpty() ? saved : saved + QLatin1Char('\n') + tr("Left out, because something else changed them since: %1").arg(skipped.join(QStringLiteral("; ")));
    });
}

void TestingPresets::apply() {
    const auto name = selected();
    QStringList lines;
    for (const auto &setting : preset(name).value("settings").toArray()) {
        const auto one = setting.toObject();
        lines << QStringLiteral("%1 → %2").arg(describe(one).join(QStringLiteral(" · ")), healthtesting::valueText(one.value("kind").toString(), one.value("value")));
    }
    if (QMessageBox::warning(this, tr("Apply Preset"),
            tr("These settings are written now, without the 15-second trial:\n\n%1\n\nA device can be interrupted for a moment. Save your work first. Apply “%2”?").arg(lines.join(QLatin1Char('\n')), name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes || !apply_->isEnabled()) return;
    request("tune-helper", {{"op", "testing_preset_apply"}, {"name", name}}, [name](const QJsonObject &reply) {
        const auto failed = failures(reply.value("results").toArray());
        return failed.isEmpty() ? tr("“%1” is in effect.").arg(name)
                                : tr("“%1” was not applied completely.").arg(name) + QLatin1Char('\n') + failed.join(QLatin1Char('\n'));
    });
}

void TestingPresets::toggleBoot() {
    const auto name = selected();
    const bool on = store_.value("boot") != name;
    if (on && (QMessageBox::warning(this, tr("Load at Startup"),
            tr("Centurion writes the settings of “%1” at every startup, after the Optimizations preset. This turns on the centurion-tune service and needs the administrator password.\n\nUse only settings that have run without problems. If the machine does not start properly, the boot guard pauses this preset together with the others. Continue?").arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes || !boot_->isEnabled())) return;
    request("tune-admin-helper", {{"op", "testing_preset_boot"}, {"name", on ? QJsonValue(name) : QJsonValue()}}, [name, on](const QJsonObject &reply) {
        if (!on) return tr("No preset is loaded at startup now.");
        return reply.value("service").toBool() ? tr("“%1” is loaded from the next startup on.").arg(name)
                                               : tr("“%1” is chosen, but the centurion-tune service could not be turned on. Turn it on to load the preset.").arg(name);
    });
}

void TestingPresets::remove() {
    const auto name = selected();
    if (QMessageBox::question(this, tr("Delete Preset"), tr("Delete “%1”? The settings in effect now do not change.").arg(name),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    request("tune-helper", {{"op", "testing_preset_delete"}, {"name", name}}, [name](const QJsonObject &) { return tr("“%1” is deleted.").arg(name); });
}
