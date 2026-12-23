#include "memorydialog.h"
#include "prewrite.h"
#include "privileged.h"
#include "theme.h"
#include "userhelper.h"
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QFile>
#include <QFormLayout>
#include <QMessageBox>
#include <QSpinBox>
#include <QScrollArea>
#include <algorithm>
#include <functional>

MemoryDialog::MemoryDialog(const QString &helper, QWidget *parent) : QDialog(parent), helper_(helper) {
    setWindowTitle("Memory timings");
    setAttribute(Qt::WA_DeleteOnClose);
    resize(760, 760);
    auto *v = new QVBoxLayout(this);
    auto *intro = new QLabel("<b>SPD</b>: the JEDEC timings each module is rated for (stored on the module, never "
                             "changed by BIOS tuning). <b>Running</b>: what the memory controller actually uses now, read "
                             "from the AMD UMC through ryzen_smu. The timing table is read-only. Recovery writes a saved BIOS backup.");
    intro->setWordWrap(true);
    intro->setTextFormat(Qt::RichText);
    v->addWidget(intro);

    table_ = new QTableWidget;
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionMode(QAbstractItemView::NoSelection);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    v->addWidget(table_, 1);

    status_ = new QLabel;
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::RichText);
    v->addWidget(status_);

    auto *h = new QHBoxLayout;
    auto *reload = new QPushButton(tr("Reload"));
    auto *edit = new QPushButton(tr("Edit timings…"));
    edit->setToolTip("Change BIOS memory timings (Legion Pro 7 16AFR10H only). Applied on next boot.");
    connect(edit, &QPushButton::clicked, this, &MemoryDialog::openEditor);
    // Editor is mapped for one model only; hide it elsewhere (the helper refuses too).
    auto dmi = [](const char *n) {
        QFile f(QStringLiteral("/sys/class/dmi/id/") + QLatin1String(n));
        return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()).trimmed() : QString();
    };
    edit->setVisible((dmi("product_version") + ' ' + dmi("product_family")).contains(QLatin1String("16AFR10H"))
                     && (dmi("bios_version")==QLatin1String("SMCN19WW")
                         || dmi("bios_version")==QLatin1String("SMCN20WW")));  // keep in step with AOD_VERIFIED_BIOS
    auto *close = new QPushButton(tr("Close"));
    h->addWidget(reload);
    h->addWidget(edit);
    auto *recover = new QPushButton(tr("Recover timing backup…"));
    recover->setVisible(dmi("product_name").startsWith("83RU"));
    h->addWidget(recover);
    connect(recover,&QPushButton::clicked,this,[this,recover] {
        if (QMessageBox::warning(this,tr("Restore BIOS memory timings"),
            tr("Restore the most recent backup for this model and BIOS? This replaces the current memory settings on next boot. An unstable backup can prevent booting."),
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        recover->setEnabled(false);
        privileged::run(privileged::helperPath(privileged::FIRMWARE_HELPER),QJsonObject{{"op","aod_restore"}},this,
            [this,recover](const privileged::Result &r) {
                recover->setEnabled(true);
                if (!r.ok()) QMessageBox::warning(this,tr("Recovery failed"),r.message());
                else QMessageBox::information(this,tr("Recovery"),tr("Backup verified. Reboot to use the restored settings."));
            }, privileged::FIRMWARE_TIMEOUT_MS);
    });
    h->addStretch(1);
    h->addWidget(close);
    v->addLayout(h);
    connect(reload, &QPushButton::clicked, this, &MemoryDialog::load);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    load();
}

void MemoryDialog::load() {
    const auto revision = property("memoryReadRevision").toULongLong() + 1;
    setProperty("memoryReadRevision", revision);
    status_->setText(tr("Reading SPD and memory controller…"));
    privileged::run(helper_, QJsonObject{{"memory", "all"}}, this, [this, revision](const privileged::Result &r) {
        if (property("memoryReadRevision").toULongLong() != revision) return;
        if (!r.ok()) {
            status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::DANGER, r.message().toHtmlEscaped()));
            return;
        }
        const QJsonArray mods = r.json.value("modules").toArray();
        const QJsonObject umc = r.json.value("umc").toObject();
        const QJsonObject run = umc.value("timings").toObject();
        const bool haveRun = !run.isEmpty();
        const QJsonObject modes = umc.value("modes").toObject();

        // One row per timing. spd: how to show it from a module (empty = no SPD value);
        // live: key in the UMC timings (empty = not read from the controller).
        struct Row { QString label; std::function<QString(const QJsonObject &)> spd; QString live; bool clkCompare = false; };
        auto timing = [](const char *k) {
            return [k](const QJsonObject &m) {
                const QJsonObject t = m.value(k).toObject();
                if (t.isEmpty()) return QStringLiteral("—");
                return QStringLiteral("%1  (%2 ns)").arg(t.value("clk").toInt()).arg(t.value("ns").toDouble(), 0, 'f', 2);
            };
        };
        auto ns = [](const char *k) { return [k](const QJsonObject &m) { return m.value(k).isDouble() ? QStringLiteral("%1 ns").arg(m.value(k).toDouble()) : QStringLiteral("—"); }; };
        auto none = std::function<QString(const QJsonObject &)>();
        QList<Row> rows = {
            {"Part", [](const QJsonObject &m) { return m.value("part").toString(); }, {}},
            {"Module maker", [](const QJsonObject &m) {
                 const QString n = m.value("manufacturer").toString();
                 return n.isEmpty() ? "ID " + m.value("manufacturer_id").toString() : n; }, {}},
            {"DRAM maker", [](const QJsonObject &m) { const QString n = m.value("dram_manufacturer").toString(); return n.isEmpty() ? QStringLiteral("?") : n; }, {}},
            {"Type", [](const QJsonObject &m) {
                 if (m.value("type").toString() == "DDR4") return QStringLiteral("DDR4 ") + m.value("form").toString();
                 return QStringLiteral("DDR5 %1, %2 Gbit dies").arg(m.value("form").toString()).arg(m.value("die_density_gbit").toInt()); }, {}},
            {"Speed", [](const QJsonObject &m) {
                 return QStringLiteral("%1 MT/s").arg(m.value("speed_mts").toInt()); }, "__speed"},
            {"SPD base CRC", [](const QJsonObject &m) {return m.value("crc_valid").isBool() ?
                (m.value("crc_valid").toBool()?QStringLiteral("OK"):QStringLiteral("Mismatch")):QStringLiteral("—");},{}},
            {"DDR4 organization", [](const QJsonObject &m) {
                QStringList parts;
                for (const auto &key:{"capacity_mib","ranks","device_width","bus_width"})
                    if (m.value(key).isDouble()) parts<<QString::fromLatin1(key)+" "+QString::number(m.value(key).toInt());
                return parts.isEmpty()?QStringLiteral("—"):parts.join(" · ");
            },{}},
            {"DDR4 CAS", [](const QJsonObject &m) {
                QStringList vals;
                for (const auto &cl:m.value("cas_supported").toArray()) vals<<QString::number(cl.toInt());
                return vals.isEmpty()?QStringLiteral("—"):vals.join(", ");
            },{}},
            {"tRFC4", ns("tRFC4_ns"), {}},{"tCCD_L",timing("tCCDL"),{}},
            {"tCL", timing("tAA"), "tCL", true}, {"tRCD (rd)", timing("tRCD"), "tRCDRD", true},
            {"tRCD (wr)", none, "tRCDWR"}, {"tRP", timing("tRP"), "tRP", true},
            {"tRAS", timing("tRAS"), "tRAS", true}, {"tRC", timing("tRC"), "tRC", true},
            {"tWR", timing("tWR"), "tWR", true},
            {"tRFC1", ns("tRFC1_ns"), "tRFC1"}, {"tRFC2", ns("tRFC2_ns"), "tRFC2"}, {"tRFCsb", ns("tRFCsb_ns"), "__rfcsb"},
            {"tCWL", none, "tCWL"}, {"tRRD_S", timing("tRRDS"), "tRRDS"}, {"tRRD_L", timing("tRRDL"), "tRRDL"}, {"tFAW", timing("tFAW"), "tFAW"},
            {"tRTP", none, "tRTP"}, {"tWTR_S", timing("tWTRS"), "tWTRS"}, {"tWTR_L", timing("tWTRL"), "tWTRL"},
            {"tRdWr", none, "tRdWr"}, {"tWrRd", none, "tWrRd"},
            {"tRdRd SCL/SC/SD/DD", none, "__rdrd"}, {"tWrWr SCL/SC/SD/DD", none, "__wrwr"},
            {"tREFI", none, "__refi"}, {"tMOD / tMRD", none, "__mod"}, {"tMODPDA / tMRDPDA", none, "__pda"},
            {"tSTAG", none, "tSTAG"}, {"tPHY WRD/RDL/WRL", none, "__phy"},
            {tr("Command rate"), none, "__rate"}, {tr("Gear-down mode (GDM)"), none, "__gdm"},
            {tr("Power-down"), none, "__pd"}, {tr("Refresh mode"), none, "__refresh"},
            {"Profiles (CL / RCD / RP)", [](const QJsonObject &m) {
                QStringList list;
                for (const auto &v : m.value("profiles").toArray()) {
                    const auto p=v.toObject();
                    list << QStringLiteral("%1 #%2 · %3 MT/s · %4/%5/%6").arg(p.value("kind").toString())
                        .arg(p.value("index").toInt()).arg(p.value("speed_mts").toInt())
                        .arg(p.value("cl").toInt()).arg(p.value("rcd").toInt()).arg(p.value("rp").toInt());
                }
                return list.isEmpty() ? QStringLiteral("—") : list.join(QStringLiteral(" · "));
            }, {}},
            {"Profile timings (cycles)", [](const QJsonObject &m) {
                QStringList rows;
                for (auto v:m.value("profiles").toArray()) {
                    const auto profile=v.toObject();
                    QStringList details;
                    for (const auto &key:{"ras","rc","wr","rfc1","rfc2","rfc4","rfcsb","vdd_mv"})
                        if (profile.value(key).isDouble()) details<<QString::fromLatin1(key)+" "+QString::number(profile.value(key).toInt());
                    if (!details.isEmpty()) rows<<QStringLiteral("%1 #%2 · %3").arg(profile.value("kind").toString())
                        .arg(profile.value("index").toInt()).arg(details.join(" · "));
                }
                return rows.isEmpty()?QStringLiteral("—"):rows.join("\n");
            },{}},
            {"XMP header", [](const QJsonObject &m) {
                const auto x = m.value("xmp").toObject();
                return x.isEmpty() ? QStringLiteral("—") : QStringLiteral("%1 · flags 0x%2")
                    .arg(x.value("revision").toString()).arg(x.value("flags").toInt(),2,16,QLatin1Char('0')); }, {}},
            {"EXPO profile", [](const QJsonObject &m) { return m.value("expo").toBool() ? QStringLiteral("present") : QStringLiteral("none"); }, {}},
        };
        auto iv = [&](const char *k) { return QString::number(run.value(k).toInt()); };
        auto liveText = [&](const QString &key) -> QString {
            if (key.isEmpty() || !haveRun) return QString();
            if (key == "__speed") return QStringLiteral("%1 MT/s").arg(umc.value("speed_mts").toInt());
            if (key == "__rdrd") return iv("tRdRdScl") + " / " + iv("tRdRdSc") + " / " + iv("tRdRdSd") + " / " + iv("tRdRdDd");
            if (key == "__wrwr") return iv("tWrWrScl") + " / " + iv("tWrWrSc") + " / " + iv("tWrWrSd") + " / " + iv("tWrWrDd");
            if (key == "__rfcsb") return !modes.contains("tRFCsb") ? QString()
                : QStringLiteral("%1  (%2 ns)").arg(modes.value("tRFCsb").toInt()).arg(modes.value("tRFCsb_ns").toDouble(), 0, 'f', 0);
            if (key == "__refi") return !modes.contains("tREFI_ns") ? iv("tREFI")
                : QStringLiteral("%1  (%2 ns)").arg(iv("tREFI")).arg(modes.value("tREFI_ns").toDouble(), 0, 'f', 0);
            if (key == "__rate") return modes.value("command_rate").toString();
            if (key == "__gdm") return !modes.contains("gear_down") ? QString() : modes.value("gear_down").toBool() ? tr("On") : tr("Off");
            if (key == "__pd") return !modes.contains("power_down") ? QString() : modes.value("power_down") == "off" ? tr("Off") : tr("On");
            if (key == "__refresh") {
                const QString mode = modes.value("refresh_mode").toString();
                return mode == "mixed" ? tr("Mixed (all-bank and per-bank)") : mode == "per-bank" ? tr("Per-bank only") : mode;
            }
            if (key == "__mod") return iv("tMOD") + " / " + iv("tMRD");
            if (key == "__pda") return iv("tMODPDA") + " / " + iv("tMRDPDA");
            if (key == "__phy") return iv("tPHYWRD") + " / " + iv("tPHYRDL") + " / " + iv("tPHYWRL");
            if (key == "tRFC1" || key == "tRFC2")
                return QStringLiteral("%1  (%2 ns)").arg(run.value(key).toInt()).arg(run.value(key + "_ns").toDouble(), 0, 'f', 0);
            return QString::number(run.value(key).toInt());
        };
        // Drop rows with nothing to show in any column.
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Row &r) {
            return (!r.spd || mods.isEmpty()) && liveText(r.live).isEmpty(); }), rows.end());

        const int liveCol = mods.size();
        table_->clear();
        table_->setRowCount(rows.size());
        table_->setColumnCount(mods.size() + (haveRun ? 1 : 0));
        QStringList hdr;
        for (const auto &m : mods) hdr << "SPD " + m.toObject().value("slot").toString();
        if (haveRun) hdr << "Running";
        table_->setHorizontalHeaderLabels(hdr);
        QStringList vh;
        const QColor tightened(theme::ACCENT), dim(theme::MUTED);
        for (int i = 0; i < rows.size(); ++i) {
            vh << rows[i].label;
            for (int c = 0; c < mods.size(); ++c) {
                auto *it = new QTableWidgetItem(rows[i].spd ? rows[i].spd(mods[c].toObject()) : QStringLiteral("—"));
                if (!rows[i].spd) it->setForeground(dim);
                it->setToolTip(it->text());
                table_->setItem(i, c, it);
            }
            if (haveRun) {
                const QString lt = liveText(rows[i].live);
                auto *it = new QTableWidgetItem(lt.isEmpty() ? QStringLiteral("—") : lt);
                if (lt.isEmpty()) it->setForeground(dim);
                // Highlight timings the BIOS runs tighter than the module's JEDEC profile.
                if (rows[i].clkCompare && !mods.isEmpty() && !lt.isEmpty()) {
                    const char *spdKey = rows[i].label == "tCL" ? "tAA" : rows[i].label == "tRCD (rd)" ? "tRCD" : nullptr;
                    const QString k = spdKey ? QString::fromLatin1(spdKey) : rows[i].label;
                    const int spdClk = mods[0].toObject().value(k).toObject().value("clk").toInt();
                    if (spdClk > 0 && run.value(rows[i].live).toInt() < spdClk) {
                        it->setForeground(tightened);
                        it->setToolTip(tr("Tighter than the module's JEDEC %1").arg(spdClk));
                    }
                }
                table_->setItem(i, liveCol, it);
            }
        }
        table_->setVerticalHeaderLabels(vh);
        table_->resizeRowsToContents();

        QStringList notes;
        for (const auto &x : r.json.value("errors").toArray()) notes << x.toString();
        if (r.json.contains("spd_error")) notes << "SPD: " + r.json.value("spd_error").toString();
        if (r.json.contains("umc_error")) notes << "Running: " + r.json.value("umc_error").toString();
        if (haveRun && umc.value("channels_match").isBool() && !umc.value("channels_match").toBool())
            notes << "Channel 1 runs different timings from channel 0 (showing channel 0).";
        status_->setText(notes.isEmpty()
            ? QStringLiteral("<span style='color:%1'>%2 module(s) read%3. Orange = tighter than the module's JEDEC profile.</span>")
                  .arg(theme::OK).arg(mods.size()).arg(haveRun ? QStringLiteral(", live timings from the memory controller") : QString())
            : QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::WARN, notes.join("<br>").toHtmlEscaped().replace("&lt;br&gt;", "<br>")));
        QStringList electrical;
        for (const auto &x : r.json.value("electrical").toArray())
            electrical << QStringLiteral("%1 %2").arg(x.toObject().value("name").toString()).arg(x.toObject().value("value").toInt());
        const auto clocks=r.json.value("memory_clocks").toObject();
        userhelper::run({{"op", "mem_snapshot"}}, this, [this, revision, run, umc, clocks, electrical](const QJsonObject &reply) {
            if (property("memoryReadRevision").toULongLong() != revision) return;
            const auto bios = reply.value("available").isBool() ? reply : reply.value("result").toObject();
            QStringList report;
            if (!clocks.isEmpty()) {
                report<<tr("FCLK %1 · UCLK %2 · MCLK %3 MHz · DDR %4 MT/s")
                    .arg(clocks["fclk"].toDouble()).arg(clocks["uclk"].toDouble()).arg(clocks["mclk"].toDouble()).arg(clocks["ddr_mts"].toDouble());
                report<<tr("UCLK/MCLK %1 · FCLK/MCLK %2 · FCLK/UCLK %3 · PM %4")
                    .arg(clocks["uclk_mclk"].toDouble(),0,'f',3).arg(clocks["fclk_mclk"].toDouble(),0,'f',3)
                    .arg(clocks["fclk_uclk"].toDouble(),0,'f',3).arg(clocks["version"].toString());
            }
            if (umc.value("mclk_mhz").toInt() > 0)
                report << tr("MCLK %1 MHz (DDR %2 MT/s)").arg(umc.value("mclk_mhz").toInt()).arg(umc.value("speed_mts").toInt());
            if (!electrical.isEmpty())
                report << tr("BIOS voltages, termination and drive strength (AOD, raw firmware values; voltages in mV): %1")
                    .arg(electrical.join(QStringLiteral(" · ")));
            if (!bios.value("available").toBool() || run.isEmpty()) {
                report << tr("BIOS versus running timings unavailable.");
            } else {
                if (bios.value("pending").toBool())
                    report << tr("The stored BIOS settings are pending a reboot.");
                const int storedSpeed = bios.value("speed_mts").toInt();
                const int liveSpeed = umc.value("speed_mts").toInt();
                if (storedSpeed > 0 && liveSpeed > 0)
                    report << tr("DDR rate: BIOS %1 MT/s, running %2 MT/s").arg(storedSpeed).arg(liveSpeed);
                const auto manual = bios.value("manual").toObject();
                int compared = 0;
                for (auto it = manual.begin(); it != manual.end(); ++it) {
                    if (!run.value(it.key()).isDouble()) {
                        report << tr("%1 live readback unavailable").arg(it.key());
                        continue;
                    }
                    ++compared;
                    if (it.value() != run.value(it.key()))
                        report << tr("%1 BIOS %2, running %3").arg(it.key()).arg(it.value().toInt()).arg(run.value(it.key()).toInt());
                }
                report << tr("Compared %1 manual timing field(s) with the first memory channel.").arg(compared);
            }
            status_->setText(status_->text() + QStringLiteral("<br>") + report.join(QStringLiteral("\n")).toHtmlEscaped().replace(QLatin1Char(10), QStringLiteral("<br>")));
        });
    });
}

