// WMI events and what the keys they report mean.
#include "diagsources.h"
#include "testingmodel_parts.h"

#include <QRegularExpression>

#include <algorithm>
#include <linux/input-event-codes.h>

namespace healthtesting {

namespace {

QString hex(uint code) { return QStringLiteral("0x%1").arg(code, 2, 16, QLatin1Char('0')).toUpper().replace(QLatin1String("0X"), QLatin1String("0x")); }

}

bool WmiEvent::operator<(const WmiEvent &other) const {
    return std::tie(deviceClass, busId, type) < std::tie(other.deviceClass, other.busId, other.type);
}

void WmiWindow::add(qint64 ms, const WmiEvent &event) {
    if (sequence.size() >= 500 || (counts.size() >= 128 && !counts.contains(event))) {
        ++gaps;
        return;
    }
    sequence.append({ms, event});
    if (++counts[event] == 1) firstMs.insert(event, ms);
}

QString keyboardBacklight(const QString &root) { return rd(root, QStringLiteral("/sys/class/leds/platform::kbd_backlight/brightness")); }

QMap<uint, QStringList> wmiInventory(const QString &root) {
    const QString base = QStringLiteral("/sys/bus/wmi/devices/");
    const QRegularExpression guid(QStringLiteral(R"(^[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}(?=$|-[0-9]+$))"));  // newer kernels number every device
    QMap<uint, QStringList> out;
    for (const auto &device : diagsrc::dir(root + base, {QStringLiteral("*")}, 256)) {
        const auto name = guid.match(device);
        if (!name.hasMatch()) continue;
        bool ok = false;
        const uint code = rd(root, base + device + QStringLiteral("/notify_id")).toUInt(&ok, 16);
        if (ok && code <= 255 && !out[code].contains(name.captured())) out[code] << name.captured();
    }
    return out;
}

bool wmiNotification(const QString &deviceClass, const QString &busId) {
    return deviceClass.contains(QLatin1String("wmi"), Qt::CaseInsensitive) || busId.startsWith(QLatin1String("PNP0C14"));
}

QString wmiMeaning(uint code, const QStringList &guids, const QString &root) {
    // Names from the kernel's lenovo-wmi-gamezone documentation, ideapad-laptop and LenovoLegionLinux.
    static const QMap<QString, const char *> names{
        {"8FC0DE0C-B4E4-43FD-B0F3-8871711C1294", QT_TRANSLATE_NOOP("HealthTesting", "Lenovo hotkey")},
        {"D320289E-8FEA-41E0-86F9-611D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Power mode changed")},
        {"D320289E-8FEA-41E1-86F9-611D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Power mode settings changed")},
        {"D320289E-8FEA-41E0-86F9-711D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Charging mode changed")},
        {"D320289E-8FEA-41E0-86F9-911D83151B5F", QT_TRANSLATE_NOOP("HealthTesting", "Effective thermal mode changed")},
        {"BC72A435-E8C1-4275-B3E2-D8B8074ABA59", QT_TRANSLATE_NOOP("HealthTesting", "Fan cooling run finished")},
        {"10AFC6D9-EA8B-4590-A2E7-1CD3C84BB4B1", QT_TRANSLATE_NOOP("HealthTesting", "Key lock changed")},
        {"BFD42481-AEE3-4502-A107-AFB68425C5F8", QT_TRANSLATE_NOOP("HealthTesting", "GPU state changed")},
        {"D062906B-12D4-4510-999D-4831EE80E985", QT_TRANSLATE_NOOP("HealthTesting", "Overclocking changed")},
        {"BFD42481-AEE3-4501-A107-AFB68425C5F8", QT_TRANSLATE_NOOP("HealthTesting", "Temperature event")},
    };
    QStringList out;
    for (const auto &guid : guids)
        if (const auto *name = names.value(guid.toUpper())) out << Text::tr(name);
    // Observed on the Legion Pro 7 16AFR10H; other firmware can use the same codes for something else.
    if (rd(root, QStringLiteral("/sys/class/dmi/id/product_name")) == QLatin1String("83RU")) {
        QString action;
        switch (code) {
        case 0xd0: case 0xe8: action = QStringLiteral("Fn+Space"); break;
        case 0xe3: action = QStringLiteral("Fn+Q"); break;
        case 0xe5: case 0xe9: action = Text::tr("Charger change"); break;
        case 0xe7: action = QStringLiteral("Fn+Q / %1").arg(Text::tr("Charger change")); break;
        }
        if (!action.isEmpty()) out << Text::tr("seen with %1 on this model").arg(action);
    }
    out.removeDuplicates();
    return out.join(QStringLiteral(" · "));
}

