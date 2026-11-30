#pragma once

#include <QDialog>
#include <QEvent>
#include <QMessageBox>
#include <QScreen>
#include <QSettings>

class DialogSizes final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        const auto type = event->type();
        if ((type != QEvent::Show && type != QEvent::Hide) || event->spontaneous()) return false;
        auto *dialog = qobject_cast<QDialog *>(object);
        if (!dialog || !dialog->isWindow() || qobject_cast<QMessageBox *>(dialog)
            || dialog->windowFlags().testFlag(Qt::MSWindowsFixedSizeDialogHint)
            || (dialog->minimumWidth() == dialog->maximumWidth()
                && dialog->minimumHeight() == dialog->maximumHeight())) return false;

        // Plain QDialogs have stable object names. Custom dialog classes can use their class name.
        const QString id = dialog->objectName().isEmpty() ? QString::fromLatin1(dialog->metaObject()->className())
                                                        : dialog->objectName();
        if (id == QLatin1String("QDialog")) return false;
        const QString key = QStringLiteral("ui/dialog_sizes/") + id;
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
        if (type == QEvent::Show) {
            const QSize saved = settings.value(key).toSize();
            if (saved.isValid() && !saved.isEmpty()) {
                const QScreen *screen = dialog->parentWidget() ? dialog->parentWidget()->screen() : dialog->screen();
                dialog->resize(screen ? saved.boundedTo(screen->availableGeometry().size()) : saved);
            }
        } else {
            const QSize size = dialog->isMaximized() || dialog->isMinimized() || dialog->isFullScreen()
                ? dialog->normalGeometry().size() : dialog->size();
            if (size.isValid() && !size.isEmpty()) settings.setValue(key, size);
        }
        return false;
    }
};
