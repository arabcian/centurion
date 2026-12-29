# Security

Centurion runs helpers as root, so a way to misuse them matters.

## Report a problem
Open an [issue](https://github.com/arabcian/centurion/issues/new) that says only that you found a security problem and in which part, and ask for a private contact. Leave out how to exploit it: issues are public.

Please have ready: the version (`centurion --version`), the distribution and package, and the steps to reproduce it.

## Which versions
Fixes go into `experimental` first and then into the 0.9.1 line on `main`. Older builds are not maintained.

## What counts
- A program without the right authorisation makes a helper write to hardware, files or settings.
- A file, network name or device name from outside runs code or misleads a helper.
- A report or export contains private data it should leave out.

A wrong or unstable tuning value is not a security problem; use a [test report](https://github.com/arabcian/centurion/issues/new?template=test-report.yml).

How the privileged parts are built: [docs/TECHNICAL.md](docs/TECHNICAL.md).
