#pragma once
// What's New: the recent improvements and, for an update from an older version, the approvals to renew.
// Shown at each start until "Don't show again" is checked for this version, and from Home at any time.
// The text is one HTML page per language (data/whatsnew/whatsnew-<lang>.html, embedded as :/whatsnew/).
#include <functional>

class QWidget;

namespace whatsnew {
/// Records the running version and reports whether its preset approval review is still pending.
bool approvalReviewPending();
void approvalReviewShown();
/// This version's notes are to be shown at start-up: "Don't show again" has not been checked for this
/// version, and this is not a first start with nothing set up yet. Call after approvalReviewPending().
bool pending();
/// Opens the window (non-modal; an open one is raised). With `offerHide`, a "Don't show again" box
/// that, when checked, ends pending(). `openApprovals` adds the button for the list of what waits for approval.
void show(QWidget *parent, bool offerHide = false, std::function<void()> openApprovals = {});
}  // namespace whatsnew
