#pragma once
namespace onscreen { class PollPause; }
// Lighting tab — Legion Gen10 Spectrum per-key RGB keyboard, lid logo and
// chassis accent LEDs. Edits the effect list of one controller profile
// (1–6), previews it on a drawing of the keyboard built from the controller's
// own key map, and writes it on Apply. Brightness, logo and the active
// profile apply immediately (tray and scenes use the same calls).
#include "kblayout.h"
#include "canvasviewport.h"
#include "keylight.h"
#include "lighting.h"
#include "lightingaccess.h"
#include <QPainterPath>
#include <QElapsedTimer>
#include <QSet>
#include <functional>
#include <optional>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QHBoxLayout;
class QLabel;
class LightingPages;
namespace dials { class Ring; }
class QListWidget;
class QPushButton;
class QSlider;
class QTimer;
class QToolButton;

class KeyboardView : public QWidget {
    Q_OBJECT
public:
    explicit KeyboardView(QWidget *parent = nullptr);
    void setKeyMap(const lighting::KeyMap &m);
    /// Colour per keycode (missing = dark); `animated` keys get a marker.
    void setPreview(const QHash<int, QColor> &colors, const QSet<int> &animated);
    const QSet<int> &selection() const { return sel_; }
    void setSelection(const QSet<int> &s);
    /// Where each key is drawn (its centre), 0..1 across and down the keyboard.
    QHash<int, QPointF> positions() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
    bool hasHeightForWidth() const override;
    int heightForWidth(int w) const override;
    void zoomView(double factor);
    void resetView();

Q_SIGNALS:
    void selectionChanged();

protected:
    void changeEvent(QEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    struct Cell { int code; QRectF rect; bool bar; QString label; QPainterPath shape; QRectF foot; };
    void layoutCells();
    void updateToolTip();
    void layoutMatrix();
    void layoutPhysical();
    double inset() const;        // the case around the keys (Experimental)
    void layBoard();
    void paintStudio(QPainter &p, const QRegion &dirty);
    QRectF physBounds() const;  // key units, perimeter included
    int codeAt(const QPointF &p) const;
    void touch(int code);

    lighting::KeyMap map_;
    QList<kblayout::Key> phys_;      // empty → draw the controller matrix
    QHash<int, QString> legends_;
    QList<Cell> cells_;
    keylight::Board board_;          // the drawing of the cells (Experimental)
    QHash<int, QColor> colors_;
    QSet<int> animated_, sel_;
    canvasviewport::View viewport_;
    QPointF panStart_, dragFrom_;
    bool panning_=false;
    bool dragging_ = false, dragAdd_ = true;
    int lastCode_ = 0;
    int cursor_ = 0;  // the key the arrow keys chose, 0 = none
};

class LightingTab : public QWidget {
    Q_OBJECT
public:
    explicit LightingTab(LightingAccess &access, QWidget *parent = nullptr);

    bool ready() const { return ready_; }
    bool busy() const { return busy_; }
    bool operationActive() const;
    int activeProfile() const { return active_; }
    int brightness() const { return brightness_; }
    /// The level the last choice leads to: being written or queued, else what the keyboard has.
    int brightnessTarget() const { return queuedBrightness_ >= 0 ? queuedBrightness_ : brightnessInFlight_ ? writingBrightness_ : brightness_; }
    bool logo() const { return logo_; }
    /// Immediate device changes (tray). No-ops while not ready.
    void activateProfile(int p);
    void setBrightness(int b);
    void setLightsOn(bool on);  // off = brightness 0; on = last non-zero level
    void reload(bool detectLayout = false);
    bool hasUnappliedChanges() const { return dirty(); }
    /// Another section beside the profile editor (live effects, Resource Reactive).
    void addPage(QWidget *page, const QString &key, const QString &title, const QString &subtitle);
    /// Opens the section the user had open last time.
    void restorePage();
    /// Experimental: the access line stands beside the section names.
    void setAccess(QWidget *controls);
    /// Something else (scene, tray) changed the device: re-read unless edits are pending.
    void refreshIfClean() { if (ready_ && !busy_ && !dirty()) reload(); }

Q_SIGNALS:
    void stateChanged();
    /// The keyboard refused a change (brightness, logo, profile).
    void failed(const QString &error);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private:
    onscreen::PollPause *pause_ = nullptr;
    void buildUi();
    void setBusy(bool b);
    void showStatus(const QString &msg, const char *color = nullptr);
    void showBanner(const QString &msg);
    bool applyState(const QJsonObject &j, bool requireKeyMap);
    void showZone4Preview();
    void fitToReport();
    bool sendSet(const QJsonObject &fields, const QString &what, std::function<void()> done = {});
    /// The user's brightness choice is not on the keyboard yet (dragging, being written or queued):
    /// device replies must not move the slider away from it.
    bool brightnessPending() const;
    void setLogo(bool on);
    /// The same for the logo: being written or queued.
    bool logoPending() const { return logoInFlight_ || queuedLogo_.has_value(); }
    void writePartial(int profile, const QList<lighting::Effect> &sent, const QString &error);
    void write();
    void factoryReset();
    bool confirmDiscard();
    bool dirty() const { return work_ != loaded_; }
    bool canEditEffects() const;

