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

} // namespace operations
