#pragma once
// Health → Curve Stability → CO Search Presets: the user's own sets of stress tests that CO Search runs as its
// verification (cotestpreset.h). Every change is saved at once. Nothing is tested here.
#include "cotestpreset.h"

#include <QWidget>

class QCheckBox;
class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTreeWidget;

class CoTestPresetPage : public QWidget {
    Q_OBJECT
public:
    explicit CoTestPresetPage(QWidget *parent = nullptr);

private:
    void create(bool copy);
    void removePreset();
    void rename();
    void addStep();
    void removeStep();
    void moveStep(int by);
    /// Saves the list; on failure the page shows what the file holds.
    void store();
    void fillPresets();
    void fillSteps(int select);
    void showStep();
    void edit();  ///< the fields of the chosen step or the rounds changed
    void updateState();
    void readCapabilities();
    int current() const;
    int step() const;

    QList<cotest::Preset> presets_;
    int cores_ = 1;
    bool filling_ = false;
    QTreeWidget *list_, *steps_;
    QGroupBox *editor_;
    QLineEdit *name_;
    QComboBox *load_, *mode_;
    QSpinBox *minutes_, *rounds_;
    QCheckBox *transitions_;
    QLabel *total_, *note_;
    QPushButton *new_, *copy_, *delete_, *add_, *removeStep_, *up_, *down_;
};
