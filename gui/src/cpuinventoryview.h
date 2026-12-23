#pragma once

#include "glyphs.h"

#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>
#include <functional>

// Read-only presentation of the helper replies. No hardware calls or tuning
// decisions belong here; in particular, a mapped feature is not a verified write.
class CpuInventoryView final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(CpuInventoryView)
public:
    enum class Kind { Capabilities, AodRanges, AdvancedLive };

    explicit CpuInventoryView(Kind kind, QWidget *parent = nullptr)
        : QWidget(parent), kind_(kind)
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        status_ = new QLabel(this);
        status_->setTextFormat(Qt::PlainText);
        status_->setWordWrap(true);
        layout->addWidget(status_);
        tree_ = new QTreeWidget(this);
        tree_->setObjectName(kind == Kind::Capabilities ? "cpuCapabilitiesTree" :
                             kind == Kind::AodRanges ? "acpiAodTree" : "advancedLiveTree");
        tree_->setHeaderLabels({tr("Item"), tr("Value"), tr("Details")});
        tree_->setAlternatingRowColors(true);
        tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        tree_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        tree_->header()->setSectionResizeMode(QHeaderView::Interactive);
        tree_->header()->resizeSection(0, 250);
        tree_->header()->resizeSection(1, 210);
        tree_->header()->setStretchLastSection(true);
        layout->addWidget(tree_, 1);
        copy_ = new QPushButton(tr("Copy raw JSON"), this);
        copy_->setEnabled(false);
        layout->addWidget(copy_, 0, Qt::AlignRight);
        QObject::connect(copy_, &QPushButton::clicked, this, [this] {
            QApplication::clipboard()->setText(QString::fromUtf8(QJsonDocument(raw_).toJson()));
        });
    }

    void bindToggle(QPushButton *button, QPushButton *other, const QString &hideText,
                    std::function<void()> read) {
        button->setCheckable(true);
        const auto readText = button->text();
        hide();
        QObject::connect(button, &QPushButton::toggled, this,
            [this, button, other, hideText, readText, read](bool open) {
                button->setText(open ? hideText : readText);
                setVisible(open);
                if (!open) return;
                if (other) other->setChecked(false);
                if (beginRead()) read();
            });
    }

    /// Everything around the table in one row above it: heading, note, "Copy raw JSON" and the page's own action.
    void setHeading(const QString &title, const char *glyph, QPushButton *action = nullptr) {
        auto *heading = new glyphs::Caption(title, QString::fromLatin1(glyph), 14);
        heading->setProperty("role", "cardTitle");
        status_->setProperty("role", "muted");
        auto *row = new QHBoxLayout;
        row->addWidget(heading);
        row->addWidget(status_, 1);
        row->addWidget(copy_);
        if (action) row->addWidget(action);
        static_cast<QVBoxLayout *>(layout())->insertLayout(0, row);
        tree_->header()->resizeSection(0, 320);
        // The page's spare height decides, not the tree's own hint: that would scroll the page.
        tree_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
        tree_->setMinimumHeight(100);
    }

    // A collapsed panel may still have a request in flight. Reopening it must
    // reuse that request rather than triggering another authorization dialog.
    bool beginRead() {
        if (pending_) return false;
        pending_ = true;
        raw_ = {};
        copy_->setEnabled(false);
        tree_->clear();
        status_->setText(tr("Reading hardware information…"));
        return true;
    }

    void setAdvancedFeature(const QString &feature) { advancedFeature_ = feature; }

    void finishRead(const QJsonObject &reply, const QString &error = {}) {
        pending_ = false;
        raw_ = reply;
        copy_->setEnabled(!reply.isEmpty());
        tree_->clear();
        if (!error.isEmpty() || !reply.value("ok").toBool()) {
            status_->setText(tr("Could not read hardware information: %1")
                .arg(!error.isEmpty() ? error : reply.value("error").toString(tr("Invalid helper reply"))));
            return;
        }
        status_->setText(kind_ == Kind::Capabilities
            ? tr("Read-only snapshot. Mapped features are not proof of write support; factory limits are not rollback values.")
            : kind_ == Kind::AodRanges
                ? tr("Read-only ACPI inventory. Reported ranges are not recommended or verified stable settings.")
                : tr("A successful read does not guarantee stability. Check the allowed range before testing."));
        if (kind_ == Kind::Capabilities) capabilities(reply);
        else if (kind_ == Kind::AodRanges) aodRanges(reply);
        else advancedLive(reply);
        tree_->scrollToTop();
    }

