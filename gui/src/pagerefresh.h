#pragma once
#include <QEvent>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <utility>

// Observe real visibility, including a remembered child of a hidden stack.
// Run after Qt completes the navigation and coalesce requests in the same turn.
// Only explicitly registered read-only refresh callbacks are invoked.
class PageRefresh final : public QObject {
public:
    PageRefresh(QWidget *page, QObject *owner, std::function<void()> refresh,
                std::function<void()> entered = {})
        : QObject(owner), page_(page), refresh_(std::move(refresh)), entered_(std::move(entered)) {
        page->installEventFilter(this);
    }
    void request() {
        if (queued_) return;
        queued_ = true;
        QTimer::singleShot(0, this, [this] {
            queued_ = false;
            if (!page_ || !page_->isVisible()) return;
            if (std::exchange(enterPending_, false) && entered_) entered_();
            refresh_();
        });
    }
protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == page_ && event->type() == QEvent::Show) {
            enterPending_ = true;
            request();
        }
        return false;
    }
private:
    QPointer<QWidget> page_;
    std::function<void()> refresh_, entered_;
    bool queued_ = false, enterPending_ = false;
};