QString keyName(const QJsonObject &line) {
#define NAMED(code) {code, #code}
    static const QMap<int, const char *> keys{
        NAMED(KEY_ESC), NAMED(KEY_MUTE), NAMED(KEY_VOLUMEDOWN), NAMED(KEY_VOLUMEUP), NAMED(KEY_POWER), NAMED(KEY_SLEEP),
        NAMED(KEY_WAKEUP), NAMED(KEY_PROG1), NAMED(KEY_PROG2), NAMED(KEY_PROG3), NAMED(KEY_PROG4), NAMED(KEY_F16),
        NAMED(KEY_CAMERA), NAMED(KEY_HELP), NAMED(KEY_SWITCHVIDEOMODE), NAMED(KEY_KBDILLUMTOGGLE), NAMED(KEY_KBDILLUMDOWN),
        NAMED(KEY_KBDILLUMUP), NAMED(KEY_BRIGHTNESSDOWN), NAMED(KEY_BRIGHTNESSUP), NAMED(KEY_DISPLAY_OFF), NAMED(KEY_WLAN),
        NAMED(KEY_RFKILL), NAMED(KEY_MICMUTE), NAMED(KEY_FAVORITES), NAMED(KEY_UNKNOWN), NAMED(KEY_TOUCHPAD_TOGGLE),
        NAMED(KEY_TOUCHPAD_ON), NAMED(KEY_TOUCHPAD_OFF), NAMED(KEY_PICKUP_PHONE), NAMED(KEY_HANGUP_PHONE), NAMED(KEY_ROOT_MENU),
        NAMED(KEY_SELECTIVE_SCREENSHOT), {0x232, "KEY_REFRESH_RATE_TOGGLE"}, {0x1bf, "KEY_LINK_PHONE"}};
    static const QMap<int, const char *> switches{NAMED(SW_LID), NAMED(SW_TABLET_MODE), NAMED(SW_CAMERA_LENS_COVER)};
#undef NAMED
    const bool key = line.contains(QStringLiteral("key"));
    if (!key && !line.contains(QStringLiteral("switch"))) return {};
    const int code = line.value(key ? QStringLiteral("key") : QStringLiteral("switch")).toInt();
    const auto *name = (key ? keys : switches).value(code);
    const QString out = name ? QString::fromLatin1(name) : QStringLiteral("%1 %2").arg(key ? QStringLiteral("KEY") : QStringLiteral("SW")).arg(code);
    const auto scan = line.value(QStringLiteral("scan"));
    return scan.isDouble() ? out + QStringLiteral(" · scan 0x%1").arg(uint(scan.toInt()), 2, 16, QLatin1Char('0')) : out;
}