private:
    static QString unavailable() { return tr("Not reported"); }

    static QString value(const QJsonValue &v, const QString &unit = {}) {
        if (v.isNull() || v.isUndefined()) return unavailable();
        if (v.isBool()) return v.toBool() ? tr("Yes") : tr("No");
        if (v.isDouble()) {
            const auto number = QLocale().toString(v.toDouble(), 'g', 15);
            return unit.isEmpty() ? number : number + " " + unit;
        }
        if (v.isString()) return v.toString().isEmpty() ? unavailable() : v.toString();
        if (v.isArray()) {
            QStringList parts;
            for (const auto &item : v.toArray()) {
                if (item.isArray() || item.isObject()) return tr("See raw JSON");
                parts << value(item, unit);
            }
            return parts.isEmpty() ? tr("None reported") : parts.join(", ");
        }
        return tr("See raw JSON");
    }

    static QString featureName(const QString &key) {
        if (key == "shaper") return tr("Curve Shaper");
        if (key == "igpu") return tr("iGPU Curve Optimizer");
        if (key == "ppt") return tr("PBO · PPT");
        if (key == "tdc") return tr("PBO · TDC");
        if (key == "edc") return tr("PBO · EDC");
        if (key == "tctl") return tr("PBO · Temperature limit (Tctl)");
        if (key == "scalar") return tr("PBO · Scalar");
        if (key == "fmax") return tr("PBO · Maximum boost frequency (Fmax)");
        if (key == "stapm") return tr("Mobile DPTC · STAPM");
        if (key == "fast") return tr("Mobile DPTC · Fast PPT");
        if (key == "slow") return tr("Mobile DPTC · Slow PPT");
        return key;
    }

    static QString featureList(const QJsonValue &v) {
        if (!v.isArray()) return value(v);
        QStringList names;
        for (const auto &entry : v.toArray())
            names << (entry.isString() ? featureName(entry.toString()) : value(entry));
        return names.isEmpty() ? tr("None reported") : names.join(", ");
    }

    QTreeWidgetItem *section(const QString &name, bool expanded = true) {
        auto *item = new QTreeWidgetItem(tree_, {name});
        auto font = item->font(0);
        font.setBold(true);
        item->setFont(0, font);
        item->setFirstColumnSpanned(true);
        item->setExpanded(expanded);
        return item;
    }

    static QTreeWidgetItem *row(QTreeWidgetItem *parent, const QString &label,
                                const QString &val, const QString &details = {}) {
        auto *item = new QTreeWidgetItem(parent, {label, val, details});
        for (int column = 0; column < 3; ++column)
            item->setToolTip(column, item->text(column));
        return item;
    }

    static void field(QTreeWidgetItem *parent, const QJsonObject &object, const char *key,
                      const QString &label, const QString &unit = {}) {
        row(parent, label, value(object.value(QLatin1String(key)), unit));
    }

    static void showError(QTreeWidgetItem *parent, const QJsonObject &object) {
        if (object.contains("error"))
            field(parent, object, "error", tr("Read error"));
    }

    static void limits(QTreeWidgetItem *parent, const QJsonValue &list) {
        if (!list.isArray() || list.toArray().isEmpty()) {
            row(parent, tr("Measurements"), list.isArray() ? tr("None reported") : unavailable());
            return;
        }
        for (const auto &entry : list.toArray()) {
            const auto limit = entry.toObject();
            const auto unit = limit.value("unit").toString();
            row(parent, value(limit.value("name")), value(limit.value("value"), unit),
                tr("Limit: %1 · Usage: %2").arg(value(limit.value("limit"), unit),
                                                value(limit.value("pct"), "%")));
        }
    }

    static void parameters(QTreeWidgetItem *parent, const QJsonValue &list) {
        if (!list.isArray() || list.toArray().isEmpty()) {
            row(parent, tr("Parameters"), list.isArray() ? tr("None reported") : unavailable());
            return;
        }
        for (const auto &entry : list.toArray()) {
            const auto parameter = entry.toObject();
            const auto min = parameter.value("min"), max = parameter.value("max");
            QStringList details;
            if (parameter.contains("min") || parameter.contains("max"))
                details << tr("Range: %1 – %2").arg(value(min), value(max));
            if (parameter.contains("step")) details << tr("Step: %1").arg(value(parameter.value("step")));
            if (parameter.contains("choices")) details << tr("Choices: %1").arg(value(parameter.value("choices")));
            if (parameter.contains("id")) details << tr("ID: %1").arg(value(parameter.value("id")));
            const auto shown = parameter.contains("current") ? value(parameter.value("current")) :
                (parameter.contains("min") || parameter.contains("max")
                    ? tr("%1 – %2").arg(value(min), value(max)) : unavailable());
            if (!parameter.contains("current") && !details.isEmpty() &&
                (parameter.contains("min") || parameter.contains("max"))) details.removeFirst();
            row(parent, value(parameter.value("name")), shown, details.join(" · "));
        }
    }

    void capabilities(const QJsonObject &reply) {
        const auto cpu = reply.value("cpu").toObject();
        const auto matrix = reply.value("hardware_matrix").toObject();
        auto *overview = section(tr("CPU and firmware"));
        field(overview, reply, "bios", tr("BIOS version"));
        field(overview, cpu, "family", tr("CPU family"));
        if (matrix.contains("family")) field(overview, matrix, "family", tr("Hardware profile"));
        const auto cpuid = matrix.value("cpuid").toArray();
        if (cpuid.size() == 2 && cpuid[0].isDouble() && cpuid[1].isDouble()) {
            row(overview, tr("CPUID family / model"),
                QStringLiteral("0x%1 / 0x%2").arg(cpuid[0].toInt(), 0, 16).arg(cpuid[1].toInt(), 0, 16));
        } else field(overview, matrix, "cpuid", tr("CPUID family / model"));
        field(overview, cpu, "readback_supported", tr("Curve Optimizer readback supported"));
        field(overview, cpu, "live_readback", tr("Live offsets read in this report"));
        field(overview, cpu, "physical_slot_map_verified", tr("Physical slot mapping verified"));
        field(overview, cpu, "verification", tr("Readback verification"));
        if (cpu.contains("reason")) field(overview, cpu, "reason", tr("Readback note"));
        showError(overview, cpu);
        const auto hold = reply.value("boot_hold");
        row(overview, tr("Boot safety hold"), hold.isNull() ? tr("No hold reported") : value(hold));

        auto *features = section(tr("Hardware feature support"));
        if (matrix.contains("supported")) field(features, matrix, "supported", tr("Supported hardware profile"));
        const auto mapped = matrix.value("features").toObject();
        if (mapped.isEmpty()) row(features, tr("Feature inventory"), unavailable());
        for (auto it = mapped.constBegin(); it != mapped.constEnd(); ++it) {
            const auto f = it.value().toObject();
            const auto m = f.value("mapped");
            row(features, featureName(it.key()),
                m.isBool() ? (m.toBool() ? tr("Mapped") : tr("Not mapped")) : unavailable(),
                tr("Probe allowed: %1 · Experimental mobile profile: %2 · Write candidate: %3")
                    .arg(value(f.value("probe_allowed")), value(f.value("experimental_chiplet")), value(f.value("write_profile"))));
        }

        auto *factory = section(tr("PBO factory limits"));
        const auto defaults = reply.value("factory").toObject();
        showError(factory, defaults);
        field(factory, defaults, "fused_ppt_w", tr("PPT (package power)"), "W");
        field(factory, defaults, "fused_tdc_a", tr("TDC (sustained current)"), "A");
        field(factory, defaults, "fused_edc_a", tr("EDC (peak current)"), "A");
        field(factory, defaults, "scalar", tr("Scalar"), "×");
        field(factory, defaults, "fmax_mhz", tr("Maximum boost frequency (Fmax)"), "MHz");
        field(factory, defaults, "fused_apu_slow_w", tr("Fused APU slow PPT"), "W");
        field(factory, defaults, "tdp_w", tr("Sustained power (TDP)"), "W");
        field(factory, defaults, "tjmax_c", tr("Maximum junction temperature"), "°C");
        field(factory, defaults, "overclockable", tr("Firmware reports overclockable"));
        field(factory, defaults, "expo_active", tr("EXPO active"));
        field(factory, defaults, "ln2_mode", tr("LN2 mode"));

        const auto pm = reply.value("pm").toObject();
        auto *power = section(tr("Power, current and temperature telemetry"));
        showError(power, pm);
        limits(power, pm.value("limits"));
        auto *mobile = section(tr("Mobile DPTC limits"));
        limits(mobile, reply.value("mobile_limits"));
        for (const auto &entry : pm.value("dptc").toArray()) {
            const auto headroom = entry.toObject();
            row(mobile, tr("%1 headroom").arg(value(headroom.value("name"))),
                value(headroom.value("headroom_w"), "W"));
        }

        auto *driver = section(tr("SMU driver and PM table"), false);
        const auto d = matrix.value("driver").toObject();
        field(driver, matrix, "atomic_node", tr("Atomic driver device present"));
        field(driver, d, "driver_version", tr("Driver version"));
        field(driver, d, "smu_version", tr("SMU version"));
        field(driver, d, "driver_codename", tr("Driver codename ID"));
        field(driver, d, "pm_table_version", tr("PM table version"));
        field(driver, d, "pm_table_layout", tr("Recognized PM table layout"));
        field(driver, d, "pm_table_min_bytes", tr("Minimum PM table size"), tr("bytes"));
        field(driver, pm, "version", tr("Sample PM table version"));
        field(driver, pm, "layout", tr("Sample PM table layout"));
        if (pm.contains("bytes")) field(driver, pm, "bytes", tr("Actual PM table size"), tr("bytes"));

        auto *policy = section(tr("Trial policies"), false);
        const auto shaper = reply.value("curve_shaper").toObject();
        field(policy, shaper, "rows", tr("Curve Shaper frequency bands"));
        field(policy, shaper, "columns", tr("Curve Shaper temperature bands"));
        row(policy, tr("Curve Shaper read"), shaper.value("read") == QJsonValue("advanced_read")
            ? tr("Advanced live read") : shaper.value("read") == QJsonValue("unavailable") ? tr("Unavailable") : value(shaper.value("read")));
        for (const auto &pair : {qMakePair(tr("Curve Shaper write"), shaper.value("write")),
                                 qMakePair(tr("iGPU Curve Optimizer write"), reply.value("igpu_co")),
                                 qMakePair(tr("Live PBO write"), reply.value("live_pbo_write"))}) {
            const auto code = pair.second.toString();
            row(policy, pair.first, code == "unavailable" ? tr("Unavailable") :
                code == "read_only" ? tr("Read only") :
                code == "qualified_trial_only" ? tr("Qualified trial only") :
                code == "qualified_reduction_trial_only" ? tr("Qualified reduction trial only") :
                code == "experimental_chiplet_trial_keep" ? tr("Experimental mobile trial with optional Keep") : value(pair.second));
        }
        row(policy, tr("PBO trial candidates"), featureList(reply.value("pbo_trials")));
        row(policy, tr("Mobile trial candidates"), featureList(reply.value("mobile_trials")));

        auto *aod = section(tr("ACPI AOD discovery"), false);
        const auto discovery = reply.value("aod").toObject();
        field(aod, discovery, "variable_present", tr("Firmware variable present"));
        field(aod, discovery, "mapped", tr("Verified variable mapping"));
        const auto hints = discovery.value("aml_hints");
        if (!hints.isArray() || hints.toArray().isEmpty())
            row(aod, tr("AML hints"), hints.isArray() ? tr("None reported") : unavailable());
        else for (const auto &entry : hints.toArray()) {
            const auto hint = entry.toObject();
            row(aod, tr("AML hint"), value(hint.value("tag")), tr("Table: %1").arg(value(hint.value("table"))));
        }
        parameters(aod, discovery.value("parameters"));
    }

    void advancedLive(const QJsonObject &reply) {
        auto *summary = section(tr("Live settings"));
        row(summary, tr("Feature"), featureName(advancedFeature_));
        const auto qualified = reply.value("qualified");
        row(summary, tr("Experimental mobile profile"), value(reply.value("experimental_chiplet")));
        row(summary, tr("Write candidate"), value(qualified),
            qualified.isBool() && !qualified.toBool() ? tr("Read only. No verified write profile for this firmware and feature.") : QString());
        const auto setting = reply.value("live").toObject().value(advancedFeature_);
        if (advancedFeature_ == "shaper") {
            auto *curve = section(tr("Curve Shaper offsets"));
            const QStringList bands{tr("Minimum"), tr("Low"), tr("Medium"), tr("High"), tr("Maximum")};
            const auto rows = setting.toArray();
            if (rows.size() != bands.size()) {
                row(curve, tr("Offsets"), unavailable());
                return;
            }
            for (int i = 0; i < bands.size(); ++i) {
                const auto points = rows.at(i).toArray();
                row(curve, bands.at(i),
                    points.size() == 3 ? tr("Cold: %1").arg(value(points.at(0))) : unavailable(),
                    points.size() == 3 ? tr("Moderate: %1 · Hot: %2").arg(value(points.at(1)), value(points.at(2))) : unavailable());
            }
        } else {
            QString unit;
            if (advancedFeature_ == "igpu") unit = tr("points");
            else if (advancedFeature_ == "fmax") unit = "MHz";
            else if (advancedFeature_ == "tdc" || advancedFeature_ == "edc") unit = "A";
            else if (advancedFeature_ == "tctl") unit = "°C";
            else if (advancedFeature_ == "scalar") unit = "×";
            else if (advancedFeature_ == "ppt" || advancedFeature_ == "stapm" ||
                     advancedFeature_ == "fast" || advancedFeature_ == "slow") unit = "W";
            row(summary, tr("Current value"), value(setting, unit));
            const auto bounds = reply.value("trial_bounds").toArray();
            if (qualified.toBool() && bounds.size() == 2)
                row(summary, tr("Trial range"), value(bounds[0], unit) + " – " + value(bounds[1], unit));
        }
    }

    void aodRanges(const QJsonObject &reply) {
        auto *summary = section(tr("ACPI AOD inventory"));
        field(summary, reply, "read_only", tr("Read-only"));
        field(summary, reply, "version", tr("AOD version"));
        field(summary, reply, "tables", tr("Readable tables"));
        field(summary, reply, "skipped", tr("Skipped parameters"));
        parameters(section(tr("Parameter ranges and current values")), reply.value("parameters"));
    }

    Kind kind_;
    QString advancedFeature_;
    bool pending_ = false;
    QJsonObject raw_;
    QLabel *status_;
    QTreeWidget *tree_;
    QPushButton *copy_;
};
