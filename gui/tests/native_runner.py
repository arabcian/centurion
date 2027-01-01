"""Compile the C++ program of a *_native_test.py against gui/src and run it, once for each set of flags.

CXX chooses the compiler. The program finds a new, empty folder in argv[1]."""
import os
import subprocess
import tempfile
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / 'src'
SANITIZE = ['-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer', '-no-pie']
# For the tests that run once: what the person running them asks for.
CHOSEN = os.environ.get('CENTURION_TEST_CXXFLAGS', '-O2').split()


def run(code, flag_sets=([], ['-O2'], SANITIZE), timeout=None):
    for flags in flag_sets:
        with tempfile.TemporaryDirectory() as tmp:
            source, program, folder = (Path(tmp) / name for name in ('test.cpp', 'test', 'folder'))
            source.write_text(code)
            folder.mkdir()
            subprocess.run([os.environ.get('CXX', 'g++'), '-std=c++20', '-Wall', '-Wextra', '-Werror', *flags,
                            '-I', str(SRC), str(source), '-o', str(program)], check=True)
            subprocess.run([str(program), str(folder)], check=True, timeout=timeout)
        print('PASS:', ' '.join(flags) or 'no flags')
