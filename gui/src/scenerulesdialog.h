#pragma once
// "Automatic app and game rules" of the Experimental interface: one card per rule, the apps to pick from as they run,
// and what each rule does right now. Classic keeps the table in ScenesTab::editRules().
#include "scenechecks.h"

#include <QDialog>
#include <QIcon>
#include <functional>

class MainWindow;
class QAction;
class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QPushButton;
class QToolButton;
class QVBoxLayout;

class SceneRulesDialog final : public QDialog {
    Q_OBJECT
public:
    using Store = std::function<bool(const scenes::Auto &, QString *)>;
    SceneRulesDialog(MainWindow *win, SceneEngine *engine, Store store, QWidget *parent);
    ~SceneRulesDialog() override;

    /// The rules as they stand in the window.
    QList<scenes::Rule> rules() const;

private:
    struct Row {
        QFrame *card = nullptr;
        QLabel *number = nullptr, *status = nullptr, *notes = nullptr;
        QComboBox *when = nullptr, *app = nullptr, *scene = nullptr;
        QAction *picture = nullptr;
        QToolButton *up = nullptr, *down = nullptr;
        bool shortened = false;
        scenes::Rule rule() const;
    };
    /// An installed app by the process name it runs under.
    struct App { QString name, icon; };
    void add(const scenes::Rule &rule, int kind);
    void remove(Row *row);
    void move(Row *row, int by);
    void renumber();
    void check();        // notes, Save
    void look();         // what runs now
    void showMatches();
    void showStatus();
    void fillApps(Row *row);
    void accept() override;

    MainWindow *win_;
    SceneEngine *engine_;
    const Store store_;
    scenechecks::Machine machine_;
    QHash<QString, App> apps_;
    QList<Row *> rows_;
    std::optional<QSet<QString>> processes_, games_;
    QCheckBox *enable_;
    QLabel *state_, *dot_, *problem_, *empty_;
    QPushButton *add_, *save_;
    QVBoxLayout *list_;
};
