#pragma once
// What the program was doing when it crashed, written by the crash itself to crash.txt in the state directory. Nothing
// is sent anywhere. Qt's own frames appear as library + offset, which is enough to look them up later.
#include <QSize>
#include <QString>

namespace crashlog {

/// Starts recording into `dir`/crash.txt; the report of an earlier crash moves to crash-last.txt first. Call it once, from the
/// main thread, and only in the copy that owns the instance lock. False where nothing can be recorded.
bool install(const QString &dir);

/// The page and the window size that go into the report.
void setPage(const QString &page);
void setWindow(const QSize &size);

}  // namespace crashlog
