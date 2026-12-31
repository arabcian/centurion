#!/usr/bin/env python3
"""Dependency-free wiring/safety contract check. Not a C++ compile or hardware test.
Run: python3 gui/tests/six_features_static_test.py
"""
from pathlib import Path
from sourcebody import whole
root = Path(__file__).resolve().parents[1]
src = root / 'src'
cmake = (root / 'CMakeLists.txt').read_text()
read = lambda name: whole(src / name)
scene = read('scenes.cpp')
ins = read('insights.cpp')
co = read('cosearchdialog.cpp')
step_runner = scene.split('void SceneEngine::next()', 1)[1].split('void SceneEngine::finish()', 1)[0]
step_callback = step_runner.split('step.apply(', 1)[1]
checks = {
  'new GUI source linked': 'src/insights.cpp src/insights.h' in cmake and 'src/cosearchdialog.cpp src/cosearchdialog.h' in cmake,
  'unit test linked to CTest': 'centurion_add_test(centurion-insights-test TEST insights ' in cmake,
  'incident timeline in Health': 'Hardware Incident Timeline' in read('healthtab.cpp') and 'insights::showIncident(' in read('healthtab.cpp') and '= incident(event, event.value(QStringLiteral("boot_id"))' in ins,
  'incident boot guard': 'flight.value("boot").toString() != identity' in ins and 'diagnostichistory::fullBoot(header.value("boot")' in read('flightrec.cpp') and 'identity.isEmpty() ||' in ins and 'if (b.isEmpty())' in ins,
  'scene tx log with boot identity': 'scene-transactions.jsonl' in read('diagsources.cpp') and 'diagsrc::SavedLog::SceneTransactions' in scene and '{"boot", diagsrc::bootId()}' in scene,
  'scene logs failures and advances without clearing remaining steps': 'QStringLiteral("failed")' in step_callback and 'steps_.clear()' not in step_callback and '&SceneEngine::next' in step_callback,
  'scene uses the partial approved-preset operation': '{"op", "apply_scene_preset"}' in scene and 'rollbackNext' not in scene,
  'scene still verifies fan boost after changing profiles': '{"fan_fullspeed", "get"}' in scene,
  'CO search reads live MCA counters': 'mceCounters()' in co and 'error_count' in co,
  'CO search waits for stock reset on signal exit': 'prepareForShutdown()' in co and 'requestStockReset(reason);' in co,
  'autotune confidence UI': 'insights::confidence(d)' in read('optimizetab.cpp'),
  'pareto UI': 'insights::pareto(' in read('coolingpage.cpp'),
  'pareto context gating': 'g.size() < 2' in ins and 'highStart - lowStart > 3.0' in ins,
  'capability UI read-only': 'insights::capabilityPage()' in read('healthtab.cpp') and 'No device is woken or written' in ins,
  'CO search accessible': 'new CoSearchDialog(this)' in read('ryzentab.cpp'),
  'CO search treats unknown AC state as not on battery': 'onAc().value_or(false)' not in co,
  'CO search stock guard': 'co-state.json' in co and 'knownStock' in co,
  'CO search user opt-in': 'Risk of a system crash' in co,
  'CO search has no user temperature cutoff': 'maxTemp_' not in co and 'tempLimit_' not in co and 'temperature()' not in co,
  'CO critical platform protection retained': 'e.value("level").toString() == "critical"' in co,
  'CO search no automatic commitment': '"op", "reset"' in co and 'Saved as Ryzen Curve profile' in co and 'load and apply it there' in co,
  'CO search hardware fault correlation': '"health-reader"' in co and 'kmsgSeq_' in co and 'validateFaultLog' in co and 'health.log")' not in co,
  'CO search watchdog': 'test_->terminate()' in co and 'pending->kill()' in co,
}
for title, passed in checks.items():
    print(('PASS' if passed else 'FAIL') + ': ' + title)
assert all(checks.values()), 'Static wiring/safety regression; no build was performed.'
print(f'PASS: {len(checks)} static source checks (not a compilation test)')
