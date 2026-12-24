#pragma once
// How often a page that is on screen reads its live values. Chosen in Preferences on Home, in steps of 0.1 s.
// Only for display: alerts, history, scenes and safety checks keep their own fixed intervals.
#include <QList>
#include <QPointer>
#include <QSettings>
#include <QString>
#include <QTimer>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>

namespace refreshrate {

enum class Group { Home, Processor, Graphics };
// The root helpers that stream the processor readings accept 0.5 to 10 s as well.
inline constexpr int MIN_MS = 500, MAX_MS = 10000, STEP_MS = 100;
inline constexpr int HOME_MS = 2000;

namespace detail {
inline QString key(Group group) {
    static constexpr const char *KEYS[] = {"ui/refresh_home_ms", "ui/refresh_processor_ms", "ui/refresh_graphics_ms"};
    return QString::fromLatin1(KEYS[std::size_t(group)]);
}
inline QSettings settings() { return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")); }
// 0: never chosen, every page keeps its own standard. Atomic: the sensor cache asks from worker threads.
inline std::atomic<int> &saved(Group group) {
    static std::array<std::atomic<int>, 3> values = [] {
        const auto read = [s = settings()](Group g) {
            const int ms = s.value(key(g), 0).toInt();
            return ms > 0 ? std::clamp(ms, MIN_MS, MAX_MS) : 0;
        };
        return std::array<std::atomic<int>, 3>{read(Group::Home), read(Group::Processor), read(Group::Graphics)};
    }();
    return values[std::size_t(group)];
}
struct Follower { QPointer<QTimer> timer; Group group; };
inline QList<Follower> &followers() { static QList<Follower> list; return list; }
}  // namespace detail

inline int ms(Group group, int standard) {
    const int chosen = detail::saved(group).load();
    return chosen ? chosen : standard;
}

/// GUI thread. The timer gets the interval now and after every change; it is never started here, so a page
/// that paused its timer stays paused.
inline void follow(QTimer *timer, Group group, int standard) {
    timer->setInterval(ms(group, standard));
    auto &list = detail::followers();
    list.removeIf([](const detail::Follower &f) { return !f.timer; });
    list.append({timer, group});
}

inline bool save(Group group, int wanted) {
    const int value = std::clamp(wanted, MIN_MS, MAX_MS);
    auto s = detail::settings();
    s.setValue(detail::key(group), value);
    s.sync();
    if (s.status() != QSettings::NoError) return false;
    detail::saved(group) = value;
    for (const auto &f : std::as_const(detail::followers()))
        if (f.timer && f.group == group) f.timer->setInterval(value);
    return true;
}

}  // namespace refreshrate
