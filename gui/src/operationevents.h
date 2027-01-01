#pragma once

#include <QObject>

namespace operations {

// The GUI publishes changes at operation boundaries on the GUI thread.
class Events : public QObject {
    Q_OBJECT
Q_SIGNALS:
    void changed();
    void helperChanged();
};

inline Events &events() {
    static Events source;
    return source;
}

inline void notifyChanged() { Q_EMIT events().changed(); }

/// A page that reads again on every visit greys its controls out only when the read takes longer than this. Shorter
/// ones would flash the page each time. An operation is refused from the start all the same.
inline constexpr int QUIET_READ_MS = 1000;

} // namespace operations
