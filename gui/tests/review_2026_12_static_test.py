#!/usr/bin/env python3
"""Source wiring for the 2026-12 security and reliability review (SEC/BUG/RGB/HC items).

Static checks only: no Qt runtime fixture, no hardware. The Rust side has its own unit tests
(cargo test backup, config_diff) and the pure C++ policy has gui/tests/scenepolicy_test.cpp.
"""
from pathlib import Path

src = Path(__file__).resolve().parents[1] / 'src'
crates = Path(__file__).resolve().parents[2] / 'crates/centurion-helpers/src'
read = lambda p: p.read_text()
scenes, studio = read(src / 'scenes.cpp'), read(src / 'scenestudio.inc')
bundle, backup = read(src / 'bundle.cpp'), read(crates / 'backup.rs')


def sec01_portal_token_stays_out_of_backups():
    assert '"centurion/screen-restore-token"' in backup
    assert 'user.private = USER_CONFIG_PRIVATE' in backup          # backup staging (also the live comparison)
    restore = backup.split('pub fn config_restore_user', 1)[1].split('fn strip_scene_commands', 1)[0]
    assert 'private: USER_CONFIG_PRIVATE' in restore                # restore of an older archive
    assert 'private_user_file' in read(crates / 'backup/config_diff.rs')


def sec03_capture_effects_need_an_explicit_choice():
    assert 'ReactiveLighting::captureInput(id)' in bundle
    assert '"Import without capture effects"' in bundle
    assert 'studio.remove("effect")' in bundle


def sec04_one_command_launch_path_rechecks_ownership():
    launch = studio.split('void SceneEngine::launchCommand', 1)[1].split('void SceneEngine::enqueueHook', 1)[0]
    after_approval = launch.split('if (!ok)', 1)[1]
    assert after_approval.index('scene_generation') < after_approval.index('startDetached')
    assert 'transactionId_ != id' in after_approval
    command = scenes.split('addStep("Command"', 1)[1].split('});', 1)[0]
    assert 'launchCommand(cmd' in command and 'startDetached' not in command
    assert scenes.count('startDetached') == 0 and studio.count('startDetached') == 1


cosearch, tab = read(src / 'cosearchdialog.cpp'), read(src / 'scenestab.cpp')
live, health, sampler = read(src / 'reactivelighting.cpp'), read(src / 'healthcenter.cpp'), read(src / 'healthsampler.cpp')


def bug01_co_search_lists_only_what_a_tracked_apply_runs():
    listing = cosearch.split('void CoSearchDialog::loadSettings()', 1)[1].split('QFile f(', 1)[0]
    assert 'scenes::resolve(*draft)' in listing and 'scenes::trackable(*s)' in listing
    tracked = scenes.split('bool SceneEngine::applyTracked', 1)[1].split('\n}\n', 1)[0]
    assert 'trackable(*s)' in tracked and 'if (!whole && !restoring) return false;' in tracked
    assert 'start(whole ? *s : trackedSubset(*s));' in tracked
    start = cosearch.split('priorScene_ = scenes::activeScene();', 1)[1].split('guard_->start();', 1)[0]
    assert 'scenes::trackable(*prior)' in start      # checked before anything changes


def bug02_deferred_gpu_follows_its_trigger():
    fire = scenes.split('void SceneEngine::gpuDeferredFire()', 1)[1].split('void SceneEngine::armVerify()', 1)[0]
    assert 'deferredGpuAllowed(gpuDeferTrigger_, auto_.enabled, auto_.rulesEnabled, auto_.paused)' in fire
    assert '(!auto_.enabled || auto_.paused)' not in fire
    assert 'gpuDeferTrigger_ = trigger_;' in scenes


def bug03_thermal_control_outranks_workload():
    metrics = studio.split('void SceneEngine::acceptMetrics', 1)[1]
    assert 'scenepolicy::decide(p, {cpu, gpu, battery, load, gpuAsleep})' in metrics
    assert 'p.workloadBaseProfile = base->platformProfile' in metrics


def bug04_05_histories_are_separate():
    commit = studio.split('void SceneEngine::commitStudio', 1)[1].split('void SceneEngine::pushScene', 1)[0]
    assert 'scenepolicy::commitHistory(stack_, workloadBase_, trigger_, previous, success);' in commit
    assert 'workloadBase_.clear()' not in commit and 'stack_.clear()' not in commit
    pop = studio.split('void SceneEngine::popScene()', 1)[1].split('bool SceneEngine::policyAllowed', 1)[0]
    assert 'workloadRetry_ || stack_.isEmpty()' in pop
    assert 'applyScene(target, workload ? "workload restore" : "stack restore", stackGeneration_)' in pop


def bug06_delete_checks_dependents():
    delete = tab.split('void ScenesTab::deleteScene()', 1)[1].split('void ScenesTab::reloadAuto()', 1)[0]
    assert delete.index('scenepolicy::dependents(') < delete.index('scenes::remove(n)')
    assert 'deps.blocking.isEmpty()' in delete and 'a.rules.erase(' in delete


def bug07_rolled_back_reflects_recovery():
    assert '{"rolled_back", false}' not in scenes
    assert '{"rolled_back", recovery == QLatin1String("full")}' in scenes and '{"recovery", recovery}' in scenes


def rgb01_live_effect_result_reaches_its_transaction():
    step = scenes.split('addSoftStep("Reactive"', 1)[1].split('});', 1)[0]
    assert 'watchLiveEffect(id);' in step and 'stepDisposition_ = QStringLiteral("deferred_pending");' in step
    assert 'Q_EMIT streaming(id)' in live


def rgb02_brightness_scaling_without_reencoding():
    submit = live.split('bool ReactiveLighting::submitFrame', 1)[1].split('void ReactiveLighting::stop', 1)[0]
    assert 'lighting::scaleFrame(' in submit and 'fromHex' not in submit and 'toHex' not in submit


def rgb03_brightness_saved_with_the_effect():
    remember = live.split('void ReactiveLighting::remember', 1)[1].split('void ReactiveLighting::start', 1)[0]
    assert 'SavedBrightnessKey' in remember
    assert 'restoreStart_ ? savedBrightness_ : -1' in live


def hc01_pressure_freshness_by_valid_rows():
    # The fast check and the full history accept rows through the same pressureRow();
    # healthcenter_test compares their verdicts directly.
    fresh = health.split('bool systemPressureFresh(qint64 now)', 1)[1].split('bool systemFilesystemsFresh', 1)[0]
    assert 'pressureFresh(*contents, diagsrc::bootId(), now)' in fresh
    fast = health.split('bool pressureFresh(', 1)[1].split('bool systemPressureFresh', 1)[0]
    rows = health.split('QMap<qint64, QJsonObject> pressureRows(', 1)[1].split('bool pressureFresh(', 1)[0]
    assert 'pressureRow(contents, i, boot, now, 30)' in fast and 'pressureRow(contents, i, boot, now, 6 * 3600)' in rows


def hc02_sleep_side_off_the_gui_thread():
    sleep = sampler.split('void HealthSampler::prepareForSleep', 1)[1]
    before = sleep.split('return;', 1)[0]
    assert before.index('QThreadPool::globalInstance()->start') < before.index('healthcenter::sleepSide()')
    assert 'sleepSession_ != session' in sleep and 'suspendOffsetNs()' in sleep


CHECKS = [v for k, v in sorted(globals().items()) if k[:3] in ('sec', 'bug', 'rgb') or k[:2] == 'hc']
for check in CHECKS:
    check()
print(f'{len(CHECKS)} review checks passed')
