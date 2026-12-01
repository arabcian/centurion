#pragma once
// NVIDIA → Driver options: discover installed nvidia / nvidia-drm module
// options (modprobe.d), retaining reviewed validators for known parameters. Reads `tune-helper {"op":"nvreg_describe"}`
// unprivileged; Apply writes Centurion's own modprobe.d file through pkexec.
#include <QDialog>
#include <QJsonObject>
#include <QList>

class QComboBox;
class QFileSystemWatcher;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;

class NvRegDialog : public QDialog {
    Q_OBJECT
public:
    explicit NvRegDialog(QWidget *parent = nullptr);

private:
    struct Row {
        QString module, name, kind, original;
        QString value() const;
        bool reviewed = false;
        QComboBox *combo = nullptr;
        QLineEdit *edit = nullptr;
        QLabel *running = nullptr, *others = nullptr;
    };
    void load(bool keepEdits = true);
    void watchConfig();
    void finishLoad();
    void build(const QJsonObject &d);
    void apply();

    QGridLayout *grid_;
    QLabel *info_, *status_;
    QPushButton *apply_, *refresh_;
    QFileSystemWatcher *watch_;
    QTimer *reload_;
    bool busy_ = false, reloadPending_ = false;
    QList<Row> rows_;
};
