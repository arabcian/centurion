#pragma once

#include <QString>

namespace presetstorage {

inline QString label(const QString &name) {
    return QStringLiteral("✓  ") + name;
}

} // namespace presetstorage
