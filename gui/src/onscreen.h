#pragma once
// A minimized window's widgets stay visible to Qt (isVisible() is true), so work gated on isVisible() alone
// went on while nobody could see it. These tell whether a widget can actually be seen and call back once
// it can be seen again.
#include <QEvent>
#include <QObject>
#include <QWidget>
#include <QWindow>
#include <functional>
#include <utility>

namespace onscreen {

// Set on a window by whenShown() once it was exposed while shown: unexposed after that, the window system hides it
// (minimized, suspended). A window that was just shown is unexposed too until its first expose: that counts as seen.
inline const char *ExposedProperty = "onscreenExposed";

/// Shown, and its window neither minimized nor hidden by the window system.
inline bool visible(const QWidget *w) {
    if (!w->isVisible() || w->window()->isMinimized()) return false;
    const QWindow *handle = w->window()->windowHandle();
    return !handle || handle->isExposed() || !handle->property(ExposedProperty).toBool();
}

/// Calls `f` after `w` is shown, and each time its window is exposed again or leaves the minimized state,
/// for as long as `w` exists.
inline void whenShown(QWidget *w, std::function<void()> f) {
    struct Filter : QObject {
        QWidget *widget = nullptr;
        std::function<void()> f;
        QWindow *handle = nullptr;
        bool exposed = false, minimized = false;
        bool eventFilter(QObject *o, QEvent *e) override {
            if (o == widget && e->type() == QEvent::Show) {
                watchWindow();
                f();
            } else if (o == handle && e->type() == QEvent::Expose) {
                const bool now = handle->isExposed();
                if (now) handle->setProperty(ExposedProperty, true);
                if (now && !std::exchange(exposed, now)) f();
                exposed = now;
            }
            return false;
        }
        // The window exists once the widget has been shown.
        void watchWindow() {
            if (handle || !(handle = widget->window()->windowHandle())) return;
            exposed = handle->isExposed();
            minimized = handle->windowStates() & Qt::WindowMinimized;
            handle->installEventFilter(this);
            QObject::connect(handle, &QWindow::visibleChanged, this, [this](bool shown) {
                if (!shown) handle->setProperty(ExposedProperty, false);
            });
            QObject::connect(handle, &QWindow::windowStateChanged, this, [this](Qt::WindowState state) {
                const bool now = state == Qt::WindowMinimized;
                if (std::exchange(minimized, now) && !now) f();
            });
        }
    };
    auto *filter = new Filter;
    filter->widget = w;
    filter->f = std::move(f);
    filter->setParent(w);
    w->installEventFilter(filter);
}

} // namespace onscreen
