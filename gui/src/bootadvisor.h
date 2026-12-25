#pragma once
// Optimizations → Boot options: read-only advisor for settings that only
// exist on the kernel command line. Shows what the running system already
// has, explains each option, and builds copyable command-line additions. It never writes to the
// bootloader: GRUB, systemd-boot, UKIs and a built-in CONFIG_CMDLINE all
// differ, and a wrong edit there costs a rescue boot.
#include <QPointer>
#include <QWidget>
#include <functional>
#include <optional>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
namespace knobs { class Row; }

class BootAdvisor : public QWidget {
    Q_OBJECT
public:
    explicit BootAdvisor(QWidget *parent = nullptr);

    // Experimental: the options are one list of rows; the panel beside it says the rest.
    struct Choice { QString name, why, state; bool caution = false; };
    std::optional<Choice> chosen() const;  ///< the option whose row was pressed
    static QString running();              ///< the command line of this boot
    QString addition() const;              ///< what the switches make; empty when there is nothing to add
    void inspectService();
Q_SIGNALS:
    void changed();
    void picked();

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
        QPointer<knobs::Row> row{};  // Experimental instead of the label
    };
    void refresh();
    void updateOutput();
    void arrangeStudio();
    void untickOthers(const QString &key, const QCheckBox *self);
    QList<Item> items_;
    QLabel *cmdline_ = nullptr;
    QPlainTextEdit *cmdOut_ = nullptr;
    int chosen_ = -1;      // of items_
    QString addition_;
    bool primed_ = false;  // suggested defaults are set once; later refreshes keep the user's choices
};
