#!/usr/bin/env python3
"""Source wiring for the review of experimental@98a6bee (findings 02, 03, 05, 13, 14, 15).

Static checks only: the SceneEngine and the curve tabs need the whole GUI and real helpers. The
behaviour has runtime tests where a seam exists: gui/tests/trialbar_test.cpp (01, 04),
coolingpage_test.cpp (08), hometab_test.cpp (16, 17), healthcenter_test.cpp (18), and the Rust
unit tests (05, 06, 07, 09-12, 19-23).
"""
from pathlib import Path

src = Path(__file__).resolve().parents[1] / 'src'
read = lambda name: (src / name).read_text()
scenes, mainwindow = read('scenes.cpp'), read('mainwindow.cpp')
nvidia, intel = read('nvidiatab.cpp'), read('inteltab.cpp')


def body(text, start, end):
    return text.split(start, 1)[1].split(end, 1)[0]


def f02_a_scene_never_ends_or_overwrites_a_running_trial():
    # The engine's own start no longer cancels trials; only an external scene (already written) does.
    assert 'connect(scenes_, &SceneEngine::started, this, endTrials)' not in mainwindow
    assert 'connect(scenes_, &SceneEngine::activeSceneChanged' in mainwindow
    gpu = body(scenes, 'addStep("GPU curve"', 'helper("nvcurve-root-helper", {{"op", "apply_named_profile"}')
    assert 'win_->nvidia()->trialActive()' in gpu and 'stepDisposition_ = QStringLiteral("skipped")' in gpu
    deferred = body(scenes, 'the NVIDIA tab is still busy after waiting', '++deferredInFlight_')
    assert 'trialActive()' in deferred
    cpu = body(scenes, 'addStep("CPU undervolt"', 'applyCpuProfile(c.name')
    assert cpu.index('win_->intel()->trialActive()') < cpu.index('intel-uv-helper')


def f03_a_stale_revert_never_resets_a_newer_write():
    revert = body(intel, 'void IntelTab::revertTrial(quint64 id)', '\n}\n')
    assert revert.index('id != trialId_') < revert.index('busy_')
    assert '[this, id] { revertTrial(id); }' in revert
    # NVIDIA: the root worker reverts; the tab only reads the result of its own trial (audit NV-01/39).
    revert = body(nvidia, 'void NvidiaTab::revertTrial(quint64 id)', '\n}\n')
    assert 'if (id == trialId_) checkTrialResult(id);' in revert and 'resetCurve' not in revert
    helper = (src.parents[1] / 'crates/nvcurve/src/trial.rs').read_text()
    assert 'if v["request_id"]!=id || v["owner"]!=caller()?' in helper
    # A reset keeps the trial until it is confirmed (a cancelled password prompt or a failure keeps the revert).
    reset = body(nvidia, 'void NvidiaTab::resetCurveImpl(bool fromTrial', 'void NvidiaTab::vramLock()')
    assert reset.index('if (!ok) {') < reset.index('trial_->cancel()')
    failed = body(reset, 'if (!ok) {', '\n        }\n')
    assert 'trial_->arm(' not in failed and failed.rstrip().endswith('return;')  # no blind retry
    run_op = body(intel, 'void IntelTab::runOp(', 'void IntelTab::readStatus()')
    assert 'if (op == QLatin1String("reset")) trial_->cancel();\n    setBusy(true);' not in run_op
    assert 'r.ok() && op == QLatin1String("reset")) { ++trialId_; trial_->cancel(); }' in run_op


def f05_released_vram_lock_is_cleared_from_the_draft():
    reset = body(nvidia, 'void NvidiaTab::resetCurveImpl(bool fromTrial', 'void NvidiaTab::vramLock()')
    assert 'if (fromTrial) clearReleasedLocks(reply);' in reset
    released = body(nvidia, 'bool nvidiaLockReleased(', '\n}\n')
    assert '"components"' in released and '"mem_lock"' in released


def f13_a_waiting_automatic_request_is_evaluated_again():
    wait = body(scenes, 'if (!lockWait_.isValid()) {', 'if (writeLock->fd >= 0)')
    assert 'LOCK_WAIT_MAX_MS' in wait and 'runQueued()' in wait
    automatic = body(wait, 'if (automatic) {', 'nextAuto_ = automatic;')
    assert 'auto_.paused' in automatic and '!pending_.isEmpty() && !pendingAuto_' in automatic
    assert 'applyForSource(*ac_' in automatic and 'start(s, expectedGeneration)' not in automatic


def f14_a_blocked_source_change_is_applied_afterwards():
    apply = body(scenes, 'void SceneEngine::applyForSource(', 'deferred_ = false;\n    const QString n')
    assert 'sourcePending_ = true' in apply.split('if (loginAfterCalibration_) return;', 1)[0]
    catch = body(scenes, 'void SceneEngine::catchUpSource()', 'void SceneEngine::runQueued()')
    assert 'onAc()' in catch and 'applyForSource(*now' in catch
    # 48h review 8: the catch-up goes through the normal poll/debounce path, never straight from a tick.
    assert 'candidateClock_.elapsed() < (*now ? DEBOUNCE_TO_AC_MS : DEBOUNCE_TO_BATTERY_MS)' in catch
    assert catch.index('candidateClock_.elapsed()') < catch.index('sourcePending_ = false;\n    applyForSource')
    assert 'QTimer::singleShot(0, this, [this] { pollPower(false); });' in scenes
    assert 'if (timerTick) catchUpSource();' not in scenes
    poll = body(scenes, 'void SceneEngine::pollPower(bool timerTick)', 'void SceneEngine::catchUpSource()')
    assert 'if (sourcePending_) { candidate_.reset(); debounce_->stop(); return; }' in poll  # unreadable keeps the pending flag
    assert 'if (*now == *ac_ && !sourcePending_)' in poll
    assert 'if (*now == *ac_) { catchUpSource(); return; }' in poll
    assert 'if (!autoApply_) sourcePending_ = false;' in scenes          # a manual pick is not overwritten


def f15_flap_hold_applies_to_every_automatic_trigger():
    apply = body(scenes, 'void SceneEngine::applyForSource(', 'deferred_ = false;\n    const QString n')
    assert 'if (onAc && flapHold_) onAc = false;' in apply


CHECKS = [v for k, v in sorted(globals().items()) if k[0] == 'f' and k[1:3].isdigit()]
for check in CHECKS:
    check()
print(f'{len(CHECKS)} review 98a6bee checks passed')
