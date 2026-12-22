# Scenes audit harness (2026-12-22)

Evidence for `docs/SCENES_HATA_DENETIMI_2026-12-22_TR.md`, kept as it was. `run.sh` is meaningful only for commit
`4f7bee6`: in later code the paths it replaces have changed, so the fake power profile is not read ("profile unreadable")
and every scenario still exits with 0.

For current code use `ctest -R "^scenes-"` in a build of `gui/` with `-DCENTURION_BUILD_TESTS=ON`.
