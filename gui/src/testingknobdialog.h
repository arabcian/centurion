#pragma once
#include <QDialog>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QPushButton;
class QPlainTextEdit;

class TestingKnobDialog : public QDialog {
    Q_OBJECT
public:
    struct Undo {
        QJsonArray original;
        QJsonArray applied;
        QJsonObject aspmOriginal;
        QJsonObject aspmApplied;
    };
    using UndoLog = QHash<QString, Undo>;
    TestingKnobDialog(const QString &section, UndoLog &undoLog, QWidget *parent);
    void revoke();
    bool operationActive() const { return writing_; }

Q_SIGNALS:
    /// A driver option was written to Centurion's modprobe file ("" = no override).
    void nvidiaSaved(const QString &name, const QString &old, const QString &saved);

protected:
    void reject() override;

private:

    void refresh(const QString &selected = {}, const QString &confirmed = {});
    void showFields();
    void syncButtons();
    QJsonArray editedValues() const;
    void apply(bool restore);
    void showPcieChange(const QJsonObject &operation);
    void showAspmChange(const QJsonObject &before, const QJsonObject &after);

    QString section_;
    QComboBox *target_;
    QLabel *status_;
    QLabel *hint_;
    QPushButton *apply_;
    QPushButton *undo_;
    QPushButton *refresh_;
    QFormLayout *form_;
    QCheckBox *observeTrace_ = nullptr;
    QPushButton *detailsButton_ = nullptr;
    QPlainTextEdit *details_ = nullptr;
    QList<QWidget *> inputs_;
    QJsonObject selected_;
    UndoLog &undoLog_;
    bool reading_ = false;
    bool writing_ = false;
    bool stale_ = false;
    bool allowed_ = true;
};
