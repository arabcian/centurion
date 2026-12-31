// The report of an Autotune run: what it proposes and why, what else it weighed, and saving it as a preset.
#include "autotunereport.h"
#include "calibrationmath.h"
#include "insights.h"
#include "mutedlabel.h"
#include "optimizetab.h"
#include "theme.h"
#include "tuningviewstate.h"
#include "unlock.h"
#include "workloadnote.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

// Below this stability score a decision counts as risky (application_advice in autotune.rs).
static constexpr double RISK_FLAG = -0.05;

// The first tab: the machine, how the result came about, the advice and what was observed.
void OptimizeTab::reportSummary(QVBoxLayout *v, const QJsonObject &d, bool exploreOnly) const {
    if (exploreOnly && !studio_) {  // the Experimental page keeps the proposal and decides beside its list
        auto *notice = new QLabel(d.contains(QStringLiteral("context_changed"))
            ? tr("Autotune finished, but the power profile changed during the request. "
                          "The result is read-only; run Autotune again before applying.")
            : tr("Explore is a read-only report. Values below come from this result, not the editable optimization table. Use these weights to run a new Autotune before saving or applying."));
        notice->setWordWrap(true);
        v->addWidget(notice);
    }
    auto *head = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Machine</b>&nbsp; %1").arg(d.value("profile_summary").toString().toHtmlEscaped()));
    head->setWordWrap(true);
    head->setTextFormat(Qt::RichText);
    head->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(head);
    const auto masked = d.value(QStringLiteral("calibration_evidence")).toObject()
        .value(QStringLiteral("masked_battery_power_rows")).toInteger();
    if (masked > 0) {
        auto *note = new QLabel(tr("%1 old battery power measurements were excluded. Run the Idle phase again on battery to refresh the power objective.").arg(masked));
        note->setWordWrap(true);
        v->addWidget(note);
    }
    const QJsonObject timings = d.value(QStringLiteral("timings_ms")).toObject();
    if (!timings.isEmpty()) {
        const QString mode = d.value(QStringLiteral("explore_mode")).toString(QStringLiteral("fast"));
        auto *perf = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>%1</b> · Inputs %2 ms · Model %3 ms · Decision %4 ms · Total %5 ms")
            .arg(mode.toHtmlEscaped())
            .arg(timings.value("inputs").toInteger())
            .arg(timings.value("model").toInteger())
            .arg(timings.value("decision").toInteger())
            .arg(timings.value("total").toInteger()));
        perf->setTextFormat(Qt::RichText);
        perf->setWordWrap(true);
        v->addWidget(perf);
    }
    if (d.value(QStringLiteral("explore_available")).toBool()) {
        auto *hint = new QLabel(studio_ ? tr("Fast result: other balances and close calls were skipped. “Explore…” beside the proposal works them out.")
            : QCoreApplication::translate("OptimizeTab", "Fast result: trade-offs and weight sensitivity were skipped. Use Explore after closing this report to calculate comparisons on demand."));
        hint->setWordWrap(true);
        v->addWidget(hint);
    }
    if (const QJsonObject a = d.value(QStringLiteral("application_advice")).toObject(); !a.isEmpty()) {
        // Proposed, different from the boot value, different from the live value and added by the editor are
        // four numbers: one count of "settings" read as if all of them were changes.
        const auto n = [&a](const char *k) { return a.value(QLatin1String(k)).toInt(); };
        QStringList lines{tr("Suggested next step: %1").arg(QCoreApplication::translate("OptimizeTab", a.value(QStringLiteral("text")).toString().toUtf8().constData()))};
        if (a.contains(QStringLiteral("differs_from_boot"))) {
            int unknownBoot = 0, unknownLive = 0;
            for (const auto &x : d.value(QStringLiteral("decisions")).toArray()) {
                unknownBoot += x.toObject().value(QStringLiteral("differs_from_boot")).isNull();
                unknownLive += x.toObject().value(QStringLiteral("differs_from_live")).isNull();
            }
            lines << tr("Proposed: %1 · differ from the boot value: %2 (unknown: %3) · differ from the live value: %4 (unknown: %5)")
                         .arg(n("settings")).arg(n("differs_from_boot")).arg(unknownBoot).arg(n("differs_from_live")).arg(unknownLive);
            if (!exploreOnly) {
                int filled = 0;
                const QJsonObject values = d.value("preset").toObject().value("values").toObject();
                for (const auto &k : collectValues().keys()) filled += !values.contains(k);
                if (filled) lines << tr("The editor also checked %1 setting(s) Autotune did not propose, at their boot or live value.").arg(filled);
            }
            lines << tr("Effects: %1 uncertain · %2 measured, too small to see · %3 measured, not decided yet · %4 never measured")
                         .arg(n("uncertain_effects")).arg(n("no_effect_seen")).arg(n("effect_unknown")).arg(n("not_modelled"));
        }
        auto *label = new QLabel(lines.join(QLatin1Char('\n')));
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(label);
    }
    if (const QString ev = d.value(QStringLiteral("evidence_summary")).toString(); !ev.isEmpty()) {
        auto *evl = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Observed</b>&nbsp; %1").arg(ev.toHtmlEscaped()));
        evl->setWordWrap(true);
        evl->setTextFormat(Qt::RichText);
        evl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(evl);
    }
}

