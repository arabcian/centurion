#pragma once
// NVIDIA → Driver options: discover installed nvidia / nvidia-drm module
// options (modprobe.d), retaining reviewed validators for known parameters. Reads `tune-helper {"op":"nvreg_describe"}`
// unprivileged; Apply writes only the options the user changed into Centurion's own
// modprobe.d file through pkexec.
#include <QDialog>
#include <QJsonObject>
#include <QList>

class QCheckBox;
class QComboBox;
class QFileSystemWatcher;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;

class NvRegDialog : public QDialog {
    Q_OBJECT
    friend struct NvRegDialogTestAccess;  // gui/tests/nvregdialog_test.cpp
public:
    explicit NvRegDialog(QWidget *parent = nullptr);

private:
    struct Row {
        QString module, name, kind, original;
        QString value() const;
        bool changed() const { return kind != QLatin1String("readonly") && value() != original; }
        bool reviewed = false;
        QComboBox *combo = nullptr;
        QLineEdit *edit = nullptr;
        QLabel *running = nullptr, *others = nullptr;
    };
    void load(bool keepEdits = true);
    void watchConfig();
    void finishLoad();
    void build(const QJsonObject &d);
    void syncApply();
    void apply();

    QGridLayout *grid_;
    QLabel *info_, *status_;
    QCheckBox *unreviewed_;
    QPushButton *apply_, *refresh_;
    QFileSystemWatcher *watch_;
    QTimer *reload_;
    bool busy_ = false, reloadPending_ = false, canApply_ = false;
    QList<Row> rows_;
};
