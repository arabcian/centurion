#pragma once
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTimer;
class QVBoxLayout;
class QWidget;
class PageRefresh;
class CpuInventoryView;

// Two views, one set of explicitly selected profile targets. Live snapshots
// are never profile data and a refresh must never overwrite a loaded target.
class RyzenAdvanced final : public QObject {
    Q_OBJECT
public:
    using Reply = std::function<void(QJsonObject, QString)>;
    using Run = std::function<void(QJsonObject, Reply)>;
    RyzenAdvanced(QTabWidget *tabs, QVBoxLayout *outer, const QString &driver, Run run, std::function<bool()> busy,
                  std::function<quint64()> session, std::function<QString()> readMode = {}, bool merged = false);
    static bool allowed(const QString &requested, const QString &actual);
    static bool keyAllowed(const QString &mode, const QString &key);
    static bool knownTargets(const QJsonObject &saved);
    static QJsonObject forMode(const QString &mode, const QJsonObject &saved);
    static QString customHint();
    void setMode(const QString &mode);
    void load(const QJsonObject &values, bool offsets);
    QJsonObject targets() const { return selected_; }
    bool includeOffsets() const;
    bool active() const { return applying_ || !id_.isEmpty(); }
    void profileApplied(const QString &message);
    void contextChanged();
    void retryPending();
Q_SIGNALS:
    void activityChanged();

private:
    struct Field {
        QCheckBox *use;
        QList<QSpinBox *> edits;
        QList<QLabel *> live;
        QLabel *range;
        QJsonObject snapshot{};
        bool valid = false;
        QWidget *bar = nullptr;  // merged: live and target within the trial range
    };
    void addField(const QString &key, Field field);
    void render(const QString &key);
    void refresh();
    void say(const QString &text);  // the status line
    void readCapabilities();
    void readPage();
    void startTrial();
    void decide(bool keep);
    void readFeature(QStringList keys, QStringList errors, quint64 revision);
    QStringList features() const;  // what the shown page reads, in this order
    void invalidate();
    bool updateMode(const QString &mode);
    QTabWidget *tabs_;
    QWidget *curves_, *limits_, *footer_;  // merged: one page, curves_ == limits_
    QWidget *shaperGrid_ = nullptr;        // merged: greyed out while the processor does not offer Curve Shaper
    QLabel *shaperNote_ = nullptr;
    CpuInventoryView *capabilities_ = nullptr;  // merged: always open
    bool capabilitiesRead_ = false, capabilitiesPending_ = false;  // a trial cannot start beside the read
    QComboBox *combo_;
    QCheckBox *offsets_, *approve_;
    QPushButton *read_, *test_, *keep_, *undo_, *clear_;
    QLabel *status_, *summary_, *modeNote_;
    QTimer *timer_;
    QMap<QString, Field> fields_;
    QJsonObject selected_;
    Run run_;
    std::function<bool()> busy_;
    std::function<quint64()> session_;
    std::function<QString()> readMode_;
    const bool merged_;
    PageRefresh *activation_ = nullptr;
    QString mode_, id_, trialMode_, afterRead_, keepFailure_;
    bool reading_ = false, queued_ = false, pendingBusy_ = false, applying_ = false, canKeep_ = false;
    quint64 revision_ = 0, trialRevision_ = 0;
    qint64 deadline_ = 0;
};
