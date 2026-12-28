#pragma once
#include <QElapsedTimer>
#include <QEvent>
#include <QPointer>
#include <QResizeEvent>
#include <QScrollArea>

/// A page can be taller in the width it has without the scroll bar than beside it: its cards stand in another order there.
/// Then the bar would come and go without end, inside one resize, until the stack is used up. Here it stays once the width
/// has gone back and forth, until the area gets another size.
class SteadyBar final : public QObject {
public:
    explicit SteadyBar(QScrollArea *area) : QObject(area), area_(area) { area->installEventFilter(this); }
protected:
    bool eventFilter(QObject *o, QEvent *e) override {
        if (e->type() != QEvent::Resize) return false;
        if (o == area_) {
            if (QWidget *page = area_->widget(); page && page != page_) {
                page_ = page;
                page->installEventFilter(this);  // after the area's own, so it is asked before it
            }
            turns_ = way_ = 0;
            if (held_) {
                held_ = false;
                area_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
            }
            return false;
        }
        const auto *resize = static_cast<QResizeEvent *>(e);
        const int way = resize->size().width() - resize->oldSize().width();
        if (o != page_ || !way || held_ || area_->verticalScrollBarPolicy() != Qt::ScrollBarAsNeeded) return false;
        // Somebody who opens and closes a part of the page is slower than this.
        if (!since_.isValid() || since_.restart() > 300) turns_ = 0;
        if (!since_.isValid()) since_.start();
        if ((way > 0) != (way_ > 0) && ++turns_ > 4) {
            held_ = true;
            area_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        }
        way_ = way;
        return false;
    }
private:
    QScrollArea *area_;
    QPointer<QWidget> page_;
    QElapsedTimer since_;
    int turns_ = 0, way_ = 0;
    bool held_ = false;
};

/// Gives every scroll area of the program a steady bar, before it is laid out for the first time.
class SteadyBars final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject *o, QEvent *e) override {
        if (e->type() != QEvent::Polish || !o->isWidgetType()) return false;
        auto *area = qobject_cast<QScrollArea *>(o);
        if (area && area->widgetResizable() && !area->property("steadyBar").toBool()) {
            area->setProperty("steadyBar", true);
            new SteadyBar(area);
        }
        return false;
    }
};
