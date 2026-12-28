#pragma once
// The Lighting page's sections: a row of equal-width segment buttons (title and one line of what the
// section is for) over the section itself. The last section shown is remembered in gui.ini.
#include <QWidget>

class QButtonGroup;
class QHBoxLayout;
class QStackedWidget;
class QListWidget;

class LightingPages : public QWidget {
    Q_OBJECT
public:
    static QListWidget *effectList();
    static QWidget *side(QWidget *top, QWidget *foot);
    static QPixmap colorDisc(const QColor &color);
    explicit LightingPages(QWidget *parent = nullptr);
    /// Adds a section; `key` names it in gui.ini so a reordered list still opens the same one.
    void addPage(QWidget *page, const QString &key, const QString &title, const QString &subtitle);
    int count() const;
    void setCurrent(int index);
    int current() const;
    /// Opens the section saved last (the first one when none was saved).
    void restore();
    /// Experimental: what stands left and right of the section names, which keep the exact middle.
    void setWings(QWidget *left, QWidget *right);

private:
    QHBoxLayout *bar_, *wings_[2] = {};
    QButtonGroup *buttons_;
    QStackedWidget *stack_;
    QStringList keys_;
};