void OptimizeTab::reportWeightsUsed(QVBoxLayout *v, const QJsonObject &d) {
    QStringList w;
    const QJsonObject wo = d.value(QStringLiteral("weights")).toObject();
    for (const char *k : calibrationmath::WEIGHT_KEYS) w << QStringLiteral("%1 %2").arg(autotunereport::objectiveName(QLatin1String(k))).arg(wo.value(k).toDouble(), 0, 'f', 2);
    QStringList extra;
    for (const auto &c : d.value(QStringLiteral("constraints")).toArray()) extra << tr("constraint: %1").arg(c.toString());
    for (const auto &i : d.value(QStringLiteral("live_issues")).toArray()) {
        const QJsonObject o = i.toObject();
        extra << tr("live %1: %2").arg(o.value("key").toString(), o.value("message").toString());
    }
    auto *wl = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Weights</b>&nbsp; %1%2").arg(w.join(QStringLiteral(" · ")).toHtmlEscaped(),
        extra.isEmpty() ? QString() : QStringLiteral("<br>") + extra.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"))));
    wl->setWordWrap(true);
    wl->setTextFormat(Qt::RichText);
    wl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(wl);
    if (const auto margins = d.value("margins").toObject(); !margins.isEmpty()) {
        auto *thresholds = muted(tr("Win thresholds: Autotune %1 · Calibration %2")
            .arg(margins.value("estimate").toDouble(), 0, 'f', 3).arg(margins.value("measured").toDouble(), 0, 'f', 3));
        v->addWidget(thresholds);
    }
    // Context, joint-model and evidence messages (older reports mixed them into "constraints").
    if (const QJsonArray notes = d.value(QStringLiteral("notes")).toArray(); !notes.isEmpty()) {
        QStringList nl;
        for (const auto &n : notes) nl << n.toString().toHtmlEscaped();
        auto *btn = new QToolButton;
        btn->setText(tr("Notes / Evidence (%1)").arg(notes.size()));
        btn->setCheckable(true);
        btn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        btn->setArrowType(Qt::RightArrow);
        auto *body = new QLabel(nl.join(QStringLiteral("<br>")));
        body->setWordWrap(true);
        body->setTextFormat(Qt::RichText);
        body->setTextInteractionFlags(Qt::TextSelectableByMouse);
        body->hide();
        connect(btn, &QToolButton::toggled, body, [btn, body](bool on) { body->setVisible(on); btn->setArrowType(on ? Qt::DownArrow : Qt::RightArrow); });
        v->addWidget(btn);
        v->addWidget(body);
    }
}

