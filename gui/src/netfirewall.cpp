#include "netfirewall.h"
#include "glyphs.h"
#include "outputtables.h"
#include "pageparts.h"

#include "netrules.h"
#include "theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTreeWidget>
#include <QVBoxLayout>

enum { IdRole = Qt::UserRole };
enum { ColOn, ColDir, ColAction, ColProto, ColPorts, ColRemote, ColIface, ColNote, ColHits, ColCount };

static QString str(const QJsonObject &o, const char *k) { return o.value(QLatin1String(k)).toString(); }

namespace {
struct Service { const char *name, *proto, *ports; };
// Ports people open on a desktop. The name is only a shortcut: it fills the fields below.
const Service SERVICES[] = {
    {"SSH", "tcp", "22"}, {"HTTP / HTTPS", "any", "80, 443"}, {"DNS", "any", "53"}, {"NTP", "udp", "123"},
    {"Samba / SMB", "tcp", "139, 445"}, {"NFS", "any", "111, 2049"}, {"CUPS printing", "any", "631"}, {"mDNS (Avahi)", "udp", "5353"},
    {"KDE Connect", "any", "1714-1764"}, {"Syncthing", "any", "22000"}, {"Sunshine streaming", "any", "47984-48010"},
    {"Steam Remote Play", "any", "27031-27036"}, {"WireGuard", "udp", "51820"}, {"BitTorrent", "any", "6881-6889"}, {"VNC", "tcp", "5900"}, {"RDP", "tcp", "3389"},
};

void setCombo(QComboBox *c, const QString &data) {
    const int i = c->findData(data);
    if (i >= 0) c->setCurrentIndex(i);
}
}  // namespace

