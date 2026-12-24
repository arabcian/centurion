#pragma once
// Read-only memory view: DDR5 SPD (JEDEC base profile) of every module, through
// legion-profile-helper {"memory": "spd"}. Works on any machine with spd5118.
#include <QDialog>

class QLabel;
class QTableWidget;
namespace pageparts { class Facts; }

class MemoryDialog : public QDialog {
    Q_OBJECT
public:
    MemoryDialog(const QString &helper, QWidget *parent = nullptr);
private:
    void load();
    void openEditor();
    QString helper_;
    QTableWidget *table_;
    QLabel *status_;
    // Experimental: the reading as tiles, and what the BIOS holds as a table of its own.
    QLabel *rate_ = nullptr, *clock_ = nullptr, *fabric_ = nullptr, *modules_ = nullptr;
    pageparts::Facts *bios_ = nullptr;
};
