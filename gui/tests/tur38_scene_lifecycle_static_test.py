#!/usr/bin/env python3
"""Source wiring only, not a Qt runtime fixture or hardware test."""
from pathlib import Path
src=Path(__file__).resolve().parents[1]/'src'
co=(src/'cosearchdialog.cpp').read_text()
sc=(src/'scenes.cpp').read_text()
li=(src/'lighting.cpp').read_text()
pr=(src/'privileged.cpp').read_text()
header=(src/'cosearchdialog.h').read_text()
assert 'return finalizing_ || running_' in header
assert 'if (running_ || cpuLease_ || finalizing_)' in co
restore=co.split('auto restoreScene = [this, finishRestoration]',1)[1]
assert 'applyTracked(priorScene_, cpuLease_' in restore
assert 'releaseCpuLease();' not in restore
assert 'if (!alive) return;' in restore
assert 'outcome == QStringLiteral("returned_unverified")' in restore
assert 'if (!done || !cpuLease || operationActive()' in sc
assert 'applyCpuProfile(c.name, true, done, trackedCpuLease_)' in sc  # Intel
assert 'applyCpuProfile(c.name, true, done, trackedCpuLease_, mode)' in sc  # Ryzen
advanced = sc.split('const auto afterOffsets =',1)[1].split('if (!hasOffsets) { afterOffsets',1)[0]
assert advanced.index('!RyzenAdvanced::allowed(requestedMode,mode)') < advanced.index('ryzenAdvancedRequest(mode, targets)')
assert advanced.index('RyzenAdvanced::forMode(mode, advanced)') < advanced.index('if (targets.isEmpty())') < advanced.index('ryzenAdvancedRequest(mode, targets)')
assert 'ryzenAdvancedRequest(mode, advanced)' not in advanced
assert '{"mode", mode}, {"target", targets}' in sc.split('static QJsonObject ryzenAdvancedRequest(',1)[1].split('\n}\n',1)[0]
assert 'QStringLiteral("not_needed")' in advanced and 'request["approve"] = false;' in advanced
assert '},{},cpuLease);' in advanced
assert '}, {}, trackedCpuLease_);' in sc
assert 'auto tracked = std::exchange(trackedDone_, {});' in sc
finish=sc.split('void SceneEngine::finish()',1)[1].split('void SceneEngine::gpuDeferredFire()',1)[0]
assert finish.index('Q_EMIT finished(current_, ok_, log_);') < finish.index('if (tracked) tracked(outcomeReceipt, ok_);') < finish.index('busy_ = false;')
next_step=sc.split('void SceneEngine::next()',1)[1].split('void SceneEngine::finish()',1)[0]
completion=next_step.split('step.apply([this, step,',1)[1]
assert 'std::exchange(*completed,true)' in completion  # one completion per step
assert 'generation!=transactionId_' in completion  # stale transaction ignored
assert 'ok_ &= ok;' in completion
assert '&SceneEngine::next' in completion
assert 'steps_.clear()' not in completion and 'rollback' not in completion
unknown = sc.split('if (unknown) {',1)[1].split('}',1)[0]
assert 'incomplete_ = true;' in unknown and 'stepDisposition_ = QStringLiteral("partial");' in unknown
assert 'eff.isEmpty() || eff == p' not in sc
assert 'r.json.value("effective").toString(old)' not in sc
assert 'privileged::run(' not in sc
assert 'RECOVER-GAME-SCENE' in sc  # orphan recovery uses the same lock as PRE/POST
assert 'runUntilExit(const QString &helper, const QByteArray &payload' in pr
assert 'if (waitForExit) claims.recoveryOverride = false;' in pr
assert 'QStringLiteral("--request")' in li
assert 'if (guard && sessionValid() && proc->state() == QProcess::Running) send();' in li
assert 'QObject::connect(proc, &QProcess::finished' in li
on_timeout=li.split('QObject::connect(timer, &QTimer::timeout',1)[1].split('QObject::connect(proc, &QProcess::errorOccurred',1)[0]
assert 'finish(' not in on_timeout and 'proc->kill();' in on_timeout
assert 'if (!state->failure.isEmpty()) r.error = state->failure;' in li
assert 'reply.value("ok").isBool()' in li
shutdown=co.split('bool CoSearchDialog::prepareForShutdown()',1)[1].split('void CoSearchDialog::reject()',1)[0]
assert 'if (!quitting_)' in shutdown and 'if (operationActive()) cancel();' in shutdown
assert 'return !operationActive();' in shutdown
assert 'blockingReset()' not in co
print('PASS: T38 Scene/CO terminal callback, explicit lease, honest partial result and lighting exit source wiring (not Qt execution)')