/// The add / edit window. Returns false when cancelled.
static bool ruleDialog(QWidget *parent, QJsonObject &rule, const QString &title) {
    QDialog d(parent);
    d.setObjectName(QStringLiteral("firewallRuleEditor"));
    d.setWindowTitle(title);
    d.setMinimumWidth(460);
    auto *v = new QVBoxLayout(&d);
    auto *form = new QFormLayout;
    auto *service = new QComboBox;
    service->addItem(FirewallTab::tr("Custom"));
    for (const Service &s : SERVICES) service->addItem(QString::fromUtf8(s.name));
    auto *dir = new QComboBox;
    dir->addItem(FirewallTab::tr("Incoming"), QStringLiteral("in"));
    dir->addItem(FirewallTab::tr("Outgoing"), QStringLiteral("out"));
    auto *action = new QComboBox;
    action->addItem(FirewallTab::tr("Allow"), QStringLiteral("allow"));
    action->addItem(FirewallTab::tr("Block (silently drop)"), QStringLiteral("block"));
    action->addItem(FirewallTab::tr("Reject (refuse at once)"), QStringLiteral("reject"));
    auto *proto = new QComboBox;
    proto->addItem(QStringLiteral("TCP"), QStringLiteral("tcp"));
    proto->addItem(QStringLiteral("UDP"), QStringLiteral("udp"));
    proto->addItem(QStringLiteral("TCP + UDP"), QStringLiteral("any"));
    auto *ports = new QLineEdit(str(rule, "ports"));
    ports->setPlaceholderText(FirewallTab::tr("22, 80, 8000-8100 (empty: every port)"));
    auto *remote = new QComboBox;
    remote->setEditable(true);
    remote->setInsertPolicy(QComboBox::NoInsert);
    remote->addItem(FirewallTab::tr("Anywhere"), QString());
    remote->addItem(FirewallTab::tr("Local networks only"), QStringLiteral("lan"));
    remote->lineEdit()->setPlaceholderText(QStringLiteral("203.0.113.7, 198.51.100.0/24"));
    remote->setToolTip(FirewallTab::tr("The other side of the connection: an address, a CIDR block or a range; several separated by commas.\nLocal networks include everyone on the network you are connected to, on public Wi-Fi too."));
    const QString r = str(rule, "remote");
    if (r.isEmpty()) remote->setCurrentIndex(0);
    else if (r == QLatin1String("lan")) remote->setCurrentIndex(1);
    else remote->setEditText(r);
    auto *iface = new QLineEdit(str(rule, "iface"));
    iface->setPlaceholderText(FirewallTab::tr("every interface (or wlan0, wg*)"));
    auto *note = new QLineEdit(str(rule, "note"));
    note->setMaxLength(120);
    setCombo(dir, str(rule, "dir"));
    setCombo(action, str(rule, "action"));
    setCombo(proto, str(rule, "proto"));
    QObject::connect(service, &QComboBox::activated, &d, [=](int i) {
        if (i <= 0) return;
        const Service &s = SERVICES[i - 1];
        setCombo(proto, QLatin1String(s.proto));
        ports->setText(QString::fromLatin1(s.ports));
        if (note->text().isEmpty()) note->setText(QString::fromUtf8(s.name));
    });
    form->addRow(FirewallTab::tr("Service"), service);
    form->addRow(FirewallTab::tr("Direction"), dir);
    form->addRow(FirewallTab::tr("Action"), action);
    form->addRow(FirewallTab::tr("Protocol"), proto);
    form->addRow(FirewallTab::tr("Ports"), ports);
    form->addRow(FirewallTab::tr("Remote Address"), remote);
    form->addRow(FirewallTab::tr("Interface"), iface);
    form->addRow(FirewallTab::tr("Note"), note);
    v->addLayout(form);
    auto *error = new QLabel;
    error->setStyleSheet(QStringLiteral("color:%1").arg(QLatin1String(theme::DANGER)));
    error->setWordWrap(true);
    error->hide();
    v->addWidget(error);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    v->addWidget(box);
    const auto remoteText = [remote] {
        const int i = remote->findText(remote->currentText());
        return i >= 0 ? remote->itemData(i).toString() : remote->currentText().trimmed();
    };
    QObject::connect(box, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    QObject::connect(box, &QDialogButtonBox::accepted, &d, [&] {
        QString e;
        if (!validPortList(ports->text())) e = FirewallTab::tr("Ports: numbers from 1 to 65535 or ranges such as 8000-8100, at most 32 items.");
        else if (!validRemote(remoteText())) e = FirewallTab::tr("Remote address: use addresses, CIDR blocks or ranges, not host names.");
        else if (!validInterface(iface->text().trimmed())) e = FirewallTab::tr("Interface: a name such as wlan0 or wg*. Loopback is never filtered.");
        else if (proto->currentData() == QLatin1String("any") && ports->text().trimmed().isEmpty() && remoteText().isEmpty() && iface->text().trimmed().isEmpty())
            e = FirewallTab::tr("This rule would match everything. Use the default policy above instead.");
        error->setText(e);
        error->setVisible(!e.isEmpty());
        if (e.isEmpty()) d.accept();
    });
    if (d.exec() != QDialog::Accepted) return false;
    rule[QStringLiteral("dir")] = dir->currentData().toString();
    rule[QStringLiteral("action")] = action->currentData().toString();
    rule[QStringLiteral("proto")] = proto->currentData().toString();
    rule[QStringLiteral("ports")] = ports->text().trimmed();
    rule[QStringLiteral("remote")] = remoteText();
    rule[QStringLiteral("iface")] = iface->text().trimmed();
    rule[QStringLiteral("note")] = note->text().trimmed();
    return true;
}

FirewallTab::FirewallTab(QWidget *parent) : QWidget(parent) {
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(6, 6, 6, 6);
    auto policyBox = [this] {
        auto *c = new QComboBox;
        c->addItem(tr("Allow"), QStringLiteral("allow"));
        c->addItem(tr("Block"), QStringLiteral("block"));
        c->addItem(tr("Reject"), QStringLiteral("reject"));
        c->setToolTip(tr("What happens to a new connection no rule below decides.\n"
                         "Block drops it silently; Reject refuses it at once, so the other side gets an error instead of a timeout.\n"
                         "Connections that are already open keep working."));
        return c;
    };
    auto *top = new QHBoxLayout;
    enabled_ = new QCheckBox(tr("Firewall on"));
    enabled_->setToolTip(tr("Off: the policies and rules stay saved but nothing is filtered."));
    top->addWidget(enabled_);
    top->addSpacing(14);
    auto *inName = new QLabel(tr("Incoming by Default"));
    top->addWidget(inName);
    inbound_ = policyBox();
    top->addWidget(inbound_);
    auto *outName = new QLabel(tr("Outgoing by Default"));
    top->addWidget(outName);
    outbound_ = policyBox();
    top->addWidget(outbound_);
    pingIn_ = new QCheckBox(tr("Answer ping"));
    pingIn_->setToolTip(tr("Off: this machine does not answer ICMP echo requests, unless a rule allows the sender."));
    pingOut_ = new QCheckBox(tr("Send ping"));
    pingOut_->setToolTip(tr("Off: programs on this machine cannot send ICMP echo requests, unless a rule allows the destination."));
    top->addWidget(pingIn_);
    top->addWidget(pingOut_);
    top->addStretch(1);
    v->addLayout(top);

    info_ = new QLabel;
    info_->setTextFormat(Qt::RichText);
    info_->setWordWrap(true);
    v->addWidget(info_);

    rules_ = new QTreeWidget;
    rules_->setColumnCount(ColCount);
    rules_->setHeaderLabels({tr("On"), tr("Direction"), tr("Action"), tr("Protocol"), tr("Ports"), tr("Remote Address"), tr("Interface"), tr("Note"), tr("Hits")});
    rules_->setRootIsDecorated(false);
    rules_->setAlternatingRowColors(true);
    rules_->setUniformRowHeights(true);
    rules_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    rules_->setContextMenuPolicy(Qt::CustomContextMenu);
    rules_->header()->setStretchLastSection(false);
    rules_->header()->setSectionResizeMode(ColNote, QHeaderView::Stretch);
    rules_->setColumnWidth(ColOn, 40);
    rules_->setColumnWidth(ColDir, 90);
    rules_->setColumnWidth(ColAction, 80);
    rules_->setColumnWidth(ColPorts, 150);
    rules_->setColumnWidth(ColRemote, 170);
    v->addWidget(rules_, 1);

    auto *row = new QHBoxLayout;
    auto button = [row](const QString &text) { auto *b = new QPushButton(text); row->addWidget(b); return b; };
    auto *bAdd = button(tr("Add rule…"));
    glyphs::button(bAdd, "checklist");
    auto *bEdit = button(tr("Edit…"));
    glyphs::button(bEdit, "sliders");
    auto *bToggle = button(tr("On / off"));
    glyphs::button(bToggle, "power");
    auto *bUp = button(tr("Move up"));
    glyphs::button(bUp, "up");
    auto *bDown = button(tr("Move down"));
    glyphs::button(bDown, "down");
    auto *bDel = button(tr("Remove"));
    glyphs::button(bDel, "trash");
    bDel->setObjectName(QStringLiteral("btnDanger"));
    row->addStretch(1);
    v->addLayout(row);
    auto *reviewRow = new QHBoxLayout;
    auto reviewButton = [reviewRow](const QString &text) { auto *b = new QPushButton(text); reviewRow->addWidget(b); return b; };
    auto *pin = reviewButton(tr("Pin rules"));
    glyphs::button(pin, "star");
    auto *diff = reviewButton(tr("Compare rules…"));
    glyphs::button(diff, "compare");
    diff->setEnabled(false);
    connect(pin, &QPushButton::clicked, this, [this, diff] { if (status_.contains("config_error") || !fw_.value("rules").isArray()) return; pinnedFw_ = fw_; diff->setEnabled(true); });
    connect(diff, &QPushButton::clicked, this, [this] {
        const auto changes = firewallConfigDiff(pinnedFw_, fw_);
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("savedFirewallRuleDiff")); dlg.setWindowTitle(tr("Saved Firewall Rule Diff")); dlg.resize(740, 440);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("Compares helper-reported saved rules and their order, not the effective kernel ruleset. No firewall changes are made."));
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *text = new QPlainTextEdit(changes.isEmpty() ? tr("No recorded changes.") : changes.join(QLatin1Char('\n'))); text->setReadOnly(true); layout->addWidget(text, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons); connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
    });
    auto *impact = reviewButton(tr("Connection preview…"));
    glyphs::button(impact, "lens");
    connect(impact, &QPushButton::clicked, this, [this] { previewConnection(); });
    auto *bCheck = reviewButton(tr("Check live rules…"));
    glyphs::button(bCheck, "pulse");
    bCheck->setToolTip(tr("Asks the kernel what is really loaded: hit counters for every rule, and other firewalls on this machine that can override these rules. Needs the administrator password."));
    reviewRow->addStretch(1);
    v->addLayout(reviewRow);

    auto *note = new QLabel(tr("The first matching rule decides, from the top down; the default policy applies when none matches. "
                               "Loopback, replies to existing connections, and what the network itself needs (DHCP, IPv6 neighbour discovery) always pass. "
                               "Traffic this machine forwards for virtual machines and containers is not filtered, except connections to ports it publishes for them, which count as incoming. "
                               "The rules are enforced only while the centurion-netguard service runs."));
    note->setProperty("role", "muted");
    note->setWordWrap(true);
    v->addWidget(note);

    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        auto *policies = new FoldRow({enabled_, strip({inName, inbound_}), strip({outName, outbound_}), pingIn_, pingOut_});
        tablePage(v, (new ActionBar(nullptr, policies, nullptr))->bare(HEAD_ROW), {info_, note},
                  new ActionBar(strip({bDel, bUp, bDown, pin}), new Keys(bEdit, primary(bAdd), bToggle), strip({diff, impact, bCheck})));
    }

    connect(enabled_, &QCheckBox::clicked, this, [this](bool on) {
        const auto revision = fw_;
        const QString in = inbound_->currentData().toString(), out = outbound_->currentData().toString();
        if (on && (in != QLatin1String("allow") || out != QLatin1String("allow"))) {
            QString ask = tr("Turn the firewall on? New incoming connections: %1. New outgoing connections: %2.").arg(policyName(in), policyName(out));
            if (in != QLatin1String("allow") && !exposed_.isEmpty()) ask += QStringLiteral("\n\n") + tr("Potentially exposed services relying on the saved default policy (snapshot, not a reachability test):\n%1").arg(exposed_.mid(0, 12).join(QLatin1Char('\n')));
            if (QMessageBox::question(this, tr("Firewall"), ask) != QMessageBox::Yes) { restore(); return; }
        }
        submitChange({{"enabled", on}}, revision);
    });
    connect(pingIn_, &QCheckBox::clicked, this, [this](bool on) { submitChange({{"ping_in", on}}, fw_); });
    connect(pingOut_, &QCheckBox::clicked, this, [this](bool on) { submitChange({{"ping_out", on}}, fw_); });
    connect(inbound_, &QComboBox::activated, this, [this] { policyChosen(true); });
    connect(outbound_, &QComboBox::activated, this, [this] { policyChosen(false); });
    connect(bAdd, &QPushButton::clicked, this, &FirewallTab::addRule);
    connect(bEdit, &QPushButton::clicked, this, &FirewallTab::editRule);
    connect(rules_, &QTreeWidget::itemDoubleClicked, this, &FirewallTab::editRule);
    connect(bToggle, &QPushButton::clicked, this, &FirewallTab::toggleRules);
    connect(bDel, &QPushButton::clicked, this, &FirewallTab::removeRules);
    connect(bUp, &QPushButton::clicked, this, [this] { moveRule(-1); });
    connect(bDown, &QPushButton::clicked, this, [this] { moveRule(1); });
    connect(bCheck, &QPushButton::clicked, this, &FirewallTab::inspectRequested);
    connect(rules_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu m(this);
        if (rules_->itemAt(pos)) {
            m.addAction(tr("Edit…"), this, &FirewallTab::editRule);
            m.addAction(tr("On / off"), this, &FirewallTab::toggleRules);
            m.addAction(tr("Move up"), this, [this] { moveRule(-1); });
            m.addAction(tr("Move down"), this, [this] { moveRule(1); });
            m.addSeparator();
            m.addAction(tr("Remove"), this, &FirewallTab::removeRules);
        } else {
            m.addAction(tr("Add rule…"), this, &FirewallTab::addRule);
        }
        m.exec(rules_->viewport()->mapToGlobal(pos));
    });
}

