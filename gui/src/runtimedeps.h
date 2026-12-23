#pragma once
// Whether the things Centurion uses at run time are on this system: libraries, kernel drivers and tools.
// Reads files only (the linker cache, /sys/module, modules.dep, PATH): starts no program, loads no library
// and wakes no device. The list follows install.sh ("Runtime dependencies") and README.md ("Requirements").
#include <QList>
#include <QString>

namespace runtimedeps {

enum class Need { Required, Recommended, Optional };

struct Dependency {
    QString name;
    Need need = Need::Optional;
    QString glyph;    // glyphs.h
    QString purpose;  // what Centurion uses it for
    QString found;    // where it is, or its version; empty: not found
    bool relevant = true;  // false: for hardware this machine does not have
    bool installed() const { return !found.isEmpty(); }
};

/// Every dependency, required ones first.
QList<Dependency> scan();

/// Path of a shared library of this program's word size from the linker cache (`cache`: its bytes); empty when absent.
QString libraryInCache(const QByteArray &cache, const QString &soname);
/// True when `modules` (modules.dep or modules.builtin) lists the kernel module; - and _ are the same.
bool listsModule(const QByteArray &modules, const QString &module);

}  // namespace runtimedeps
