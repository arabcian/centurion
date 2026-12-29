#pragma once
// Lighting tab for the 4-zone RGB keyboard (Legion 5 / 5 Pro / LOQ / IdeaPad
// Gaming generations before per-key Spectrum; ITE 048D:C9xx, 33-byte report).
// The controller is write-only, so the tab shows what it last applied (kept in
// ~/.config/centurion/zone4.ini) and changes nothing until Apply.
#include <QColor>
#include <QJsonObject>
#include <QWidget>
#include <array>

class QComboBox;
class LightingAccess;
class Zone4Canvas;
class QLabel;
class QGridLayout;
class QPushButton;

class Zone4Tab : public QWidget {
    Q_OBJECT
public:
    explicit Zone4Tab(LightingAccess &access, QWidget *parent = nullptr);

    /// The settings shown are not the ones last applied (or loaded).
    bool hasUnappliedChanges() const { return draft() != applied_; }
    bool operationActive() const { return busy_; }

protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    void reflowZones();
    void load();
    bool save() const;  // false: the settings file could not be written
    void syncEnabled();
    void paintZone(int i);
    void editZone(int i);
    void apply(bool off);
    void setBusy(bool busy);
    QJsonObject draft() const;  // the settings shown, as the helper takes them

    LightingAccess &access_;
    std::array<QColor, 4> colors_{QColor("#ffffff"), QColor("#ffffff"), QColor("#ffffff"), QColor("#ffffff")};
    std::array<QPushButton *, 4> zone_{};
    QGridLayout *zonesLayout_=nullptr;
    Zone4Canvas *canvas_=nullptr;
    QWidget *canvasHost_=nullptr;
    int zoneColumns_=0;
    QComboBox *effect_ = nullptr, *speed_ = nullptr, *brightness_ = nullptr, *direction_ = nullptr;
    QLabel *speedLabel_ = nullptr, *directionLabel_ = nullptr, *zonesLabel_ = nullptr, *status_ = nullptr;
    QPushButton *apply_ = nullptr, *off_ = nullptr;
    QJsonObject applied_;
    bool busy_ = false;
};
