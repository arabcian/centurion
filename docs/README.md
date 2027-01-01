# Documentation

Start with the first table. New to Centurion: the tutorial.

## Using Centurion
| Document | Contents |
|---|---|
| [TUTORIAL.md](TUTORIAL.md), [TUTORIAL_TR.md](TUTORIAL_TR.md) | First steps, from the installation to the first own setup (English, Turkish) |
| [HANDBOOK.md](HANDBOOK.md) | How to use every page, the commands and D-Bus, and what to do when something goes wrong |
| [KNOBS.md](KNOBS.md) | Every setting of the Optimizations page: what it does and its risk (Turkish) |
| [AUTOTUNE.md](AUTOTUNE.md) | How Autotune and calibration choose values |
| [AUTOTUNE_ESTIMATES.md](AUTOTUNE_ESTIMATES.md) | The researched estimates for settings that were not measured |
| [HEALTH_CENTER_FEATURES.md](HEALTH_CENTER_FEATURES.md) | All pages and checks of the Health Center |
| [HEALTH_DIAGNOSTICS.md](HEALTH_DIAGNOSTICS.md) | What the Health diagnostics read and store |
| [RYZEN_TRIALS.md](RYZEN_TRIALS.md) | Curve Shaper, iGPU and PBO trials; read before trying them |
| [GPUSTRESS.md](GPUSTRESS.md) | The GPU stability test |
| [releases/](releases/) | Release notes (Turkish) |

## Working on Centurion
| Document | Contents |
|---|---|
| [CONTRIBUTING.md](../CONTRIBUTING.md) | Branches, checks, hardware reports |
| [TECHNICAL.md](TECHNICAL.md) | Architecture, installed files, interfaces, safety |
| [LENOVO_GPU_GUC_LIMITLERI_TR.md](LENOVO_GPU_GUC_LIMITLERI_TR.md) | GPU power limits of Legion, LOQ, IdeaPad Gaming and ThinkBook models from Lenovo PSREF, and where the program takes its limits from (Turkish) |
| [REAL-SHELL-FIXTURE.md](REAL-SHELL-FIXTURE.md) | Running the real window without hardware |
| [NVCURVE-FLATTEN-SAFETY.md](NVCURVE-FLATTEN-SAFETY.md), [NVCURVE-XID154-HARDENING.md](NVCURVE-XID154-HARDENING.md) | Why the NVIDIA curve writes are guarded as they are |

## Open work (Turkish)
| Document | Contents |
|---|---|
| [ROADMAP.md](ROADMAP.md) | Features: done, open, deferred |
| [ROADMAP-AUTOTUNE-KALAN.md](ROADMAP-AUTOTUNE-KALAN.md) | What is left of Autotune and calibration; [ROADMAP-AUTOTUNE.md](ROADMAP-AUTOTUNE.md) is the original plan |
| [REFAKTOR_ERTELENEN_SATIRLAR_2026-12-31_TR.md](REFAKTOR_ERTELENEN_SATIRLAR_2026-12-31_TR.md) | What the refactor of December 2026 left undone, with places and reasons |
| [CEVIRI_DEVIR_2026-12-31_TR.md](CEVIRI_DEVIR_2026-12-31_TR.md) | Turkish interface texts: what is missing or poorly translated, and the style to follow |
| [LEGION_KABUL_OTURUMU_2026-12-26_TR.md](LEGION_KABUL_OTURUMU_2026-12-26_TR.md) | Acceptance steps on a real Legion |
| [LEGION_PRO5_16IRX8_KWCN47_2026-12-30_TR.md](LEGION_PRO5_16IRX8_KWCN47_2026-12-30_TR.md) | Legion Pro 5 16IRX8, BIOS KWCN47WW: feature table and steps on the laptop |

## Archive
[archive.tar.xz](archive.tar.xz) holds the notes from earlier work: stages of the interface, handover notes, audits, reviews, test results and CO Search
research, up to 31 December 2026. They describe the day they were written, not today's program. `tar -tf docs/archive.tar.xz` lists them,
`tar -xf docs/archive.tar.xz -C /tmp` unpacks them.