// What stands behind one decision: every candidate's score, and what the user's current weights would choose.
QString OptimizeTab::reportTip(const QJsonArray &traceArr, const QString &reason, const QJsonObject &reportWeights, const QJsonObject &nowWeights) {
    const QString trace = autotunereport::scoreTrace(traceArr);
    QString tip = trace.isEmpty() ? reason : tr("Scores (value → U): %1").arg(trace);
    // One row per candidate: what it does to latency, throughput and power (before weighting).
    for (const auto &cv : traceArr) {
        const QJsonObject co = cv.toObject();
        if (const QString t = autotunereport::tradeoff(co); !t.isEmpty()) {
            const QJsonValue v = co.value(QStringLiteral("value"));
            tip += QStringLiteral("\n  %1: %2").arg(v.isString() ? v.toString() : QString::number(v.toDouble(), 'g', 12), t);
        }
    }
    if (nowWeights != reportWeights) {
        const int w = autotunereport::winnerUnder(traceArr, nowWeights);
        const QString by = autotunereport::decidingObjective(traceArr, reportWeights, nowWeights);
        if (w >= 0 && !by.isEmpty()) {
            const QJsonValue v = traceArr.at(w).toObject().value(QStringLiteral("value"));
            tip += QLatin1Char('\n') + tr("With your current weights: %1 would probably win (decided by the %2 weight). Approximate: this setting alone, without the joint search.")
                       .arg(v.isString() ? v.toString() : QString::number(v.toDouble(), 'g', 12), autotunereport::objectiveName(by));
        }
    }
    return tip;
}

// Risk, support, readback and undo of one recommendation, for the details under the table.
QStringList OptimizeTab::reportFacts(const Row &r, const QJsonObject &decision, double penalty, bool known, bool changes) const {
    const QJsonValue boot = decision.value(QStringLiteral("differs_from_boot"));
    QStringList risk, support{r.available ? tr("Available") : tr("Not present on this kernel/hardware")};
    if (r.risky()) risk << tr("May adversely affect stability, temperature or idle power consumption.");
    if (penalty < RISK_FLAG) risk << tr("Stability penalty in this report: %1").arg(penalty, 0, 'f', 2);
    if (!r.conflict.isEmpty()) risk << r.conflict;
    if (!r.shadowedBy.isEmpty()) support << tr("Covered by %1").arg(r.shadowedBy);
    const QString undo = !r.available ? tr("Nothing is written.")
        : state_.value(QStringLiteral("keys")).toArray().contains(r.key) ? tr("Restore originals returns the value saved before Centurion first changed it.")
        : !known ? tr("The helper reads and saves the value first; a value it cannot read is not overwritten.")
        : !changes ? tr("Already the live value.")
        : tr("Restore originals returns the value held just before Apply (now %1).").arg(r.current);
    return QStringList{tr("Risk: %1").arg(risk.isEmpty() ? tr("not flagged") : risk.join(QLatin1Char(' '))),
                       tr("Support: %1").arg(support.join(QStringLiteral(" · "))),
                       tr("Live value: %1 (%2)").arg(r.current.isEmpty() ? tr("Unknown") : r.current, readbackQuality(r)),
                       tr("Against the boot value: %1").arg(!boot.isBool() ? tr("Unknown") : boot.toBool() ? tr("differs") : tr("the same")),
                       tr("Undo: %1").arg(undo)};
}

// Leaves only the rows selected in the report checked in the draft.
void OptimizeTab::keepOnlySelected(QDialog &dlg, QTableWidget *table, const QJsonObject &values, const QJsonObject &initialSelection) {
    QSet<QString> keys;
    for (const auto &index : table->selectionModel()->selectedRows()) {
        const QString key = table->item(index.row(), 0)->data(Qt::UserRole + 1).toString();
        if (!values.contains(key) || !initialSelection.contains(key) || table->isRowHidden(index.row())) {
            QMessageBox::warning(&dlg, tr("Recommendation selection"), tr("Select only available setting recommendations, not launch or unavailable rows.")); return;
        }
        keys.insert(key);
    }
    if (keys.isEmpty()) return;
    if (busy_ || autoRunning_ || initialSelection != collectValues()) {
        QMessageBox::warning(&dlg, tr("Recommendation selection"), tr("The draft changed during review. Reopen the report before selecting recommendations.")); return;
    }
    for (const auto &key : keys) {
        const Row *r = row(key);
        if (!r || !r->available || !r->include || !r->shadowedBy.isEmpty() || !validFor(*r, editorValue(*r)) || wouldShadow(key, editorValue(*r), keys)) {
            QMessageBox::warning(&dlg, tr("Recommendation selection"), tr("A selected setting is no longer available or overlaps another selected setting.")); return;
        }
    }
    // Only selection changes. Keep the existing Apply checked and autotune verification path.
    for (Row &r : rows_) if (r.include) { const QSignalBlocker blocker(r.include); r.include->setChecked(keys.contains(r.key)); }
    applyShadows(); for (Row &r : rows_) markRow(r);
    showStatus(tr("Selected recommendations staged; no settings applied.")); dlg.reject();
}

