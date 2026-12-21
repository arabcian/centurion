#pragma once
// What's New: the recent improvements and, for an update from an older version, the approvals to renew.
// Shown at each start until "Don't show again" is checked for this version, and from Home at any time.
// The text is one HTML page per language (data/whatsnew/whatsnew-<lang>.html, embedded as :/whatsnew/).
class QWidget;

namespace whatsnew {
/// True once per version change: the first start of a newer (or older) version than the one that ran last.
/// Records the running version. False for a first start with nothing set up yet (the setup wizard opens then).
bool takeVersionChange();
/// This version's notes are to be shown at start-up: "Don't show again" has not been checked for this
/// version, and this is not a first start with nothing set up yet. Call after takeVersionChange().
bool pending();
/// Opens the window (non-modal; an open one is raised). With `offerHide`, a "Don't show again" box
/// that, when checked, ends pending().
void show(QWidget *parent, bool offerHide = false);
}  // namespace whatsnew
