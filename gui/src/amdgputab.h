#pragma once
namespace onscreen { class PollPause; }
namespace privileged { struct Result; }
// AMD GPU tab — overclock, undervolt and efficiency tuning for amdgpu cards
// (discrete Radeon or the CPU's integrated graphics). The form is built from
// what the driver reports for the selected card, so every generation gets
// only the controls it really has:
//   per-state table (Polaris/Vega10) · V/F curve (Vega20/Navi1x) ·
//   min/max clocks + voltage offset (Navi2x/RDNA3/APUs) · clock offset (RDNA4) ·
//   voltage offset alone (some mobile RDNA2)
// plus performance level, power profile, power limit and PMFW fan settings.
// Writes go through amdgpu-helper; every Apply is a trial that reverts to
// the previous settings unless confirmed before the helper deadline.
#include "amdgpu.h"
#include <functional>
#include <QJsonObject>
#include <QVariantMap>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QFrame;
class QFile;
class QGridLayout;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QTimer;
class QVBoxLayout;

class AmdGpuTab : public QWidget {
    Q_OBJECT
public:
    explicit AmdGpuTab(QWidget *parent = nullptr);
    bool operationActive() const;
    static bool present() { return !amdgpu::cards().isEmpty(); }
    QStringList savedProfileNames() const;
    using SceneCallback = std::function<void(bool, const QString &)>;
    void applySceneProfile(const QString &name, SceneCallback done);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private Q_SLOTS:
    void ppdPropertiesChanged(const QString &interface, const QVariantMap &changed, const QStringList &invalidated);

private:
    onscreen::PollPause *pause_ = nullptr;
    using Pair = QPair<QSpinBox *, QSpinBox *>;
    const amdgpu::Card *card() const;
    void selectCard(int i);
    void rebuildForm();
    void showHardware();
    void refreshHardware();
    void restoreDraft();
    void syncPerfLevel();
    QJsonObject settingsOf(const amdgpu::Snapshot &s) const;
    QJsonObject collect() const;
    void fill(const QJsonObject &s);
    void updateBanner();
    void pollLive();
    void showReadings(const amdgpu::Live *l);
    void toggleRecording();
    void stopRecording();
    void recordSample(const amdgpu::Card &card, const amdgpu::Live *sample, qint64 bootTime);
    void frequencyOverview();
    void processVram();
    void refreshPpd();
    void completePpdRead(const QString &owner, const QVariantMap &properties, const QString &error);
    void togglePpdDpm();
    void updatePpdButton();

    void apply(const QJsonObject &settings);
    void resetCard();
    void updateTrialCountdown();
    void endTrial(bool keep, bool nextStep = false, bool resume = false);
    void enterRecovery(const privileged::Result &r);
    void undervoltStep();
    void applyPreset(int which);

    void reloadProfiles();
    void saveProfile();
    void loadProfile();
    void deleteProfile();

    void setBusy(bool b);
    void status(const QString &msg, const char *color = nullptr);

    QList<amdgpu::Card> cards_;
    amdgpu::Snapshot snap_;
    QJsonObject shown_;  // the form as last filled from the driver: what differs from it is the user's draft
    QJsonObject draft_;  // edits set aside while an undervolt step runs without them
    amdgpu::Live lastLive_;
    QString lastLiveTime_;
    qint64 lastLiveBootMs_ = -1;
    SceneCallback sceneCallback_;
    void completeScene(bool ok, const QString &detail);
    QString trialId_;
    qint64 trialDeadlineMs_ = -1;
    // The helper could not restore every field of the trial: Revert retries, Reset to stock abandons it.
    bool trialRecovery_ = false;

    QComboBox *cardCombo_, *presetCombo_, *profileCombo_;
    QLabel *kindLabel_, *banner_, *live_, *status_, *stableLabel_;
    QList<QLabel *> readings_;  // in the order of READINGS
    QVBoxLayout *formHost_;
    QWidget *form_ = nullptr;
    QFrame *trialBar_;
    QLabel *trialLabel_;
    QPushButton *recordButton_;
    QFile *recording_ = nullptr;
    bool recordingJson_ = false;
    QPushButton *applyBtn_, *resetBtn_, *uvBtn_, *keep_, *keepResume_, *loadBtn_, *saveBtn_, *deleteBtn_;
    QTimer *liveTimer_, *trialTimer_;
    QLabel *ppdLabel_;
    QPushButton *ppdButton_;
    QString ppdOwner_;
    std::optional<bool> ppdDpmEnabled_;
    std::optional<bool> ppdExpected_;
    QString ppdExpectedOwner_;
    bool ppdReading_ = false;
    bool ppdChanging_ = false;
    bool ppdRefreshPending_ = false;
    bool busy_ = false;
    bool vramPending_ = false;
    bool dpmPending_ = false; // at most one read worker, including after dialog closure

    // Form (null when the card lacks the control)
    QComboBox *perf_ = nullptr, *profile_ = nullptr;
    QSlider *capSlider_ = nullptr;
    QSpinBox *cap_ = nullptr, *sclkMin_ = nullptr, *sclkMax_ = nullptr, *mclkMin_ = nullptr,
             *mclkMax_ = nullptr, *sclkOffset_ = nullptr, *voltOffset_ = nullptr;
    QList<Pair> curve_, sclkStates_, mclkStates_, fanCurve_;
    QMap<QString, QSpinBox *> fan_;
    QCheckBox *zeroRpm_ = nullptr;
};
