#pragma once
// What's New: what the last week brought, headed by what the user has to do after the update.
// Shown at each start until "Don't show again" is checked for this version, and from Home at any time.
// The text is one HTML page per language (data/whatsnew/whatsnew-<lang>.html, embedded as :/whatsnew/).
#include <QString>
#include <functional>

class QWidget;
namespace presetapprovals { struct Report; }

namespace whatsnew {
/// Where the keys of the "Important" box lead; every one is needed.
struct Actions {
    std::function<void()> openApprovals, changePin;
    std::function<void(const QString &page)> openPage;
};
/// Records the running version. True when its notes are to be shown at start-up: "Don't show again" has not been checked
/// for this version, and this is not a first start with nothing set up yet. Call it once per start.
bool pending();
/// Opens the window (non-modal; an open one is raised). With `offerHide`, a "Don't show again" box that, when checked,
/// ends pending(). The box above the notes says "Checking…" until setApprovals().
void show(QWidget *parent, const Actions &actions, bool offerHide = false);
/// Tells the open window, if there is one, what waits for approval.
void setApprovals(QWidget *parent, const presetapprovals::Report &report);
}  // namespace whatsnew
