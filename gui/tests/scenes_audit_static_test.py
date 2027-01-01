#!/usr/bin/env python3
"""Source wiring for the 2026-12-22 Scenes audit (SCENES_HATA_DENETIMI_2026-12-22_TR.md in docs/archive.tar.xz).

sceneengine_test.cpp, scenepolicy_test.cpp and the centurion-gamemode unit tests run the behaviour; these checks
also hold the order and wiring they rely on. Static checks: no Qt, no hardware.
"""
import re
from pathlib import Path

from sourcebody import whole

src = Path(__file__).resolve().parents[1] / 'src'
scenes, tab, studio, editor = (whole(src / n) for n in
                               ('scenes.cpp', 'scenestab.cpp', 'scenestudio.inc', 'scenestudioeditor.inc'))


def body(text, start, end='\n}\n'):
    return text.split(start, 1)[1].split(end, 1)[0]


def sc17_cpu_and_gpu_limits_are_separate_requests():
    assert 'out.cpu = scenepolicy::withoutGpuLimits(wmi);' in body(scenes, 'static FirmwareLimits firmwareLimits(')
    step = body(scenes, 'const auto &cpu = limits.cpu, &gpu = limits.gpu;', '\n        };\n')
    assert 'wmiLimitsRequest(cpu)' in step and 'wmiLimitsRequest(gpu)' in step
    assert 'nvidiaUnavailableReason' not in step.split('if (cpu.isEmpty())', 1)[1]


def sc20_late_live_effect_failure_is_recorded():
    watch = body(scenes, 'void SceneEngine::endLiveWatch(')
    assert re.search(r'if \(!running\) \{\s*saveDeferred\(id, liveScene_, QStringLiteral\("Reactive"\)', watch)
    assert 'markPublishedScenePartial(id)' in watch
    assert 'startsWith(QLatin1String("deferred_"))' in (src / 'sceneevents.cpp').read_text()


def sc21_lighting_failure_keeps_the_profile_check():
    finish = body(scenes, 'void SceneEngine::finish()')
    assert finish.index('bool hardwareOk = ok_;') < finish.index('ok_ = ok_ && !lightingFailed_;')
    assert 'if (hardwareOk && published' in finish


def sc22_workload_rule_says_when_it_cannot_run():
    assert 'gpu_busy_percent' in body(studio, 'bool scenes::gpuLoadReadable()')
    options = whole(src / 'sceneoptionsdialog.cpp')
    assert 'say(note, scenes::gpuLoadReadable()' in options and 'Has no effect here: no GPU' in options


def sc23_preview_shows_read_only_limits_and_recovery():
    preview = body(scenes, 'QStringList SceneEngine::preview(')
    assert 'a->readOnly' in preview and 'studio.value("recover")' in preview
    assert 'studio.value("recover")' in body(scenes, 'QList<QStringList> SceneEngine::orderedPreview(')


def sc24_extreme_offset_is_asked_before_the_scene_lock():
    apply = body(scenes, '\nvoid SceneEngine::applyScene(')
    assert apply.index('ryzen::confirmExtreme(') < apply.rindex('start(*s, expectedGeneration);')
    assert '!asked && !ryzen::confirmExtreme(' in scenes


def sc31_scene_options_stay_open_when_they_cannot_be_stored():
    guard = body(editor, 'if (revision != editorRevision_ || scenes::locked(loaded_.name)) {', '}')
    assert 'QMessageBox::warning(' in guard and 'dialog.reject' not in guard


def sc33_page_texts_can_be_translated():
    plain = re.findall(r'(?:setToolTip|setStatus|setPlaceholderText|muted)\(\s*"[^"]+', tab)
    plain += re.findall(r'addRow\((?:"|tr\("[^"]*"\), \w+, ")[^)]*', tab)
    assert not plain, plain


def k01_window_only_options_are_the_same_list_in_both_languages():
    names = lambda text: re.findall(r'"([a-zA-Z]+)"', text)
    gamemode = Path(__file__).resolve().parents[2] / 'crates/centurion-helpers/src/bin/centurion-gamemode.rs'
    rust = re.search(r'\[[^\]]*"amd"[^\]]*\]', body(gamemode.read_text(), 'fn window_only('))
    gui = re.search(r'\{("amd"[^}]*)\}', body(scenes, 'QStringList windowOnly('))
    assert names(rust[0]) == names(gui[1]) == ['amd', 'effect', 'before', 'after']


CHECKS = [v for k, v in sorted(globals().items()) if k.startswith(('sc', 'k0')) and callable(v)]
for check in CHECKS:
    check()
print(f'{len(CHECKS)} scenes audit checks passed')
