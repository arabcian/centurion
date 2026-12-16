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


CHECKS = [v for k, v in sorted(globals().items()) if k[:3] in ('sec', 'bug', 'rgb') or k[:2] == 'hc']
for check in CHECKS:
    check()
print(f'{len(CHECKS)} review checks passed')
