#pragma once
// The Copilot key: the keyboard itself sends Meta+Shift+F23. Current keymaps (xkeyboard-config) turn that F23
// into XF86Assistant or XF86TouchpadOff, which Qt / KDE cannot bind with these modifiers (KDE bug 502639).
// A user keymap file keeps the key plain F23 for every layout; Wayland compositors read it at login.
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QString>

namespace copilotkey {

inline constexpr char SEQUENCE[] = "Meta+Shift+F23";
inline constexpr char RULE[] = "! model = symbols\n  * = +centurion_copilot(f23)\n";

enum class Keymap { Ready, Missing, OtherRules };   // OtherRules: the user has their own rules file, left alone

inline QString rulesFile(const QString &xkbDir) { return xkbDir + QStringLiteral("/rules/evdev"); }
inline QString symbolsFile(const QString &xkbDir) { return xkbDir + QStringLiteral("/symbols/centurion_copilot"); }

/// `xkbDir`: ~/.config/xkb.
inline Keymap keymap(const QString &xkbDir) {
    QFile f(rulesFile(xkbDir));
    if (!f.exists()) return Keymap::Missing;
    if (!f.open(QIODevice::ReadOnly)) return Keymap::OtherRules;
    const QByteArray rules = f.readAll();
    // Another tool's override for this key is as good as ours.
    if (!rules.contains("(f23)")) return Keymap::OtherRules;
    return rules.contains("centurion_copilot(f23)") && !QFile::exists(symbolsFile(xkbDir)) ? Keymap::Missing : Keymap::Ready;
}

inline bool install(const QString &xkbDir, QString *error) {
    const auto write = [error](const QString &path, const QByteArray &data) {
        QSaveFile f(path);
        if (QDir().mkpath(QFileInfo(path).path()) && f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit()) return true;
        *error = path + QStringLiteral(": ") + f.errorString();
        return false;
    };
    return write(symbolsFile(xkbDir),
                 "// Written by Centurion: the Copilot key stays F23, so a shortcut can use Meta+Shift+F23.\n"
                 "// To undo: delete this file and the centurion_copilot rule in ../rules/evdev, then log in again.\n"
                 "default partial xkb_symbols \"f23\" {\n"
                 "    key <FK23> { type[Group1] = \"ONE_LEVEL\", symbols[Group1] = [ F23 ] };\n"
                 "};\n")
        // Never replaces a rules file; the symbols alone change nothing.
        && (QFile::exists(rulesFile(xkbDir))
            || write(rulesFile(xkbDir), QByteArray("// Written by Centurion: the system's rules plus the Copilot key.\n! include %S/evdev\n\n") + RULE));
}

}  // namespace copilotkey
