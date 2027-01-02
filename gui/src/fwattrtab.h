#pragma once
// Firmware Attributes tab — port of fwattr_tab.py.
// One slider/spinbox per /sys/class/firmware-attributes/*/attributes/*
// entry, ranges taken from the driver itself; writes via fwattr-helper.
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPointer>
#include <QWidget>
#include <functional>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QTimer;
class QSlider;
class QSpinBox;
namespace privileged { struct Result; }
namespace limitui { class LimitRow; class BudgetCard; }

struct FwAttr {
    QString device, name, path, displayName;
    QString capturedAt; // last successful value read, not a live sample
    int current = 0, def = 0, min = 0, max = 0, step = 1;
    bool ranged = true;
    bool readOnly = false;       // status / identity attribute, or one whose write is a hardware action
    // Unranged attributes the kernel refuses to write through sysfs, handled
    // instead through the Lenovo WMI method via acpi_call (legion-gpu-helper).
    QString wmiKey;              // helper knob key; empty = normal sysfs attribute
    int wmiMin = 0, wmiMax = 0;  // range used for these (none from firmware)
    QList<int> wmiAllowed;       // the only values this firmware accepts (ascending); empty = the whole range
    int lowest() const { return wmiAllowed.contains(0) ? 0 : 1; }  // 0 only where the helper lists it
    bool viaWmi() const { return !wmiKey.isEmpty(); }
};

/// Shown, never written, not even by a scene (centurion_helpers::FW_READ_ONLY).
bool readOnlyAttr(const QString &name);

class FwattrTab : public QWidget {
    Q_OBJECT
public:
    /// A firmware-attributes device with attributes, or the GameZone WMAE interface.
    static bool present();
    explicit FwattrTab(QWidget *parent = nullptr);
    bool operationActive() const { return busy_ || wmiReading_ || ocBusy_ || ocReading_; }
    static QList<FwAttr> discover();
    /// Values of the WMI-only GPU knobs as last read back from the EC, or
    /// empty when they have not been read this session (sysfs is stale for them).
    QMap<QString, int> wmiValues() const;

public Q_SLOTS:
    void refreshLockState();
    void rebuild();
    void refreshOnEntry();  // reads the values again while the page is shown; unsaved ones stay

private:
    struct Row {
        FwAttr info;
        QSlider *slider;
        QSpinBox *spin;
        QPushButton *apply = nullptr;
        QPushButton *def = nullptr;
        QLabel *baselineNote = nullptr;
        limitui::LimitRow *line = nullptr;  // Experimental: the row it stands in
        QWidget *scale = nullptr;           // Experimental: the figures under the slider
        bool wmiKnown = false, wmiWritable = false;
    };
    bool confirmChanges(const QList<int> &indices);
    void applyRow(int index);
    void applyAll();
    void applySysfs(const QList<int> &changed, const QJsonArray &items, const QList<int> &wmiChanged);  // then the WMI rows
    void applyWmi(const QList<int> &indices, const QJsonArray &undo = {});  // write WMI-handled rows via legion-gpu-helper
    QJsonObject wmiRequest(const QString &op, const QList<int> &indices) const;
    static QString wmiFailure(const privileged::Result &r);
    void offerSysfsUndo(const QJsonArray &undo, const QString &reason);
    void readWmi(const QJsonObject &requested = {});  // refresh their true values (WMAE get); compares them with `requested`
    void showUnknown(const Row &r, const QString &note, const QString &tip);
    void refreshDefault(const Row &r, bool writable);
    void setBusy(bool busy);
    void showStatus(const QString &msg, int timeoutMs = 3000);
    int snapped(const Row &r) const;
    static bool touched(const Row &r);
    int planned(const Row &r) const;

    // Firmware CPU OC (BIOS, next boot): read with every rebuild(), written through legion-firmware-helper.
    void readOc();
    void showOc(const privileged::Result &r);
    void refreshOc();
    void applyOc();
    void switchOc(bool on);
    void setOcBusy(bool busy);
    QWidget *oc_ = nullptr;
    QList<std::pair<QString, QSpinBox *>> ocSpins_;
    QPushButton *ocApply_ = nullptr;
    QCheckBox *ocSwitch_ = nullptr;
    QLabel *ocNote_ = nullptr;
    QMap<QString, int> ocDrafts_;
    QString ocCheck_;  // last next-boot report
    QJsonObject ocShown_;  // the answer the OC strip was drawn from
    bool ocBusy_ = false, ocReading_ = false;

    QPlainTextEdit *comparison_;
    QList<Row> rows_;
    QLabel *banner_, *status_;
    QStackedWidget *profileState_;  // the banner while the profile is not Custom, else a quiet line
    // CPU PL1 tau, read-only row in the CPU box (legion-gpu-helper status "pl1_tau_s").
    QPointer<QLabel> tauLabel_;
    QPointer<QSlider> tauSlider_;
    QPointer<QSpinBox> tauSpin_;
    QPointer<QLabel> tauNote_;
    QPointer<limitui::LimitRow> tauLine_;  // Experimental: the row around them
    struct Summary { QString device; QPointer<limitui::BudgetCard> card; };
    QList<Summary> summaries_;  // Experimental: the power budget between the two sides of a device's page
    void discardDrafts();       // every row back to the value the firmware has; nothing is written
    void refreshDrafts();       // Experimental: differences, unsaved marks and the power budget
    QLabel *waiting_ = nullptr, *waitingCount_ = nullptr;  // Experimental: what is set but not applied
    QPushButton *discard_ = nullptr, *compare_ = nullptr;
    int tauSeconds_ = 0;  // last value read (0 = none); rebuild() shows it before the next read
    void showTau();
    QPushButton *applyAll_, *rescan_;
    QTabWidget *tabs_;
    QTimer *statusTimer_;
    bool locked_ = false, busy_ = false, wmiReady_ = false;
    bool wmiReading_ = false;
    bool entryRefreshPending_ = false;
    QMap<QString, int> entryWmiDrafts_;
    bool refreshInPlace();
    QList<FwAttr> drawnFrom_;  // what rebuild() found
    bool confirming_ = false;  // the question before a write is open: the values it names stay
    bool waitForRead(const std::function<void()> &then);
    std::function<void()> afterRead_;
    bool powerSourcesPending_ = false;
    quint64 rowsRevision_ = 0;
    bool wmiStale_ = true;  // WMI rows not read since the last rebuild/apply
    void showEvent(QShowEvent *e) override;
};
