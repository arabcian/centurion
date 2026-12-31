#pragma once
// The EDID window of the display check: the captured bytes, their fields and the timings they offer.
class QString;
class QWidget;
namespace diag { struct Table; }

/// `bytes`: the captured byte rows; `connector` and `selectedOffset`: what is shown first.
void inspectEdid(QWidget *parent, const diag::Table &bytes, const QString &connector, int selectedOffset);
