#pragma once
// Optimizations → Boot options: read-only advisor for settings that only
// exist on the kernel command line. Shows what the running system already
// has, explains each option, and builds copyable command-line additions. It never writes to the
// bootloader: GRUB, systemd-boot, UKIs and a built-in CONFIG_CMDLINE all
// differ, and a wrong edit there costs a rescue boot.
#include <QWidget>
#include <functional>

class QCheckBox;
class QLabel;
class QPlainTextEdit;

class BootAdvisor : public QWidget {
    Q_OBJECT
public:
    explicit BootAdvisor(QWidget *parent = nullptr);

protected:
    void showEvent(QShowEvent *e) override;

private:
    struct Item {
        QString group;
        QString text;           // e.g. amd_pstate=active
        QString why;
        bool suggest;           // ticked by default when not yet set
        bool caution;           // trade-off worth a warning colour
        std::function<bool()> applicable;
        std::function<int()> state;   // 1 = already in effect, 0 = not set, -1 = unknown
        QString excl;           // items sharing a key are mutually exclusive (ticking one unticks the others)
        QCheckBox *box = nullptr;
        QLabel *status = nullptr;
    };
    void refresh();
    void updateOutput();
    QList<Item> items_;
    QLabel *cmdline_ = nullptr;
    QPlainTextEdit *cmdOut_ = nullptr;
    bool primed_ = false;  // suggested defaults are set once; later refreshes keep the user's choices
};