QString FirewallTab::policyName(const QString &policy) const {
    return policy == QLatin1String("block") ? tr("block") : policy == QLatin1String("reject") ? tr("reject") : tr("allow");
}

void FirewallTab::applyStatus(const QJsonObject &status) {
    status_ = status;
    fw_ = status.value(QLatin1String("firewall")).toObject();
    restore();
}

void FirewallTab::restore() {
    const QSignalBlocker b1(enabled_), b2(pingIn_), b3(pingOut_), b4(inbound_), b5(outbound_);
    enabled_->setChecked(fw_.value(QLatin1String("enabled")).toBool());
    pingIn_->setChecked(fw_.value(QLatin1String("ping_in")).toBool(true));
    pingOut_->setChecked(fw_.value(QLatin1String("ping_out")).toBool(true));
    setCombo(inbound_, fw_.value(QLatin1String("inbound")).toString(QStringLiteral("allow")));
    setCombo(outbound_, fw_.value(QLatin1String("outbound")).toString(QStringLiteral("allow")));
    fill();
}

void FirewallTab::fill() {
    const QList<int> keep = selectedIds();
    QHash<int, QJsonObject> shadowed;
    for (const QJsonValue &x : fw_.value(QLatin1String("shadowed")).toArray())
        shadowed.insert(x.toObject().value(QLatin1String("id")).toInt(), x.toObject());
    rules_->clear();
    const QJsonArray rules = fw_.value(QLatin1String("rules")).toArray();
    QHash<int, int> position;
    for (int i = 0; i < rules.size(); ++i) position.insert(rules.at(i).toObject().value(QLatin1String("id")).toInt(), i + 1);
    int on = 0;
    for (const QJsonValue &x : rules) {
        const QJsonObject r = x.toObject();
        const int id = r.value(QLatin1String("id")).toInt();
        const bool enabled = r.value(QLatin1String("enabled")).toBool(true);
        on += enabled;
        const QString action = str(r, "action"), proto = str(r, "proto"), remote = str(r, "remote");
        const QString hitKey = QStringLiteral("r%1").arg(id);
        auto *it = new QTreeWidgetItem({enabled ? QStringLiteral("✓") : QString(),
                                        str(r, "dir") == QLatin1String("in") ? tr("← in") : tr("→ out"), policyName(action),
                                        proto == QLatin1String("any") ? QStringLiteral("TCP + UDP") : proto.toUpper(),
                                        str(r, "ports").isEmpty() ? tr("all") : str(r, "ports"),
                                        remote.isEmpty() ? tr("anywhere") : remote == QLatin1String("lan") ? tr("local networks") : remote,
                                        str(r, "iface").isEmpty() ? tr("all") : str(r, "iface"), str(r, "note"),
                                        hits_.contains(hitKey) ? QLocale().toString(hits_.value(hitKey)) : QStringLiteral("—")});
        it->setData(0, IdRole, id);
        const char *colour = !enabled ? theme::MUTED : action == QLatin1String("allow") ? theme::OK : theme::DANGER;
        it->setForeground(ColAction, QColor(QLatin1String(colour)));
        if (!enabled) for (int c = 0; c < ColCount; ++c) it->setForeground(c, QColor(QLatin1String(theme::MUTED)));
        if (shadowed.contains(id)) {
            const QString tip = tr("Never reached: rule %1 above already decides everything this rule matches.")
                                    .arg(position.value(shadowed.value(id).value(QLatin1String("by")).toInt()));
            for (int c = 0; c < ColCount; ++c) { it->setToolTip(c, tip); it->setForeground(c, QColor(QLatin1String(theme::WARN))); }
        }
        rules_->addTopLevelItem(it);
        if (keep.contains(id)) it->setSelected(true);
    }
    QStringList lines;
    const bool active = enabled_->isChecked();
    if (!active) {
        lines << tr("The firewall is off: every connection the blacklist and the Wine guard do not stop is allowed.");
    } else {
        lines << tr("<b>On.</b> New incoming connections: <b>%1</b> · outgoing: <b>%2</b> · %3 of %4 rule(s) active")
                     .arg(policyName(inbound_->currentData().toString()), policyName(outbound_->currentData().toString())).arg(on).arg(rules.size());
        if (!status_.value(QLatin1String("running")).toBool())
            lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), tr("The daemon is not running, so nothing is filtered right now."));
    }
    if (!shadowed.isEmpty())
        lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), tr("%1 rule(s) can never match (shown in yellow; hover for the reason).").arg(shadowed.size()));
    info_->setText(lines.join(QStringLiteral("<br>")));
}

