#pragma once
// Back and Next only edit a draft. Finish commits preferences. Explicit backup
// and capture buttons act immediately. Service commands are copy-only.
// Skipping dismisses the first-run prompt. Home can reopen it at any time.
#include <QWizard>

class MainWindow;

class FirstRunWizard : public QWizard {
    Q_OBJECT
public:
    explicit FirstRunWizard(MainWindow *win);
    /// Opens the wizard when first_run/done is not set yet (and marks it done for an existing install).
    static void maybeShow(MainWindow *win);
    /// Opens it now (Home → Setup wizard…).
    static void showFor(MainWindow *win);
};
