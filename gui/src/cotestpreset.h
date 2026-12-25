#pragma once
// Test presets for CO Search: named sets of stress tests, put together under Health → Curve Stability, that CO Search
// runs as its verification instead of the built-in 30 minutes. No widgets here (tests/costrategy_test.cpp).
//
// Every step has its own length in minutes and the whole set can be repeated, so the length of the verification is the
// user's choice. A per-core step shares its minutes among the cores under test.
//
// File: ~/.config/centurion/co-test-presets.json, {"version": 1, "presets": [...]}. A search keeps its own copy of the
// preset in its journal: editing or deleting a preset never changes a search that is running or waits to resume.
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <optional>

namespace cotest {

inline constexpr int MAX_STEPS = 12, MAX_STEP_MINUTES = 240, MAX_ROUNDS = 20, MAX_PRESETS = 64;

struct Step {
    QString load = QStringLiteral("co");  // a load of cpustress::allLoads()
    bool perCore = true;                  // one core after the other, else every core at once
    int minutes = 10;                     // the whole step, not each core
    bool transitions = false;             // idle / load pauses in the last third; "co" and "hop" have their own
    bool operator==(const Step &) const = default;
};

struct Preset {
    QString name;
    int rounds = 1;
    QList<Step> steps;
    bool valid() const;
    bool operator==(const Preset &) const = default;
};

/// One centurion-cpustress run.
struct Run {
    QStringList args;
    int seconds = 0;
};
/// The runs of a preset on these cores (the first CPU of each). Core switching needs two cores and is left out for one.
QList<Run> runs(const Preset &preset, const QList<int> &cpus);
/// Length of runs() with `cores` cores under test.
int seconds(const Preset &preset, int cores);
/// "45 min", "1 h 20 min".
QString duration(int seconds);

bool ownSchedule(const QString &load);  ///< takes no transitions: "co", "hop"
bool validName(const QString &name);

QJsonObject toJson(const Preset &preset);
std::optional<Preset> fromJson(const QJsonObject &o);

QString file();
QList<Preset> load();
std::optional<Preset> find(const QString &name);
/// Replaces the whole list. False when it could not be written.
bool save(const QList<Preset> &presets);
/// What a new preset starts with: the parts of the built-in verification, 30 minutes.
QList<Step> starter();

/// Tells the lists in other windows that the saved presets changed.
class Events : public QObject {
    Q_OBJECT
Q_SIGNALS:
    void changed();
};
Events &events();

} // namespace cotest