// The second tab: a row for every proposed value. Returns how many differ from now or could not be read.
int OptimizeTab::reportRecommendations(QDialog &dlg, QVBoxLayout *v, const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly) {
    const QJsonObject preset = d.value("preset").toObject();
    const QJsonObject values = preset.value("values").toObject();
    const QJsonObject why = d.value("rationale").toObject();
    const QString goal = d.value("goal").toString();
    // Source / confidence columns only when the report carries "decisions" (older helpers: old layout).
    const QHash<QString, QJsonObject> dec = autotunereport::decisionsByKey(d);
    const QJsonObject scores = d.value(QStringLiteral("scores")).toObject();
    const bool rich = !dec.isEmpty();
    const QHash<QString, QString> since = autotunereport::changedSinceLast(d);
    auto *evidence = new QPushButton(tr("Calibration Confidence Explorer…"));
    evidence->setToolTip(tr("Inspect sample coverage, uncertainty and which knob needs more evidence; read-only."));
    connect(evidence, &QPushButton::clicked, &dlg, [this, d] { insights::show(this, tr("Calibration Confidence"), insights::confidence(d)); });
    v->addWidget(evidence);
    auto *onlyChanges = new QCheckBox(QCoreApplication::translate("OptimizeTab", "Only changes"));
    auto *filters = new QHBoxLayout;
    filters->addWidget(onlyChanges);
    auto *search = new QLineEdit;
    search->setPlaceholderText(tr("Search settings, sources and rationale…"));
    filters->addWidget(search, 1);
    v->addLayout(filters);
    auto *table = new QTableWidget(0, rich ? 6 : 4);
    if (rich) table->setHorizontalHeaderLabels({tr("Group"), tr("Setting"), tr("Value"), tr("Source"), tr("Confidence"), tr("Why (for this machine)")});
    else table->setHorizontalHeaderLabels({tr("Group"), tr("Setting"), tr("Value"), tr("Why (for this machine)")});
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(exploreOnly ? QAbstractItemView::SingleSelection : QAbstractItemView::ExtendedSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setWordWrap(true);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    for (int c = 3; c < table->columnCount() - 1; ++c) table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(table->columnCount() - 1, QHeaderView::Stretch);
    // What-if: the user's current weights for this goal against the weights this report was computed with.
    // The scores were made with `weights_used`: `weights` plus the CPU-GPU budget credit on power.
    const QJsonObject adapted = d.value(QStringLiteral("weights")).toObject();
    const QJsonObject reportWeights = d.contains(QStringLiteral("weights_used")) ? d.value(QStringLiteral("weights_used")).toObject() : adapted;
    QJsonObject nowWeights = reportWeights;
    if (const QJsonObject w = autotuneWeights(goal); !w.isEmpty()) for (auto it = w.begin(); it != w.end(); ++it) nowWeights[it.key()] = it.value();
    if (const double credit = reportWeights.value("power").toDouble() - adapted.value("power").toDouble(); credit > 0 && autotuneWeights(goal).contains("power"))
        nowWeights["power"] = std::min(3.0, nowWeights.value("power").toDouble() + credit);
    auto add = [table, rich, &dec, &scores, reportWeights, nowWeights](const QString &key, const QString &g, const QString &name, const QString &val, const QString &reason, bool changes, const QStringList &facts = {}) {
        const int r = table->rowCount();
        table->insertRow(r);
        auto *a = new QTableWidgetItem(g), *b = new QTableWidgetItem(name), *c = new QTableWidgetItem(val), *e = new QTableWidgetItem(reason);
        if (changes) { QFont f = c->font(); f.setBold(true); c->setFont(f); }
        else c->setToolTip(QCoreApplication::translate("OptimizeTab", "Already the live value."));
        for (auto *it : {a, b, c, e}) it->setToolTip(reason);
        a->setData(Qt::UserRole, changes);
        a->setData(Qt::UserRole + 1, key);
        a->setData(Qt::UserRole + 2, facts);
        table->setItem(r, 0, a); table->setItem(r, 1, b); table->setItem(r, 2, c);
        if (!rich) { table->setItem(r, 3, e); return; }
        const QJsonObject o = dec.value(key);
        auto *s = new QTableWidgetItem(autotunereport::badge(o.value(QStringLiteral("source")).toString()));
        auto *k = new QTableWidgetItem(autotunereport::confidence(o));
        const QJsonArray traceArr = scores.value(key).toArray();
        const bool traced = !autotunereport::scoreTrace(traceArr).isEmpty();
        const QString tip = reportTip(traceArr, reason, reportWeights, nowWeights);
        for (auto *it : {s, k}) { it->setToolTip(tip); it->setData(Qt::UserRole, traced); }
        table->setItem(r, 3, s); table->setItem(r, 4, k); table->setItem(r, 5, e);
    };
    int changing = 0;
    for (const char *gname : GROUPS) {
        for (const Row &r : rows_) {
            if (r.group != QLatin1String(gname) || !values.contains(r.key) || notLoaded.contains(r.key)) continue;
            const QString proposed = tuningview::valueText(values.value(r.key));
            const QString shown = exploreOnly ? proposed : (r.combo ? r.combo->currentText() : editorValue(r));
            const bool known = r.available && !r.cached && !readbackStale_ && !r.current.isEmpty();
            const bool ch = !known || (exploreOnly ? proposed != r.current : differs(r));
            changing += ch;
            const QString was = since.value(r.key);
            const double penalty = dec.value(r.key).value(QStringLiteral("risk")).toDouble();
            const bool flagged = r.risky() || !r.conflict.isEmpty() || penalty < RISK_FLAG;
            add(r.key, r.group, (flagged ? QStringLiteral("⚠ ") : QString()) + r.label, shown + (!known ? QStringLiteral(" (%1)").arg(readbackQuality(r)) : ch ? QString() : QStringLiteral("  (=)")) + (was.isEmpty() ? QString() : QStringLiteral("  ↻")),
                was.isEmpty() ? why.value(r.key).toString() : tr("Changed since the last autotune: %1. %2").arg(was, why.value(r.key).toString()), ch, reportFacts(r, dec.value(r.key), penalty, known, ch));
        }
    }
    const QJsonObject run = preset.value("run").toObject();
    if (why.contains("run"))
        add(QStringLiteral("run"), tr("Launch"), tr("Game launch boost"),
            QStringLiteral("nice %1 · %2%3").arg(run.value("nice").toInt()).arg(run.value("affinity").toString(),
                run.value("timerslack_ns").toInt(0) > 0 ? tr(" · precise timers") : QString())
                + (run.value("slice_us").toInt(0) > 0 ? tr(" · slice %1 µs").arg(run.value("slice_us").toInt()) : QString()), why.value("run").toString(), true);
    table->resizeRowsToContents();
    // Again with the width the last column has on screen: the text in it wraps.
    QTimer::singleShot(0, table, &QTableWidget::resizeRowsToContents);
    onlyChanges->setText(tr("Changes or unverified"));
    auto *count = new QLabel;
    filters->addWidget(count);
    const auto filter = [table, search, onlyChanges, count] {
        int visible = 0;
        for (int r = 0; r < table->rowCount(); ++r) {
            const QString q = search->text().trimmed();
            bool match = q.isEmpty();
            for (int c = 0; c < table->columnCount(); ++c) {
                auto *item = table->item(r, c);
                if (item) match |= item->text().contains(q, Qt::CaseInsensitive) || item->toolTip().contains(q, Qt::CaseInsensitive);
            }
            const bool show = match && (!onlyChanges->isChecked() || table->item(r, 0)->data(Qt::UserRole).toBool());
            table->setRowHidden(r, !show);
            visible += show;
        }
        count->setText(tr("%1 / %2").arg(visible).arg(table->rowCount()));
    };
    connect(onlyChanges, &QCheckBox::toggled, table, filter);
    connect(search, &QLineEdit::textChanged, table, filter);
    filter();
    auto *split = new QSplitter(Qt::Vertical);
    split->addWidget(table);
    auto *detail = new QPlainTextEdit;
    detail->setReadOnly(true);
    detail->setPlaceholderText(tr("Select a recommendation to inspect its rationale and candidate scores."));
    detail->setAccessibleName(tr("Recommendation details"));
    split->addWidget(detail);
    split->setStretchFactor(0, 4); split->setStretchFactor(1, 1);
    connect(table, &QTableWidget::currentCellChanged, detail, [table, detail](int r, int, int, int) {
        QStringList lines;
        if (r >= 0) lines << table->item(r, 0)->data(Qt::UserRole + 2).toStringList();
        if (r >= 0) for (int c = 0; c < table->columnCount(); ++c) {
            const auto *item = table->item(r, c);
            if (!item) continue;
            lines << table->horizontalHeaderItem(c)->text() + QStringLiteral(": ") + item->text();
            if (c >= 3 && item->data(Qt::UserRole).toBool()) lines << item->toolTip();
        }
        detail->setPlainText(lines.join(QStringLiteral("\n")));
    });
    v->addWidget(split, 1);
    if (!exploreOnly) {
        const auto initialSelection = collectValues();
        auto *stage = new QPushButton(tr("Keep only selected recommendations checked"));
        stage->setToolTip(tr("Select rows with Ctrl or Shift. Only the selected setting rows remain checked in the draft; nothing is applied. Launch configuration is unchanged."));
        v->addWidget(stage);
        connect(stage, &QPushButton::clicked, &dlg, [this, &dlg, table, values, initialSelection] {
            keepOnlySelected(dlg, table, values, initialSelection);
        });
    }
    return changing;
}

// The third tab: predicted effect, other trade-offs on the same data, and close calls. `rerun` is set when one of them is taken.
void OptimizeTab::reportPredictions(QDialog &dlg, QVBoxLayout *v, const QJsonObject &d, bool &rerun) const {
    const QString goal = d.value("goal").toString();
    auto *predictionNote = new QLabel(tr("Model estimates and uncertainty are not measured benchmark gains. Missing predictions mean unavailable evidence, not zero effect."));
    predictionNote->setWordWrap(true);
    v->addWidget(predictionNote);

    // What the calibrated part is predicted to do, other trade-offs on the same data, and the
    // decisions a small change of the weights would flip.
    const auto objectives = [](const QJsonObject &o) {
        QStringList p;
        for (const char *k : {"latency", "throughput", "power", "memory"}) {
            const QJsonArray a = o.value(QLatin1String(k)).toArray();
            if (a.size() == 2 && a[0].isDouble() && a[1].isDouble() && std::isfinite(a[0].toDouble()) && std::isfinite(a[1].toDouble()) && a[1].toDouble() >= 0) p << QStringLiteral("%1 %2 % ± %3").arg(autotunereport::objectiveName(QLatin1String(k))).arg(a[0].toDouble() * 100.0, 0, 'f', 1).arg(a[1].toDouble() * 100.0, 0, 'f', 1);
        }
        return p.join(QStringLiteral(" · "));
    };
    if (const QJsonObject pr = d.value(QStringLiteral("predicted")).toObject(); !pr.isEmpty()) {
        auto *l = new QLabel(QCoreApplication::translate("OptimizeTab", "<b>Predicted</b>&nbsp; (calibrated settings, against the boot state) %1").arg(objectives(pr).toHtmlEscaped()));
        l->setTextFormat(Qt::RichText);
        l->setWordWrap(true);
        v->addWidget(l);
    }
    if (d.value(QStringLiteral("explore_truncated")).toBool()) {
        auto *l = new QLabel(QCoreApplication::translate("OptimizeTab", "Trade-offs / sensitivity cut short (time budget): the list below is partial."));
        l->setWordWrap(true);
        v->addWidget(l);
    }
    const QJsonArray alts = d.value(QStringLiteral("alternatives")).toArray();
    if (!alts.isEmpty()) {
        auto *ab = new QGroupBox(QCoreApplication::translate("OptimizeTab", "Other trade-offs on the same measurements"));
        auto *al = new QVBoxLayout(ab);
        al->setSpacing(4);
        for (const auto &x : alts) {
            const QJsonObject a = x.toObject();
            QStringList ch;
            for (const auto &c : a.value(QStringLiteral("changes")).toArray()) {
                const QJsonObject o = c.toObject();
                ch << QStringLiteral("%1 %2 → %3").arg(o.value("key").toString(), o.value("from").toString(QStringLiteral("(leave)")), o.value("value").toString(QStringLiteral("(leave)")));
            }
            auto *row = new QHBoxLayout;
            auto *l = new QLabel(QStringLiteral("<b>%1</b><br>%2<br><span style='color:gray'>%3</span>").arg(a.value("label").toString().toHtmlEscaped(),
                                    ch.join(QStringLiteral(" · ")).toHtmlEscaped(), objectives(a.value(QStringLiteral("predicted")).toObject()).toHtmlEscaped()));
            l->setTextFormat(Qt::RichText);
            l->setWordWrap(true);
            l->setTextInteractionFlags(Qt::TextSelectableByMouse);
            row->addWidget(l, 1);
            auto *use = new QPushButton(QCoreApplication::translate("OptimizeTab", "Use these weights"));
            use->setToolTip(QCoreApplication::translate("OptimizeTab", "Saves this trade-off's weights for the goal and runs Autotune again."));
            const QJsonObject wts = a.value(QStringLiteral("weights")).toObject();
            connect(use, &QPushButton::clicked, &dlg, [&dlg, &rerun, goal, wts] {
                storeAutotuneWeights(goal, wts);
                rerun = true;
                dlg.reject();
            });
            row->addWidget(use, 0, Qt::AlignTop);
            al->addLayout(row);
        }
        v->addWidget(ab);
    }
    if (const QJsonArray sens = d.value(QStringLiteral("sensitivity")).toArray(); !sens.isEmpty()) {
        QStringList lines;
        for (const auto &x : sens) {
            const QJsonObject o = x.toObject();
            QStringList f;
            for (const auto &y : o.value(QStringLiteral("flips")).toArray()) f << y.toString();
            lines << QStringLiteral("%1 = %2: %3").arg(o.value("key").toString(), o.value("value").toString(QStringLiteral("(leave)")), f.join(QStringLiteral("; ")));
        }
        QStringList untried;
        for (const auto &x : d.value(QStringLiteral("sensitivity_untried")).toArray()) untried << autotunereport::objectiveName(x.toString());
        if (!untried.isEmpty()) lines << tr("Not tried: the weights of %1.").arg(untried.join(QStringLiteral(", ")));
        auto *l = muted(tr("Close calls (a weight 30 % lower / higher changes them):") + QLatin1Char('\n') + lines.join(QLatin1Char('\n')));
        l->setWordWrap(true);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(l);
    }
}

// How many values are proposed, and what is left out and why.
void OptimizeTab::reportFoot(QVBoxLayout *v, const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly, int changing) {
    const auto count = d.value("preset").toObject().value("values").toObject().size() - notLoaded.size();
    QStringList off, forGoal;
    const auto unneeded = autotunereport::leftOut(d, true);
    for (const auto &s : d.value("skipped").toArray()) {
        const QString key = s.toObject().value("key").toString(), reason = s.toObject().value("why").toString();
        if (unneeded.contains(key)) { forGoal << key; continue; }
        const Row *r = row(key);
        off << (reason.isEmpty() || !r || !r->available ? key : QStringLiteral("%1 (%2)").arg(key, reason));
    }
    off << notLoaded;
    off.removeDuplicates();
    auto *foot = muted((studio_ ? tr("%1 proposed values; %2 of them differ from now or could not be read. Nothing is written before Apply.%3")
                                  : exploreOnly ? tr("Explore only: %1 proposed values; %2 displayed rows differ or have unverified live values. The editor was not changed.%3")
                                  : tr("%1 proposed values; %2 displayed rows differ or have unverified live values. Nothing has been written to hardware: review selections in the tab, then Apply checked.%3"))
                           .arg(count).arg(changing)
                           .arg(off.isEmpty() ? QString() : tr("\nNot offered on this machine/kernel: ") + off.join(QStringLiteral(", "))));
    if (!forGoal.isEmpty()) foot->setText(foot->text() + QLatin1Char('\n') + workloadnote::tr(QT_TRANSLATE_NOOP("WorkloadNote", "Left out for this goal: %1")).arg(forGoal.join(QStringLiteral(", "))));
    v->addWidget(foot);
}

void OptimizeTab::showAutotuneReport(const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly) {
    if (!studio_) buildAllRows();  // reads or sets the editors of rows on any page
    const QString goal = d.value("goal").toString();

    const auto session = unlock::Manager::instance().writeSession();
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("autotuneProgress"));
    dlg.setWindowTitle(tr("Autotune — %1").arg(d.value("goal_label").toString()));
    dlg.resize(980, 650);
    auto *root = new QVBoxLayout(&dlg);
    auto *tabs = new QTabWidget;
    root->addWidget(tabs, 1);
    const auto scrollPage = [this, tabs](const QString &title) {
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->setSpacing(6);
        scroll->setWidget(page);
        tabs->addTab(scroll, QString(title).replace(QLatin1Char('&'), QStringLiteral("&&")));
        return layout;
    };
    auto *v = scrollPage(tr("Summary & evidence"));
    reportSummary(v, d, exploreOnly);
    reportWeightsUsed(v, d);
    v->addStretch();
    auto *recommendations = new QWidget;
    v = new QVBoxLayout(recommendations);
    tabs->addTab(recommendations, tr("Recommendations"));
    const int changing = reportRecommendations(dlg, v, d, notLoaded, exploreOnly);
    v = scrollPage(tr("Predictions & trade-offs"));
    bool rerun = false;
    reportPredictions(dlg, v, d, rerun);
    reportFoot(v, d, notLoaded, exploreOnly, changing);
    v->addStretch();
    tabs->setCurrentWidget(recommendations);

    auto *bb = new QDialogButtonBox;
    auto *save = exploreOnly || !session ? nullptr : bb->addButton(tr("Save as preset…"), QDialogButtonBox::AcceptRole);
    QPushButton *saveGame = !exploreOnly && session && goal == QLatin1String("gaming") ? bb->addButton(tr("Save + ★ use for games"), QDialogButtonBox::AcceptRole) : nullptr;
    bb->addButton(tr("Close"), QDialogButtonBox::RejectRole);
    root->addWidget(bb);
    bool forGames = false;
    if (save) connect(save, &QPushButton::clicked, &dlg, &QDialog::accept);
    if (saveGame) connect(saveGame, &QPushButton::clicked, &dlg, [&] { forGames = true; dlg.accept(); });
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) {
        if (rerun) QTimer::singleShot(0, this, [this] { runAutotune(); });
        return;
    }

    if (exploreOnly || !unlock::Manager::instance().canWrite(session)) return;
    const QString name = askPresetName(tr("Save autotuned preset"), d.value("name").toString(), session);
    if (name.isEmpty()) return;
    // What is saved is what the tab now holds (the user may have edited rows
    // while the report was open), plus the autotune record and summary.
    storePresetAs(name, draftPreset(collectValues()), [this, name, forGames] {
        if (forGames) useForGames();
        else showStatus(tr("Saved \"%1\".").arg(name), theme::OK);
    });
}
