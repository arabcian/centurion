#pragma once
// Every dialog: its last size, never larger than the screen, and never so small that its texts and keys are cut.

#include <QBoxLayout>
#include <QDialog>
#include <QEvent>
#include <QMessageBox>
#include <QScreen>
#include <QSettings>

#include <algorithm>

class DialogSizes final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        const auto type = event->type();
        if (type == QEvent::LayoutRequest) {
            if (auto *dialog = qobject_cast<QDialog *>(object); dialog && dialog->property(LEAST).isValid()) hold(dialog);
            return false;
        }
        if ((type != QEvent::Show && type != QEvent::Hide) || event->spontaneous()) return false;
        auto *dialog = qobject_cast<QDialog *>(object);
        if (!dialog || !dialog->isWindow() || qobject_cast<QMessageBox *>(dialog)
            || dialog->windowFlags().testFlag(Qt::MSWindowsFixedSizeDialogHint)
            || (dialog->minimumWidth() == dialog->maximumWidth()
                && dialog->minimumHeight() == dialog->maximumHeight())) return false;

        if (type == QEvent::Show) widen(dialog);
        // Plain QDialogs have stable object names. Custom dialog classes can use their class name.
        const QString id = dialog->objectName().isEmpty() ? QString::fromLatin1(dialog->metaObject()->className())
                                                        : dialog->objectName();
        if (id == QLatin1String("QDialog")) { if (type == QEvent::Show) dialog->resize(dialog->size().boundedTo(room(dialog))); return false; }
        const QString key = QStringLiteral("ui/dialog_sizes/") + id;
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
        if (type == QEvent::Show) {
            const QSize saved = settings.value(key).toSize();
            if (saved.isValid() && !saved.isEmpty()) {
                dialog->resize(saved);
            }
            dialog->resize(dialog->size().boundedTo(room(dialog)));
        } else {
            const QSize size = dialog->isMaximized() || dialog->isMinimized() || dialog->isFullScreen()
                ? dialog->normalGeometry().size() : dialog->size();
            if (size.isValid() && !size.isEmpty()) settings.setValue(key, size);
        }
        return false;
    }

private:
    static constexpr const char *LEAST = "leastHeight";  ///< the least height set here, -1 for none
    static constexpr const char *OWN = "leastHeightOwn";  ///< the one the dialog set itself

    static QSize room(const QDialog *dialog) {
        const QScreen *screen = dialog->parentWidget() ? dialog->parentWidget()->screen() : dialog->screen();
        return screen ? screen->availableGeometry().size() : QSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    }
    /// A line of about 56 letters at least: names that are asked for and texts that wrap need it. It goes into the layout,
    /// so a dialog with a larger minimum of its own keeps that.
    static void widen(QDialog *dialog) {
        auto *column = qobject_cast<QBoxLayout *>(dialog->layout());
        const bool asks = column && column->sizeConstraint() == QLayout::SetMinAndMaxSize;  // QInputDialog
        if (dialog->property(LEAST).isValid() || !column || (!asks && column->sizeConstraint() != QLayout::SetDefaultConstraint)
            || dialog->windowFlags().testFlag(Qt::FramelessWindowHint)) return;
        dialog->ensurePolished();
        if (column->direction() == QBoxLayout::TopToBottom)
            column->addStrut(std::min(56 * dialog->fontMetrics().averageCharWidth(), room(dialog).width() - 80));
        dialog->setProperty(LEAST, asks ? -1 : 0);
        column->activate();
        hold(dialog);
    }
    /// A layout asks for a window as low as if its texts did not wrap. Here they count with the lines they take.
    static void hold(QDialog *dialog) {
        const QLayout *page = dialog->layout();
        const int before = dialog->property(LEAST).toInt(), set = dialog->minimumHeight();
        if (before < 0 || !page || !page->hasHeightForWidth()) return;
        const int plain = page->totalMinimumSize().height();
        if (set != before && set > plain) dialog->setProperty(OWN, set);  // the dialog asks for it itself
        const int lines = page->totalMinimumHeightForWidth(std::max(dialog->minimumWidth(), page->totalMinimumSize().width()));
        const int tall = std::min(std::max({dialog->property(OWN).toInt(), plain, lines}), room(dialog).height() - 40);
        if (tall == set) return;
        dialog->setProperty(LEAST, tall);
        dialog->setMinimumHeight(tall);
    }
};
