#pragma once
// A minimized window's widgets stay visible to Qt (isVisible() is true), so work gated on isVisible() alone
// went on while nobody could see it. These tell whether a widget can actually be seen and call back once
// it can be seen again.
#include <QEvent>
#include <QObject>
#include <QPointer>
#include <QWidget>
#include <QWindow>
#include <functional>
#include <utility>

namespace onscreen {

// Set on a window by whenShown() once it was exposed while shown: unexposed after that, the window system hides it
// (minimized, suspended). A window that was just shown is unexposed too until its first expose: that counts as seen.
inline const char *ExposedProperty = "onscreenExposed";

/// The window of `w` is neither minimized nor hidden by the window system. Says nothing about `w` itself.
inline bool windowSeen(const QWidget *w) {
    if (w->window()->isMinimized()) return false;
    const QWindow *handle = w->window()->windowHandle();
    return !handle || handle->isExposed() || !handle->property(ExposedProperty).toBool();
}

/// Shown, and its window neither minimized nor hidden by the window system.
inline bool visible(const QWidget *w) { return w->isVisible() && windowSeen(w); }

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

/// Stops a page's polling while its window is minimized or hidden by the window system. On X11 Qt sends the page a
/// hideEvent for that; on Wayland it does not, the window is only no longer exposed. Ask skip() first in every poll slot. `pause` runs once, `resume` once the window is seen again.
/// A real hide of the page is left to its own hideEvent and showEvent.
class PollPause final : public QObject {
public:
    PollPause(QWidget *page, std::function<void()> pause, std::function<void()> resume)
        : QObject(page), page_(page), pause_(std::move(pause)), resume_(std::move(resume)) {
        page->installEventFilter(this);
    }
    /// True when nobody can see the window: read nothing and return.
    bool skip() {
        watchWindow();
        if (windowSeen(page_)) return false;
        if (!std::exchange(paused_, true)) pause_();
        return true;
    }

protected:
    bool eventFilter(QObject *o, QEvent *e) override {
        if (o == page_ && e->type() == QEvent::Hide) paused_ = false;  // showEvent starts the page again
        if (o == handle_ && e->type() == QEvent::Hide) handle_->setProperty(ExposedProperty, false);
        if (o == handle_ && (e->type() == QEvent::Expose || e->type() == QEvent::WindowStateChange)) {
            if (handle_->isExposed()) handle_->setProperty(ExposedProperty, true);
            // Queued: the widget's own window state is updated after its window got the event.
            QMetaObject::invokeMethod(this, [this] {
                if (paused_ && windowSeen(page_)) { paused_ = false; resume_(); }
            }, Qt::QueuedConnection);
        }
        return false;
    }

private:
    void watchWindow() {
        QWindow *now = page_->window()->windowHandle();
        if (now == handle_) return;
        if (handle_) handle_->removeEventFilter(this);
        if (!(handle_ = now)) return;
        if (now->isExposed()) now->setProperty(ExposedProperty, true);
        now->installEventFilter(this);
    }
    QWidget *page_;
    QPointer<QWindow> handle_;
    std::function<void()> pause_, resume_;
    bool paused_ = false;
};

} // namespace onscreen
