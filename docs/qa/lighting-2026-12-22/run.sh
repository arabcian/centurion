#!/bin/sh
# Shows the findings of docs/LIGHTING_DENETIM_DEVIR_2026-12-22_TR.md. Not a pass/fail test.
# Needs Qt 6 development files, cmake and ninja. Uses fake helpers only: no keyboard, no pkexec.
# Usage: docs/qa/lighting-2026-12-22/run.sh [work directory]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
gui=$(cd "$here/../../../gui" && pwd)
work=${1:-$(mktemp -d)}
mkdir -p "$work"
export QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=detect_leaks=0

cmake -S "$gui" -B "$work/build" -G Ninja -DCENTURION_SANITIZE=ON -DCENTURION_BUILD_TESTS=ON >/dev/null
ninja -C "$work/build" centurion-reactivelighting-test >/dev/null

flags="-std=gnu++20 -O2 -fPIC -I$gui/src $(pkg-config --cflags Qt6Gui)"
for name in frames notes sheet beat cost; do
    c++ $flags "$here/$name.cpp" "$gui/src/lightingframes.cpp" -o "$work/$name" $(pkg-config --libs Qt6Gui) &
done
end=$(grep -n '^int main' "$gui/tests/reactivelighting_test.cpp" | cut -d: -f1)
head -n $((end - 1)) "$gui/tests/reactivelighting_test.cpp" | sed 's#"\.\./src/#"#' > "$work/gui.cpp"
cat "$here/gui_cases.cpp" >> "$work/gui.cpp"
c++ -std=gnu++20 -O1 -g -fPIC -fsanitize=address,undefined -DQT_NO_KEYWORDS -DCENTURION_HELPER_DIR='"/usr/libexec/centurion"' \
    -I"$gui/src" $(pkg-config --cflags Qt6Widgets Qt6DBus) "$work/gui.cpp" \
    $(find "$work/build/CMakeFiles/centurion-reactivelighting-test.dir" -name '*.o' ! -path '*/tests/*') \
    -o "$work/gui" $(pkg-config --libs Qt6Widgets Qt6DBus) $(pkg-config --libs xkbcommon 2>/dev/null)
wait

cd "$work"
for name in frames notes sheet beat cost; do echo "== $name"; ./$name 2>/dev/null; done
for case in status probe layout minimized logo chip; do echo "== $case"; ./gui $case 2>&1 | grep -v 'propagateSizeHints\|XDG_RUNTIME_DIR\|^    #\|^  0x\|^=>\|^  [A-Z].*:  *[0-9a-f][0-9a-f]\|^Shadow\|^==.*ABORT' || true; done
for button in "Paint selection" "Use selection"; do echo "== paint: $button"; ./gui paint "$button" 2>/dev/null; done
echo "contact sheet: $work/sheet.png"
