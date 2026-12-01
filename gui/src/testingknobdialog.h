#pragma once
#include <QDialog>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>

class QComboBox;
class QFormLayout;
class QLabel;
class QPushButton;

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

protected:
    void reject() override;

private:

    void refresh(const QString &selected = {}, const QString &confirmed = {});
    void showFields();
    void syncButtons();
    QJsonArray editedValues() const;
    void apply(bool restore);

    QString section_;
    QComboBox *target_;
    QLabel *status_;
    QLabel *hint_;
    QPushButton *apply_;
    QPushButton *undo_;
    QPushButton *refresh_;
    QFormLayout *form_;
    QList<QWidget *> inputs_;
    QJsonObject selected_;
    UndoLog &undoLog_;
    bool reading_ = false;
    bool writing_ = false;
    bool stale_ = false;
    bool allowed_ = true;
};
