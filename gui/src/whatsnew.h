#pragma once
// What's New: the recent improvements and, for an update from an older version, the approvals to renew.
// Shown once at the first start of a version other than the one that ran last, and from Home at any time.
// The text is one HTML page per language (data/whatsnew/whatsnew-<lang>.html, embedded as :/whatsnew/).
class QWidget;

namespace whatsnew {
/// True once per version change: the first start of a newer (or older) version than the one that ran last.
/// Records the running version. False for a first start with nothing set up yet (the setup wizard opens then).
bool takeVersionChange();
/// Opens the window (non-modal; an open one is raised).
void show(QWidget *parent);
}  // namespace whatsnew
