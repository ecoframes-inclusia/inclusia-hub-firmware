#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
"""Builds and runs the PC tests (tests/host) with CMake, Ninja and the C compiler on the PATH.

    python tools/test_host.py                 # all tests; on Linux with the address and undefined-behaviour checks
    python tools/test_host.py -R router       # other arguments go to ctest
    python tools/test_host.py --tsan          # Linux: the thread checks, for the components in tests/host/tsan.txt
    CC=clang python tools/test_host.py        # another compiler
"""
import os
import pathlib
import shutil
import subprocess
import sys

SRC = pathlib.Path(__file__).resolve().parents[1] / "tests" / "host"


def run(*cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], **kw)
    if r.returncode:
        sys.exit(r.returncode)


def main():
    args = sys.argv[1:]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return
    for tool in ("cmake", "ninja"):
        if not shutil.which(tool):
            sys.exit(f"test_host: {tool} is not on the PATH")
    build, opts, env = SRC / "build", ["-DCMAKE_BUILD_TYPE=Debug"], dict(os.environ)
    if "CC" not in env and shutil.which("gcc"):
        opts.append("-DCMAKE_C_COMPILER=gcc")
    if "--tsan" in args:
        args.remove("--tsan")
        names = [x.split("#")[0].strip() for x in (SRC / "tsan.txt").read_text("utf-8").splitlines()]
        build = SRC / "build-tsan"
        opts += ["-DHOST_SANITIZE=OFF", "-DCMAKE_C_FLAGS=-fsanitize=thread -g -O1",
                 "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=thread", "-DONLY_COMPONENTS=" + ";".join(n for n in names if n)]
        env.setdefault("TSAN_OPTIONS", "halt_on_error=1")
    run("cmake", "-S", SRC, "-B", build, "-G", "Ninja", *opts, env=env)
    run("cmake", "--build", build, env=env)
    run("ctest", "--test-dir", build, "--output-on-failure", *args, env=env)


if __name__ == "__main__":
    main()