diag::Report wmiReport(const QMap<uint, QStringList> &inventory, const WmiWindow &idle,
                       const QList<WmiWindow> &windows, const QString &action, const QString &root) {
    QList<WmiWindow> actions;
    QMap<WmiEvent, QStringList> elsewhere; // the other actions that send it too
    for (const auto &window : windows) {
        if (window.action == action) { actions << window; continue; }
        if (!window.complete || window.gaps) continue;
        for (const auto &key : window.counts.keys()) if (!elsewhere.value(key).contains(window.action)) elsewhere[key] << window.action;
    }
    auto out = report(QStringLiteral("wmi"), Text::tr("WMI Event Correlation"));
    const auto meaning = [&](uint code) { return shown(wmiMeaning(code, inventory.value(code), root)); };
    diag::Table summary, events, advertised, occurrences, keys, sequence, delays;
    sequence.title = Text::tr("Notification Sequence");
    sequence.headers = {Text::tr("Window"), Text::tr("Codes in order"), Text::tr("Times")};
    delays.title = Text::tr("From Notification to State Change");
    delays.headers = {Text::tr("Window"), Text::tr("First notification"), Text::tr("State"), Text::tr("Change"), Text::tr("Time after the notification")};
    delays.note = Text::tr("The state is read about five times a second, so a change is known only between two readings. The time from opening the window to the first notification depends on when you pressed and is no key latency. A notification close to a change does not prove that it caused it.");
    int silent = 0, unannounced = 0, observedStates = 0, backlight = 0;
    keys.title = Text::tr("Key and Switch Events");
    keys.headers = {Text::tr("Window"), Text::tr("Input device"), Text::tr("Key"), Text::tr("Count"), Text::tr("First seen")};
    keys.note = Text::tr("This is what the desktop receives. Keyboards that can type are never read, so keys they report, such as the brightness keys, can be missing here.");
    summary.title = Text::tr("Capture Windows");
    summary.headers = {Text::tr("Window"), Text::tr("Distinct notifications"), Text::tr("Observed capture gaps"), Text::tr("Complete"),
                       Text::tr("Elapsed"), Text::tr("Profile"), Text::tr("Power source")};
    occurrences.title = Text::tr("Notifications by Window");
    occurrences.headers = {Text::tr("Window"), Text::tr("Class / bus ID"), Text::tr("Type"), Text::tr("Meaning"), Text::tr("Count"), Text::tr("First seen")};
    const auto seconds = [](qint64 ms) {
        return ms < 0 ? Text::tr("Unknown") : Text::tr("%1 s").arg(ms / 1000., 0, 'f', 2);
    };
    const auto transition = [](const QString &a, const QString &b) {
        return a == b ? shown(a) : QStringLiteral("%1 → %2").arg(shown(a), shown(b));
    };
    auto append = [&](const QString &label, const WmiWindow &window) {
        summary.add({label, QString::number(window.counts.size()), QString::number(window.gaps), window.complete ? Text::tr("Yes") : Text::tr("No"),
                     seconds(window.elapsedMs), transition(window.states.value(0).power.profile, window.states.isEmpty() ? QString() : window.states.last().power.profile),
                     transition(window.states.value(0).power.supply, window.states.isEmpty() ? QString() : window.states.last().power.supply)});
        if (!window.sequence.isEmpty()) {
            QStringList codes, times;
            for (const auto &[ms, event] : window.sequence) { codes << hex(event.type); times << QString::number(double(ms) / 1000, 'f', 2); }
            if (codes.size() > 20) { codes = codes.first(20) << QStringLiteral("…"); times = times.first(20) << QStringLiteral("…"); }
            sequence.add({label, codes.join(QStringLiteral(" → ")), Text::tr("%1 s").arg(times.join(QStringLiteral(" · ")))});
        }
        for (auto it = window.counts.cbegin(); it != window.counts.cend(); ++it)
            occurrences.add({label, it.key().deviceClass + QStringLiteral(" / ") + it.key().busId, hex(it.key().type), meaning(it.key().type),
                             QString::number(it.value()), seconds(window.firstMs.value(it.key(), -1))});
        for (auto it = window.keys.cbegin(); it != window.keys.cend(); ++it)
            keys.add({label, it.key().first, it.key().second, QString::number(it->count), seconds(it->firstMs)});
    };
    append(Text::tr("Idle"), idle);
    /// What changed in the window, and how long after its first notification that does not also come while idle.
    const auto changes = [&](const QString &label, const WmiWindow &window) {
        std::optional<QPair<qint64, WmiEvent>> first;
        for (const auto &entry : window.sequence) if (!first && !idle.counts.contains(entry.second)) first = entry;
        const auto notified = first ? Text::tr("%1 at %2").arg(hex(first->second.type), seconds(first->first)) : Text::tr("None");
        struct Source { QString name; std::function<QString(const WmiState &)> value; };
        bool changed = false, readable = false;
        for (const auto &source : {Source{Text::tr("Profile"), [](const WmiState &s) { return s.power.profile; }}, Source{Text::tr("Power source"), [](const WmiState &s) { return s.power.supply; }},
                                   Source{Text::tr("Keyboard backlight"), [](const WmiState &s) { return s.backlight; }}}) {
            const WmiState *old = nullptr;
            for (const auto &state : window.states) {
                const auto value = source.value(state);
                if (value.isEmpty()) continue;
                readable = true;
                if (old && source.value(*old) != value) {
                    changed = true;
                    QString time;
                    const auto exact = [](qint64 ms) { return QString::number(double(ms) / 1000, 'f', 2); };
                    if (window.gaps) time = Text::tr("Not certain, notifications were lost");
                    else if (!first) time = Text::tr("Change without a notification");
                    else if (state.to < first->first) time = Text::tr("Before the notification");
                    else if (old->from < first->first) time = Text::tr("Up to %1 s after it, or just before").arg(exact(state.to - first->first));
                    else time = Text::tr("%1 to %2 s").arg(exact(old->from - first->first), exact(state.to - first->first));
                    delays.add({label, notified, source.name, QStringLiteral("%1 → %2").arg(source.value(*old), value), time});
                }
                old = &state;
            }
        }
        for (const auto &state : window.states) if (!state.backlight.isEmpty()) { ++backlight; break; }
        observedStates += readable;
        if (window.gaps || !window.complete) return;
        if (first && readable && !changed) {
            ++silent;
            delays.add({label, notified, QStringLiteral("—"), QStringLiteral("—"), Text::tr("Notification, no change seen")});
        }
        unannounced += !first && changed;
    };
    QMap<WmiEvent, int> observed;
    bool valid = idle.complete && idle.gaps == 0 && actions.size() >= 2;
    for (qsizetype i = 0; i < actions.size(); ++i) {
        const auto &window = actions.at(i);
        append(Text::tr("%1 · %2").arg(action).arg(i + 1), window);
        changes(Text::tr("%1 · %2").arg(action).arg(i + 1), window);
        valid &= window.complete && window.gaps == 0;
        for (auto it = window.counts.cbegin(); it != window.counts.cend(); ++it) ++observed[it.key()];
    }
    // Keys that came with every action and never on their own.
    QStringList steadyKeys;
    if (valid)
        for (auto it = actions.first().keys.cbegin(); it != actions.first().keys.cend(); ++it)
            if (!idle.keys.contains(it.key()) && std::all_of(actions.cbegin(), actions.cend(), [&](const WmiWindow &w) { return w.keys.contains(it.key()); }))
                steadyKeys << QStringLiteral("%1 (%2)").arg(it.key().second, it.key().first);
    events.title = Text::tr("Action Notifications");
    events.headers = {Text::tr("Class / bus ID"), Text::tr("Type"), Text::tr("Meaning"), Text::tr("Action windows"), Text::tr("Idle count"), Text::tr("Matching GUIDs"), Text::tr("Assessment")};
    int candidates = 0;
    for (auto it = observed.cbegin(); it != observed.cend(); ++it) {
        const auto &key = it.key();
        const int background = idle.counts.value(key);
        const auto guids = inventory.value(key.type);
        const bool candidate = valid && !guids.isEmpty() && it.value() == actions.size() && background == 0 && !elsewhere.contains(key);
        candidates += int(candidate);
        QStringList evidence;
        if (background > 0) evidence << Text::tr("Also seen while idle");
        if (elsewhere.contains(key)) evidence << Text::tr("Shared with %1").arg(elsewhere.value(key).join(QStringLiteral(", ")));
        if (it.value() != actions.size()) evidence << Text::tr("Absent from some action windows");
        if (guids.isEmpty()) evidence << Text::tr("No firmware GUID for this code");
        if (!valid) evidence << Text::tr("Capture criteria unmet");
        events.add({key.deviceClass + QStringLiteral(" / ") + key.busId, hex(key.type), meaning(key.type), QString::number(it.value()),
                    QString::number(background), guids.isEmpty() ? Text::tr("Unknown") : guids.join(QStringLiteral(", ")),
                    candidate ? Text::tr("Repeatable candidate") : evidence.join(QStringLiteral(" · "))});
    }
    advertised.title = Text::tr("Firmware Notification Inventory");
    advertised.headers = {Text::tr("Notify ID"), Text::tr("Meaning"), Text::tr("Advertised GUIDs")};
    for (auto it = inventory.cbegin(); it != inventory.cend(); ++it) advertised.add({hex(it.key()), meaning(it.key()), it.value().join(QStringLiteral(", "))});
    out.tables << summary;
    if (!events.rows.isEmpty()) out.tables << events;
    if (!sequence.rows.isEmpty()) out.tables << sequence;
    if (!delays.rows.isEmpty()) out.tables << delays;
    if (!keys.rows.isEmpty()) out.tables << keys;
    if (!occurrences.rows.isEmpty()) out.tables << occurrences;
    if (!advertised.rows.isEmpty()) out.tables << advertised;
    if (!valid) out.add(diag::Level::Unknown, Text::tr("A complete idle window and two complete action windows without capture gaps are required."),
                         Text::tr("Record a new quiet window if it contains unrelated activity. Then repeat the same action once per window."));
    else if (observed.isEmpty()) out.add(diag::Level::Info, Text::tr("No ACPI WMI notifications were observed in the action windows."),
                                         Text::tr("Check the reported profile change and whether the action works. A driver can handle a hotkey without a visible ACPI notification."));
    else out.add(diag::Level::Info, candidates ? Text::tr("Repeatable candidates: %1").arg(candidates) : Text::tr("No repeatable GUID candidate was isolated."),
                 Text::tr("Use the assessment and per-window counts to see which notifications also occur in the background."));
    if (silent) out.add(diag::Level::Info, Text::tr("A notification came, but no observed state changed, in %1 of %2 action windows.").arg(silent).arg(actions.size()),
                        Text::tr("The action may do nothing here, or change something that is not read."));
    if (unannounced) out.add(diag::Level::Info, Text::tr("A state changed without a notification in %1 of %2 action windows.").arg(unannounced).arg(actions.size()),
                             Text::tr("Something else can have changed it, or the firmware does not report it."));
    if (!steadyKeys.isEmpty())
        out.add(diag::Level::Info, Text::tr("%1 reaches the desktop as %2.").arg(action, steadyKeys.join(QStringLiteral(", "))),
                Text::tr("A desktop shortcut can use a key that arrives this way."));
    const auto &keyError = actions.isEmpty() ? idle.keyError : actions.last().keyError;
    if (!keyError.isEmpty()) out.limits << Text::tr("Key events were not read. %1").arg(keyError);
    if (observedStates && !backlight) out.limits << Text::tr("Keyboard backlight: not observed. The kernel reports no level for it.");
    out.limits << Text::tr("A matching code is a candidate. Several GUIDs may share a code, and observations do not prove what caused a notification.");
    return out;
}

}  // namespace healthtesting