QList<int> FirewallTab::selectedIds() const {
    QList<int> ids;
    for (const QTreeWidgetItem *it : rules_->selectedItems()) ids << it->data(0, IdRole).toInt();
    return ids;
}

void FirewallTab::submitChange(QJsonObject request, const QJsonObject &expected) {
    if (status_.contains("config_error") || !expected.value("rules").isArray() || expected != fw_) {
        restore(); QMessageBox::warning(this, tr("Firewall"), tr("Saved rules changed while the editor was open. Review the current rules and try again.")); return;
    }
    auto canonical = expected;
    canonical.remove(QStringLiteral("shadowed")); // derived status metadata, not saved config
    request.insert(QStringLiteral("expected_firewall"), canonical);
    Q_EMIT changeRequested(request);
}

void FirewallTab::policyChosen(bool inbound) {
    const auto revision = fw_;
    QComboBox *box = inbound ? inbound_ : outbound_;
    const QString policy = box->currentData().toString();
    const char *key = inbound ? "inbound" : "outbound";
    QJsonObject req{{QLatin1String(key), policy}};
    const bool stricter = policy != QLatin1String("allow") && fw_.value(QLatin1String(key)).toString(QStringLiteral("allow")) == QLatin1String("allow");
    if (stricter && enabled_->isChecked() && inbound && !exposed_.isEmpty()) {
        const QStringList shown = exposed_.mid(0, 12);
        if (QMessageBox::question(this, tr("Firewall"), tr("These non-loopback sockets may be affected by the stricter default policy. Actual reachability is unverified:\n\n%1\n\nConnections already open keep working. Continue?")
                                      .arg(shown.join(QLatin1Char('\n')))) != QMessageBox::Yes) { restore(); return; }
    }
    if (stricter && !inbound) {
        QMessageBox q(QMessageBox::Warning, tr("Firewall"),
                      tr("Every program on this machine loses new outgoing connections, unless a rule allows them. "
                         "Without DNS and web rules the internet stops working.\n\nAdd rules that allow DNS, NTP and web traffic first?"),
                      QMessageBox::Cancel, this);
        auto *withRules = q.addButton(tr("Block and allow DNS, NTP, web"), QMessageBox::AcceptRole);
        auto *bare = q.addButton(tr("Block everything"), QMessageBox::DestructiveRole);
        q.exec();
        if (q.clickedButton() == withRules) {
            const auto rule = [](const char *proto, const char *ports, const char *note) {
                return QJsonObject{{"dir", "out"}, {"action", "allow"}, {"proto", proto}, {"ports", ports}, {"note", note}};
            };
            req[QStringLiteral("add")] = QJsonArray{rule("any", "53", "DNS"), rule("udp", "123", "NTP"), rule("any", "80, 443", "Web")};
        } else if (q.clickedButton() != bare) {
            restore();
            return;
        }
    }
    submitChange(req, revision);
}