    // editing
    void resetEditHistory();
    void stepEditHistory(int delta);
    void refreshAll();          // list + editor + preview + budget
    void refreshList();
    void refreshEditor();
    void refreshPreview();
    void syncPreviewTimer();
    bool draftFits() const;
    void refreshBudget();
    void moveKeys(const QSet<int> &keys, int into);  // make `keys` exclusive to effect `into` (-1: drop them)
    void paintSelection(const QColor &c);
    void addEffect();
    void removeEffect();
    void shiftEffect(int delta);
    void editCurrent(const std::function<void(lighting::Effect &)> &f);
    /// Asks for a colour and hands it to `f` with the current effect, unless that effect changed while the dialog was open.
    void pickEffectColor(const QColor &initial, const std::function<void(lighting::Effect &, const QColor &)> &f);
    void rebuildColorChips();
    int current() const;
    QSet<int> zoneKeys(lighting::Zone z) const;

    LightingAccess &access_;
    lighting::KeyMap map_;
    int mapProduct_ = 0;
    QList<lighting::Effect> loaded_, work_;
    QList<QList<lighting::Effect>> editHistory_;
    int editHistoryPos_ = -1;
    int pendingSets_ = 0;
    int readRetries_ = 0;  // made since the last answer that could be used
    bool brightnessInFlight_ = false;
    int writingBrightness_ = 0;  // the level in flight
    int queuedBrightness_ = -1;  // newest choice made while one was being written
    bool logoInFlight_ = false;
    std::optional<bool> queuedLogo_;
    QPushButton *undo_ = nullptr, *redo_ = nullptr;
    int active_ = 0, editProfile_ = 0, brightness_ = 0, lastOn_ = 5;
    bool logo_ = false, ready_ = false, busy_ = false, filling_ = false;
    QColor paint_ = QColor(0xe0, 0xa4, 0x58);

    QLabel *banner_, *status_, *brightLabel_, *selLabel_, *budget_, *keysLabel_;
    QLabel *layoutNote_, *noteBalance_ = nullptr;
    QPushButton *apply_, *revert_, *reset_, *reloadBtn_, *fit_ = nullptr;
    QPushButton *detectLayout_;
    QComboBox *profile_, *legends_;
    QSlider *bright_;
    QCheckBox *logoCheck_;
    KeyboardView *kb_;
    QToolButton *paintColor_;
    QListWidget *list_;
    QGroupBox *editor_;
    QComboBox *type_, *speed_, *dir_, *cw_;
    QCheckBox *random_;
    QHBoxLayout *chips_;
    QWidget *speedRow_, *dirRow_, *cwRow_, *colorRow_;
    QTimer *brightDebounce_, *statusTimer_;
    QTimer *previewTimer_=nullptr;
    QCheckBox *animatePreview_=nullptr;
    QElapsedTimer previewClock_;
    QList<QWidget *> editParts_;  // what edits the draft; the device's own controls follow the access alone
    LightingPages *pages_ = nullptr;
    dials::Ring *memory_ = nullptr;  // Experimental: how full the controller's report is
};
