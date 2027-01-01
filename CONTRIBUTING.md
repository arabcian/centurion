# Contributing

Turkish or English, both are fine.

## Report what works on your laptop
This helps most, because a control on a new model needs evidence from that model.

1. Open a [test report](https://github.com/arabcian/centurion/issues/new?template=test-report.yml).
2. For a model that is not supported yet, run `sudo centurion-collect` and look through the result before you attach it.

Do not post serial numbers or passwords. A security problem goes through [SECURITY.md](SECURITY.md).

## Change the code
1. Branch from `experimental` and open the pull request against `experimental`. `main` is the 0.9.x line; changes are carried over to it afterwards.
2. Run the checks as your own user, not as root:
   ```sh
   scripts/ci-local.sh              # everything
   scripts/ci-local.sh rust python  # only some parts: rust gpustress deny gui python
   ```
   A part whose tool is missing is reported as SKIPPED, not as passed. Build requirements are in the [README](README.md).
3. Say in the pull request what you tested, and on which hardware. "Not tried on hardware" is a fine answer; leaving it out is not.

## What a change needs
- **Hardware writes:** check the model, read back what was written, and give a way back to the old value. Never offer a write on a model without evidence that it works there.
- **Text in the window:** English in `tr()`, the Turkish translation in `gui/i18n/centurion_tr.ts`.
- **A visible change:** a line under *Unreleased* in [CHANGELOG.md](CHANGELOG.md), and the [handbook](docs/HANDBOOK.md) if it changes how something is used.
- **A new document:** a line in [docs/README.md](docs/README.md).

Contributions are under the licence of the project, [GPL-3.0-or-later](LICENSE).
