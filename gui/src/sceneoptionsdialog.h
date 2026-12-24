#pragma once
// Scene options of the Experimental interface: card, layers, devices, commands and temperature control of one scene.
// Works on a copy of the scene's "studio" object: a key that is not touched keeps its value as it was stored.
#include "scenes.h"
#include <QDialog>
#include <QHash>
#include <QPointer>

class MainWindow;
class SceneEngine;
class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QToolButton;
class QTreeWidget;
class QVBoxLayout;

class SceneOptionsDialog final : public QDialog {
    Q_OBJECT
public:
    /// Takes the options over; false (after telling why) keeps the window open.
    using Store = std::function<bool(const QJsonObject &studio, QWidget *window)>;
    /// `draft`: the scene as it stands in the editor. `display`: the last reply of `centurion-display list`, may be empty.
    SceneOptionsDialog(MainWindow *win, SceneEngine *engine, scenes::Scene draft, QJsonObject display, Store store, QWidget *parent);

    QJsonObject studio() const { return draft_.studio; }

private:
    enum Tab { Card, Layers, Devices, Actions, Adaptive, TabCount };
    /// A tab: a remark of two lines, then the fields under each other. The same places on every tab.
    QGridLayout *page(const QString &name, const QString &about);
    /// A field with its label and the line under it, which says what is wrong or worth knowing. Returns that line.
    QLabel *row(QGridLayout *grid, const QString &label, QWidget *field);
    QComboBox *choice(const QString &key, const QList<std::pair<QString, QString>> &values);
    void buildCard();
    void buildLayers();
    void buildDevices();
    void buildActions();
    void buildAdaptive();
    void drawCard();
    void setOrder(const QStringList &order);
    void showOrder();
    void showResult();
    void showTemperatures();
    /// Changes one option; an undefined or empty value removes it.
    void put(const QString &key, const QJsonValue &value);
    void check();
    void accept() override;

    MainWindow *win_;
    SceneEngine *engine_;
    scenes::Scene draft_;
    const QJsonObject original_, display_;
    const Store store_;
    const bool locked_;
    QTabWidget *tabs_;
    QPushButton *ok_;

    QLabel *picture_ = nullptr;
    QList<QToolButton *> icons_, tones_;
    QToolButton *own_ = nullptr;

    QStringList order_;  // the parent, then the layers
    QVBoxLayout *rows_ = nullptr;
    QList<QWidget *> rowWidgets_;
    QPushButton *add_ = nullptr;
    QLabel *layersProblem_ = nullptr;
    QTreeWidget *result_ = nullptr;

    QLineEdit *modeEdit_ = nullptr;
    QLabel *modeNote_ = nullptr;
    QHash<QString, QLabel *> commandNotes_;

    QLabel *works_ = nullptr, *cpuNow_ = nullptr, *gpuNow_ = nullptr;
};
