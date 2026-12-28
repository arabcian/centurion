#!/usr/bin/env python3
"""Source wiring checks only; Qt behavior is covered by native CTest fixtures."""
from pathlib import Path
root=Path(__file__).resolve().parents[1]
co=(root/'src/cosearchdialog.cpp').read_text()
priv=(root/'src/privileged.cpp').read_text()
scene=(root/'src/scenes.cpp').read_text()
telemetry=(root/'src/telemetryservice.cpp').read_text()
sysinfo=(root/'src/sysinfo.cpp').read_text()
main=(root/'src/main.cpp').read_text()
window=(root/'src/mainwindow.cpp').read_text()
assert co.count('privileged::runUntilExit(privileged::helperPath("ryzen-co-helper")')==4
assert 'cpuLease_ = privileged::acquireCpuCurveLease(this);' in co
assert '}, cpuLease_);' in co
assert 'pendingStockReset_ = reason;' in co and 'requestStockReset(*reason);' in co
assert '&operations::Events::helperChanged' in co and 'QTimer::singleShot(250, this' not in co
assert 'recoveryCancelled_ = true; stop_->setEnabled(false);' in co
assert 'search_.reset(); replay_.reset();' in co
assert 'window.prepareForSignalExit()' in main and 'sn->setEnabled(false);' in main
# Nothing may wait for an answer before app.exec(): a quit signal is lost there, and the tray icon is not up yet.
start=main[main.index('installQuitSignals(app, win);'):main.index('const int rc = app.exec();')]
assert start.index('installTray(') < start.index('warnUnknownModel()') and '.exec()' not in start
warn=main[main.index('static void warnUnknownModel() {'):]
assert 'exec()' not in warn[:warn.index('\n}\n')]
assert '&operations::Events::changed, &window, finish, Qt::QueuedConnection' in main
assert '&operations::Events::changed, this, &MainWindow::sampleOperations' in window
assert '&MainWindow::operationHistoryChanged, &dialog, refresh' in window
assert 'operationObserver' not in window
assert 'if (!dialog->prepareForShutdown()) ready = false;' in window
assert 'if (resetOk && (quitting_ || suspendInterrupted_) && search_)' in co
assert 'if (!currentTrial(generation) || stopIfSuspended()) return;' in co
assert co.index('if (stopIfSuspended()) return;', co.index('void CoSearchDialog::validateFaultLog')) < co.index('!saveCrashGuard', co.index('void CoSearchDialog::validateFaultLog'))
assert 'blockingReset()' not in co
assert 'testDeadlineBootMs_ = sysinfo::presentationClock().count()' in co
assert 'sysinfo::presentationClock().count() >= testDeadlineBootMs_' in co
clock=sysinfo.split('telemetry::Tick presentationClock() {', 1)[1].split('bool PresentationReading::fresh', 1)[0]
assert 'clock_gettime(CLOCK_BOOTTIME, &ts)' in clock
assert co.index('if (recoveryCancelled_)', co.index('auto discard =')) < co.index('if (removeJournal()) after();', co.index('beginRecovery();', co.index('auto discard =')))
assert 'if (waitForExit) claims.recoveryOverride = false;' in priv
assert 'registry.finish(operation, !r.reached' in priv
assert 'privileged::runUntilExit(privileged::helperPath(name)' in scene
assert 'if (delivered >= it->deadline)' in telemetry
assert 'for (int i : w.pending)' in telemetry
assert 'CENTURION_PRIVILEGED_FIXTURE' in (root/'CMakeLists.txt').read_text()
print('PASS source wiring for terminal exit, CO cancellation, lease and telemetry deadline; not Qt execution')