void FirewallTab::addRule() {
    QJsonObject r{{"dir", "in"}, {"action", "allow"}, {"proto", "tcp"}};
    const auto revision = fw_;
    if (!ruleDialog(this, r, tr("Add firewall rule"))) return;
    if (revision != fw_) { QMessageBox::warning(this,tr("Firewall"),tr("Saved rules changed while the editor was open. Review the current rules and try again.")); return; }
    submitChange({{"add", QJsonArray{r}}}, revision);
}

void FirewallTab::editRule() {
    const QList<int> ids = selectedIds();
    if (ids.size() != 1) return;
    for (const QJsonValue &x : fw_.value(QLatin1String("rules")).toArray()) {
        QJsonObject r = x.toObject();
        if (r.value(QLatin1String("id")).toInt() != ids.first()) continue;
        const auto revision = fw_;
        if (ruleDialog(this, r, tr("Edit firewall rule"))) {
            if (revision != fw_) { QMessageBox::warning(this,tr("Firewall"),tr("Saved rules changed while the editor was open. Review the current rules and try again.")); return; }
            submitChange({{"update", QJsonArray{r}}}, revision);
        }
        return;
    }
}

void FirewallTab::toggleRules() {
    const QList<int> ids = selectedIds();
    QJsonArray update;
    for (const QJsonValue &x : fw_.value(QLatin1String("rules")).toArray()) {
        QJsonObject r = x.toObject();
        if (!ids.contains(r.value(QLatin1String("id")).toInt())) continue;
        r[QStringLiteral("enabled")] = !r.value(QLatin1String("enabled")).toBool(true);
        update.append(r);
    }
    if (!update.isEmpty()) submitChange({{"update", update}}, fw_);
}

