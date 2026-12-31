#pragma once
// The presets that come with Centurion.
#include <QJsonObject>
#include <QStringList>

// `vendor`: "amd" / "intel" = only listed on that CPU vendor, nullptr = everywhere.
struct Builtin { const char *vendor, *name, *summary, *json; };

/// The built-in preset of that name; nullptr when there is none for this CPU.
const Builtin *builtin(const QString &name);
/// As a preset file holds it, with its summary.
QJsonObject builtinObject(const Builtin &b);
/// The names of those for this CPU, in the order of the table.
QStringList builtinNames();
