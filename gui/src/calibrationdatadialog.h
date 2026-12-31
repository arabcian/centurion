#pragma once
// "Calibration Data": what a calibration signature holds, one tab per kind of record. It only reads, and can copy the
// file to the home folder.
class QString;
class QWidget;

namespace calibrationdata {

/// Shows the signature at `path`; `live`: the one in use.
void show(QWidget *parent, const QString &path, bool live);

} // namespace calibrationdata