void FirewallTab::removeRules() {
    const auto revision = fw_;
    const QList<int> ids = selectedIds();
    if (ids.isEmpty() || QMessageBox::question(this, tr("Firewall"), tr("Remove %1 rule(s)?").arg(ids.size())) != QMessageBox::Yes) return;
    QJsonArray a;
    for (int id : ids) a.append(id);
    submitChange({{"remove", a}}, revision);
}

void FirewallTab::moveRule(int by) {
    const QList<int> ids = selectedIds();
    if (ids.size() == 1) submitChange({{"move", QJsonObject{{"id", ids.first()}, {"by", by}}}}, fw_);
}

void FirewallTab::showInspection(const QJsonObject &report) {
    const QJsonObject hits = report.value(QLatin1String("hits")).toObject();
    hits_.clear();
    for (auto it = hits.constBegin(); it != hits.constEnd(); ++it)
        hits_.insert(it.key(), it.value().toObject().value(QLatin1String("packets")).toInteger());
    fill();
    QStringList out;
    const bool wanted = report.value(QLatin1String("active")).toBool(), present = report.value(QLatin1String("present")).toBool();
    if (!present) out << tr("PROBLEM: Centurion's table is not loaded, so neither the firewall nor the blacklist is being enforced. "
                            "Start the centurion-netguard service; if something ran \"nft flush ruleset\", reload it.");
    else if (wanted) out << tr("Centurion's table is loaded and the firewall is active.");
    else out << tr("Centurion's table is loaded; the firewall has nothing to enforce right now.");
    if (wanted && present)
        out << tr("New connections that reached the default policy: %1 incoming, %2 outgoing.")
                   .arg(hits_.value(QStringLiteral("default_fw_in"))).arg(hits_.value(QStringLiteral("default_fw_out")));
    out << QString() << tr("== Other firewalls on the same hooks ==");
    const QJsonArray others = report.value(QLatin1String("others")).toArray();
    if (others.isEmpty()) out << tr("None. Centurion's rules decide alone.");
    bool drops = false;
    for (const QJsonValue &x : others) {
        const QJsonObject o = x.toObject();
        const bool drop = str(o, "policy") == QLatin1String("drop");
        drops |= drop;
        out << QStringLiteral("%1 %2 / %3: %4, policy %5").arg(str(o, "family"), str(o, "table"), str(o, "chain"), str(o, "hook"), str(o, "policy"));
    }
    if (!others.isEmpty())
        out << tr("A packet must pass every one of these. A drop there wins over an \"allow\" here, so a port opened here can still be closed by them.");
    if (drops) out << tr("At least one of them drops by default: check it if an allowed port stays unreachable.");
    QStringList legacy;
    for (const QJsonValue &x : report.value(QLatin1String("legacy")).toArray()) legacy << x.toString();
    if (!legacy.isEmpty()) out << tr("iptables-legacy tables are also loaded (%1); nft cannot show their rules. Check them with iptables -S.").arg(legacy.join(QStringLiteral(", ")));
    out << QString() << tr("== Loaded rules (address lists omitted) ==") << str(report, "rules");

    auto *d = new QDialog(this);
    d->setObjectName(QStringLiteral("firewallDetails"));
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(tr("Live Firewall Rules"));
    d->resize(760, 560);
    auto *v = new QVBoxLayout(d);
    auto *text = new outputtables::View;
    text->setText(out.join(QLatin1Char('\n')));
    v->addWidget(text, 1);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(box, &QDialogButtonBox::rejected, d, &QDialog::close);
    v->addWidget(box);
    d->show();
}

