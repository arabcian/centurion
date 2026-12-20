#include "deviceinfodialog.h"
#include "privileged.h"
#include "theme.h"
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

DeviceInfoDialog::DeviceInfoDialog(const QString &helper, QWidget *parent) : QDialog(parent), helper_(helper) {
    setWindowTitle(tr("Device Information"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(700, 620);
    auto *v = new QVBoxLayout(this);
    auto *intro = new QLabel(tr("What this machine's firmware reports about itself. Centurion offers an optional "
                             "feature only where the firmware lists it here. Nothing on this page changes a setting."));
    intro->setWordWrap(true);
    v->addWidget(intro);

    text_ = new QPlainTextEdit;
    text_->setReadOnly(true);
    text_->setLineWrapMode(QPlainTextEdit::NoWrap);
    text_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    v->addWidget(text_, 1);

    status_ = new QLabel;
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::RichText);
    v->addWidget(status_);

    auto *h = new QHBoxLayout;
    auto *reload = new QPushButton(tr("Reload"));
    auto *copy = new QPushButton(tr("Copy report"));
    copy->setToolTip(tr("Copy the text — e.g. to attach to a bug report for a model other than the developer's."));
    auto *close = new QPushButton(tr("Close"));
    h->addWidget(reload);
    h->addWidget(copy);
    h->addStretch(1);
    h->addWidget(close);
    v->addLayout(h);
    connect(reload, &QPushButton::clicked, this, &DeviceInfoDialog::load);
    connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(text_->toPlainText()); });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    load();
}