void MemoryDialog::openEditor() {
    privileged::run(helper_, QJsonObject{{"memory", "aod_get"}}, this, [this](const privileged::Result &r) {
        if (!r.ok()) {
            QMessageBox::information(this, "Edit timings", "Editing is not available here:\n\n" + r.message());
            return;
        }
        auto *dlg = new QDialog(this);
        dlg->setObjectName(QStringLiteral("editMemoryTimings"));
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowTitle("Edit memory timings");
        dlg->resize(460, 680);
        auto *v = new QVBoxLayout(dlg);
        auto *warn = new QLabel(tr("<span style='color:%1'><b>Warning — memory overclocking.</b></span> These values are written to the BIOS "
            "setup variable and applied on the <b>next boot</b>. Unstable timings can prevent the machine from booting, "
            "corrupt data, or damage hardware; this is not covered by warranty and you do it at your own risk.<br><br>"
            "If it does not boot: hold the power button 8–15 s to restore default overclocking settings. A backup of the "
            "variable is saved in /var/lib/centurion before every write.<br>"
            "<b>AMD Variable Protection must be disabled in the BIOS</b>, or the change is ignored.<br>"
            "Writing asks for the administrator password every time.").arg(theme::DANGER));
        warn->setWordWrap(true);
        warn->setTextFormat(Qt::RichText);
        v->addWidget(warn);
        if (r.json.value("protected").toBool()) {
            auto *pl = new QLabel(tr("<span style='color:%1'><b>AMD Variable Protection is ON</b> — the firmware "
                "will refuse the write. Disable it in the BIOS advanced menu first; it cannot be changed from the OS.</span>")
                .arg(theme::WARN));
            pl->setWordWrap(true);
            pl->setTextFormat(Qt::RichText);
            v->addWidget(pl);
        }
        if (r.json.value("pending").toBool()) {
            auto *pd = new QLabel(tr("<span style='color:%1'>A change written since the last boot is waiting for a "
                "reboot: the values below are the stored ones, not what is running.</span>").arg(theme::WARN));
            pd->setWordWrap(true);
            pd->setTextFormat(Qt::RichText);
            v->addWidget(pd);
        }
        auto *area = new QScrollArea;
        area->setWidgetResizable(true);
        auto *form = new QWidget;
        auto *fl = new QFormLayout(form);
        QList<QPair<QString, QSpinBox *>> spins;
        QHash<QString, int> orig;
        QHash<QString, int> safeMin;   // lowest value the modules' SPD / the running timings vouch for
        for (const auto &x : r.json.value("fields").toArray()) {
            const QJsonObject f = x.toObject();
            auto *sp = new QSpinBox;
            // A stored value outside the editable range stays visible: clamped, it would look like an edit and be written.
            const int stored = f.value("value").toInt();
            sp->setRange(qMin(f.value("min").toInt(), stored), qMax(f.value("max").toInt(), stored));
            sp->setValue(stored);
            if (f.value("name").toString() == "tCL") sp->setSingleStep(2);
            QStringList tip;
            if (!f.value("manual").toBool()) tip << "Currently Auto in BIOS; setting it makes it Manual.";
            if (const int sm = f.value("safe_min").toInt(0); sm > 0) {
                safeMin[f.value("name").toString()] = sm;
                tip << QStringLiteral("Safe minimum: %1 (from the modules' SPD at this speed, or the value running now). "
                                      "Lower values are possible but may not train; they ask for a separate confirmation.").arg(sm);
            }
            if (!tip.isEmpty()) sp->setToolTip(tip.join("\n"));
            fl->addRow(f.value("name").toString() + (f.value("manual").toBool() ? "" : "  (auto)"), sp);
            spins << qMakePair(f.value("name").toString(), sp);
            orig[f.value("name").toString()] = stored;
        }
        area->setWidget(form);
        v->addWidget(area, 1);
        auto *ack = new QCheckBox(tr("I understand the risks"));
        v->addWidget(ack);
        auto *h = new QHBoxLayout;
        auto *apply = new QPushButton(tr("Write to BIOS"));
        apply->setObjectName("btnDanger");
        apply->setEnabled(false);
        auto *cancel = new QPushButton(tr("Cancel"));
        // Undo of the last write: puts the backup taken before it back.
        if (const QString bk = r.json.value("backup").toString(); !bk.isEmpty()) {
            auto *restore = new QPushButton(tr("Restore previous…"));
            restore->setToolTip("Write back the variable as it was before the last change (" + bk + ").\n"
                                "The current state is backed up first. Takes effect on the next boot.");
            h->addWidget(restore);
            connect(restore, &QPushButton::clicked, dlg, [dlg, restore, bk] {
                if (QMessageBox::question(dlg, "Restore timings",
                        "Write back the BIOS timing variable saved in\n" + bk + "\n\nIt takes effect on the next boot.",
                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
                restore->setEnabled(false);
                privileged::run(privileged::helperPath(privileged::FIRMWARE_HELPER), QJsonObject{{"op", "aod_restore"}}, dlg,
                                [dlg, restore](const privileged::Result &w) {
                    if (w.ok()) {
                        QMessageBox::information(dlg, "Restore timings", w.json.value("changed").toBool()
                            ? QStringLiteral("Restored. Reboot to apply.")
                            : QStringLiteral("The variable already matches that backup — nothing changed."));
                        dlg->close();
                    } else {
                        QMessageBox::warning(dlg, "Restore timings", w.message());
                        restore->setEnabled(true);
                    }
                }, privileged::FIRMWARE_TIMEOUT_MS);
            });
        }
        h->addStretch(1);
        h->addWidget(apply);
        h->addWidget(cancel);
        v->addLayout(h);
        connect(ack, &QCheckBox::toggled, apply, &QPushButton::setEnabled);
        connect(cancel, &QPushButton::clicked, dlg, &QDialog::close);
        connect(apply, &QPushButton::clicked, dlg, [dlg, spins, orig, safeMin, apply] {
            QJsonObject vals;
            QStringList below;
            for (const auto &[n, sp] : spins) {
                if (sp->value() == orig.value(n)) continue;
                vals[n] = sp->value();
                if (const int sm = safeMin.value(n, 0); sm > 0 && sp->value() < sm)
                    below << QStringLiteral("%1: %2  (safe minimum %3)").arg(n).arg(sp->value()).arg(sm);
            }
            if (vals.isEmpty()) { dlg->close(); return; }
            QJsonObject req{{"op", "aod_set"}, {"values", vals}};
            if (!below.isEmpty()) {
                // Asked here, before the password: the helper refuses these values without the flag.
                if (QMessageBox::warning(dlg, "Below the safe minimum",
                        "These values are tighter than the installed memory modules declare in their SPD and than "
                        "what the machine runs now:\n\n" + below.join('\n') +
                        "\n\nMemory training can fail with them: the machine may not start at all on the next boot "
                        "(recovery: hold the power button 8–15 s to reset the overclocking settings).\n\nWrite them anyway?",
                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
                req["confirm_below_safe"] = true;
            }
            apply->setEnabled(false);
            // BIOS variable write: legion-firmware-helper asks for the password every time.
            prewrite::backupThen(QStringLiteral("memtiming"), dlg, [dlg, apply, req] {
                privileged::run(privileged::helperPath(privileged::FIRMWARE_HELPER), req, dlg,
                                [dlg, apply](const privileged::Result &w) {
                    if (w.ok()) {
                        QMessageBox::information(dlg, "Edit timings", w.json.value("changed").toBool()
                            ? "Written. Reboot to apply, then check the Running column.\n\nBackup: " + w.json.value("backup").toString()
                            : QStringLiteral("Nothing changed."));
                        dlg->close();
                    } else {
                        QMessageBox::warning(dlg, "Edit timings", w.message());
                        apply->setEnabled(true);
                    }
                }, privileged::FIRMWARE_TIMEOUT_MS);
            });
        });
        dlg->show();
    });
}
