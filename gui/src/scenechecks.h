#pragma once
// What can be said about saved scenes and rules before anything is applied, in words for the screen. One place for the
// rules window, Scene options and the health report. No hardware writes.
#include "scenes.h"

namespace scenechecks {

/// A setting of scenes::settings() and its value as they read on screen.
QString label(const QString &key);
QString value(const QString &key, const QJsonValue &v);
/// The keys in the order of the Scenes page.
QStringList ordered(const QStringList &keys);

struct Note {
    bool error = false;  // the rule cannot be saved like this
    QString text;
};

/// What the notes on the rules depend on besides the rules.
struct Machine {
    QStringList profiles;             // platform profiles offered here
    QSet<QString> waiting;            // scenes with values that were never applied by hand
    std::optional<scenes::Scene> base;  // resolved scene a rule would return to now; without it nothing is said about the return
    bool gameMode = true;             // gamemoded is installed
};

/// The earlier rule that always wins over rule `index`; -1 = none.
int coveredBy(const QList<scenes::Rule> &rules, int index);
/// The notes on each rule. A scene "profile:<name>" is one that saving creates.
QList<QList<Note>> rules(const QList<scenes::Rule> &rules, const Machine &machine);
/// Settings of `rule` that stay as they are after a return to `base`, because `base` does not set them. Both resolved.
QStringList staysAfter(const scenes::Scene &rule, const scenes::Scene &base);

}  // namespace scenechecks