void FirewallTab::previewConnection(const QJsonObject &record) {
    const auto saved = status_.contains("config_error") ? QJsonObject{} : fw_;
    const auto pinned = pinnedFw_; // frozen, read-only snapshots
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("savedFirewallConnectionPreview")); dlg.setWindowTitle(tr("Saved Firewall Connection Preview")); dlg.resize(640, 400);
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(tr("Hypothetical new local TCP/UDP connection. Only the saved Centurion chain is evaluated, not live nftables, connection state, other firewalls, blacklist, Wine guard or NAT. No access guarantee. Unknown interface-dependent matches remain unknown.")); hint->setWordWrap(true); layout->addWidget(hint);
    auto *form = new QFormLayout; layout->addLayout(form);
    auto *dir = new QComboBox; dir->addItem(tr("Choose direction"), QString()); dir->addItem(tr("Incoming"), "in"); dir->addItem(tr("Outgoing"), "out");
    auto *proto = new QComboBox; proto->addItem("TCP", "tcp"); proto->addItem("UDP", "udp");
    auto *peer = new QLineEdit(str(record, "remote")); peer->setMaxLength(64);
    auto *port = new QSpinBox; port->setRange(0, 65535); port->setSpecialValueText(tr("Unknown"));
    auto *iface = new QLineEdit; iface->setMaxLength(15); iface->setPlaceholderText(tr("Unknown interface"));
    if (!record.isEmpty()) {
        const auto d = str(record, "dir"); const auto p = str(record, "proto");
        dir->setCurrentIndex(qMax(0, dir->findData(d))); proto->setCurrentIndex(proto->findData(p));
        const auto recordedPort = [record, dir] {
            const auto direction = dir->currentData().toString();
            return direction == "in" ? record.value("lport").toInt() : direction == "out" ? record.value("rport").toInt() : 0;
        };
        port->setValue(recordedPort());
        connect(dir, &QComboBox::currentIndexChanged, &dlg, [port, recordedPort] { port->setValue(recordedPort()); });
    }
    form->addRow(tr("Direction"), dir); form->addRow(tr("Protocol"), proto); form->addRow(tr("Remote Address"), peer); form->addRow(tr("Destination Port"), port); form->addRow(tr("Interface"), iface);
    auto *result = new QLabel; result->setTextFormat(Qt::PlainText); result->setWordWrap(true); layout->addWidget(result);
    auto refresh = [=] { auto eval = [&](const QJsonObject &c) { return firewallConnectionPreview(c, dir->currentData().toString(), proto->currentData().toString(), peer->text(), port->value(), iface->text()); }; result->setText(tr("Current saved snapshot: %1").arg(eval(saved)) + (pinned.isEmpty() ? QString() : QStringLiteral("\n") + tr("Pinned saved snapshot: %1").arg(eval(pinned)))); };
    connect(dir, &QComboBox::currentIndexChanged, &dlg, refresh); connect(proto, &QComboBox::currentIndexChanged, &dlg, refresh); connect(peer, &QLineEdit::textChanged, &dlg, refresh); connect(port, &QSpinBox::valueChanged, &dlg, refresh); connect(iface, &QLineEdit::textChanged, &dlg, refresh); refresh();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons); connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); dlg.exec();
}