void DeviceInfoDialog::load() {
    status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::MUTED, tr("Reading…").toHtmlEscaped()));
    const quint64 generation = ++generation_;
    privileged::run(helper_, QJsonObject{{"machine", "report"}}, this, [this, generation](const privileged::Result &r) {
        if (generation != generation_) return;
        if (!r.ok()) {
            status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::DANGER, r.message().toHtmlEscaped()));
            return;
        }
        const QJsonObject &j = r.json;
        QStringList out;
        auto line = [&out](const QString &k, const QString &val) { if (!val.isEmpty()) out << QStringLiteral("%1 %2").arg(k + ':', -22).arg(val); };
        auto strList = [](const QJsonValue &a) { QStringList l; for (const QJsonValue &x : a.toArray()) l << x.toString(); return l; };
        auto num = [&j](const char *k) { return j.value(QLatin1String(k)).isDouble() ? QString::number(j.value(QLatin1String(k)).toInt()) : QString(); };
        line("Model", j.value("model").toString());
        line("Machine type", j.value("machine_type").toString());
        line("Series", j.value("series").toString());
        line("Generation", j.value("generation").toInt() > 0 ? QString::number(j.value("generation").toInt()) : QStringLiteral("unknown"));
        line("BIOS", j.value("bios").toString());
        line("acpi_call", j.value("acpi_call").toBool() ? QStringLiteral("loaded") : QStringLiteral("not loaded (firmware queries unavailable)"));
        line("Lenovo WMI", strList(j.value("wmi")).join(QStringLiteral(", ")));
        line("VPC2004", j.value("vpc2004").toString());
        line("SmartFan version", num("smartfan_version"));
        line("Legion Zone version", num("legion_zone_version"));
        line("Thermal mode (raw)", num("thermal_mode"));
        line("GameZone version", num("gamezone_version"));
        line("HW info version", num("hwinfo_version"));
        line("Product info (raw)", num("product_info"));
        line("Keyboard features", j.value("keyboard_features").toString());
        const auto pair = [&](const char *k, const char *unit) {
            const QJsonArray a = j.value(QLatin1String(k)).toArray();
            if (a.size() != 2) return QString();
            const int hi = a.at(0).toInt(), lo = a.at(1).toInt();
            return (hi == lo ? QString::number(lo) : QStringLiteral("%1 / %2").arg(lo).arg(hi)) + QLatin1String(unit);
        };
        line("CPU frequency (firmware)", pair("cpu_frequency", " MHz"));
        line("Memory OC info (raw)", pair("memory_oc_info", ""));
        line("dGPU hardware id", j.value("dgpu_hwid").toString());
        line("Fan cooling", j.value("fan_cooling_support").isDouble()
                                ? (j.value("fan_cooling_support").toInt() ? QStringLiteral("supported") : QStringLiteral("not supported")) : QString());
        line("Y-log changed", num("y_log_changed"));
        line("Power modes", strList(j.value("power_modes")).join(QStringLiteral(", ")));
        if (j.value("oc_restored").isBool())  // NVS OCRT
            line("BIOS OC restored", j.value("oc_restored").toBool()
                                         ? QStringLiteral("yes — the BIOS put its OC defaults back after a boot that did not complete")
                                         : QStringLiteral("no"));
        if (const QJsonObject ad = j.value("power_adapter").toObject(); ad.value("class").isDouble()) {
            // EC0.ACTY: only class 1 passes GameZone IsACFitForOC; SEPL lowers the limits on 2 and 3.
            static const char *const names[] = {"none", "SPAC — the only class the firmware treats as fit for OC",
                                                "SLAC — firmware may lower the power limits", "TSAC — firmware lowers the power limits"};
            const int c = ad.value("class").toInt();
            QString s = QStringLiteral("%1 (%2)").arg(c).arg(c >= 0 && c < 4 ? QLatin1String(names[c]) : QLatin1String("unknown"));
            if (ad.value("apts").isDouble()) s += QStringLiteral(", APTS %1").arg(ad.value("apts").toInt());
            if (ad.value("pdtt").isDouble()) s += QStringLiteral(", PDTT %1").arg(ad.value("pdtt").toInt());
            line("Power adapter class", s);
        }
        QStringList fans;
        for (const QJsonValue &fv : j.value("fan_limits").toArray()) {
            const QJsonObject f = fv.toObject();
            const QString name = f.value("name").isString() ? f.value("name").toString() : QStringLiteral("id %1").arg(f.value("id").toInt());
            fans << QStringLiteral("%1 %2–%3 RPM").arg(name).arg(f.value("min_rpm").toInt()).arg(f.value("max_rpm").toInt());
        }
        line("Fan limits (firmware)", fans.join(QStringLiteral(", ")));
        line("Note", j.value("note").toString());
        line("Lighting", j.value("lighting_note").toString());
        if (const QJsonObject bc = j.value("battery_counters").toObject(); !bc.isEmpty()) {
            // LENOVO_OTHER_METHOD 0x13, id 0x08010002: EC fields under their DSDT names.
            out << QString() << QStringLiteral("Battery counters (EC, raw — Lenovo does not document their units)");
            QStringList row;
            for (const char *k : {"TTCG", "TTRT", "HVTM", "HTTM", "HIHV", "NTCG", "BTSB", "LSSP", "BBA1", "BBB1", "BBC1",
                                  "BBD1", "BBE1", "BBF1", "BBG1", "BBH1", "BB61", "BB62", "BB63", "BB64"}) {
                if (!bc.value(QLatin1String(k)).isDouble()) continue;
                row << QStringLiteral("%1 %2").arg(QLatin1String(k)).arg(qint64(bc.value(QLatin1String(k)).toDouble()), -10);
                if (row.size() == 4) { out << QStringLiteral("  ") + row.join(QStringLiteral("  ")).trimmed(); row.clear(); }
            }
            if (!row.isEmpty()) out << QStringLiteral("  ") + row.join(QStringLiteral("  ")).trimmed();
        }
        const QJsonArray caps = j.value("capabilities").toArray();
        out << QString();
        if (caps.isEmpty()) {
            out << QStringLiteral("Capability list: not available on this firmware (features that depend on it are not offered).");
        } else {
            out << QStringLiteral("Capability list (%1 entries)").arg(caps.size());
            out << QStringLiteral("  %1 %2 %3 %4").arg(QStringLiteral("ID"), -11).arg(QStringLiteral("flags"), -6).arg(QStringLiteral("default"), -8).arg(QStringLiteral("name"));
            for (const QJsonValue &cv : caps) {
                const QJsonObject c = cv.toObject();
                const QString flags = QStringLiteral("%1%2%3").arg(c.value("valid").toBool() ? 'v' : '-')
                    .arg(c.value("get").toBool() ? 'r' : '-').arg(c.value("set").toBool() ? 'w' : '-');
                out << QStringLiteral("  %1 %2 %3 %4").arg(c.value("id").toString(), -11).arg(flags, -6)
                           .arg(QString::number(qint64(c.value("default").toDouble())), -8).arg(c.value("name").toString());
            }
            out << QString() << QStringLiteral("flags: v = valid on this machine, r = readable, w = writable");
        }
        text_->setPlainText(out.join('\n'));
        status_->clear();
    });
}
