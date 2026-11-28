# AMD GPU sysfs fixtures

These captures cover Phoenix, mobile RDNA2/RDNA3, desktop RDNA2/RDNA3 and
RDNA4. They expose the Overdrive table, power profiles and fan curve where
the capture provides those attributes. A missing attribute or empty table
is intentional. NUL and trailing space padding was removed from the captures.

Source: LACT commit `7a9d555053efc295d865fef1915327092b072431`,
under `tests/snapshots/amd/`. See `LICENSE-LACT`.

Point `CENTURION_AMDGPU_SNAPSHOTS` at `tests/fixtures/amdgpu/snapshots` to
use these inputs with the existing `amdgpu::tests::snapshots` parser diagnostic.
These captures describe driver input; they provide no physical or write-side
validation.
