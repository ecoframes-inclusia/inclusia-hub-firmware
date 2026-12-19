#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
# SPDX-License-Identifier: Apache-2.0
"""Runs ESP-IDF's idf.py for one firmware project with its settings files, in an active ESP-IDF terminal.

    python tools/build.py fw-s31-tx build
    python tools/build.py fw-p4-hub -v mcast,rev_lt_v3 build
    python tools/build.py fw-p4-hub -v mcast -p COM5 flash monitor
    python tools/build.py fw-p4-hub -- -b 921600 flash       # after "--" everything goes to idf.py as it is

The settings are sdkconfig.defaults, then sdkconfig.d/*.defaults by name, then sdkconfig.variant.<name> in the order of
-v. Each combination builds in its own folder, build/<project>[--<variants>] (-b chooses another place), where its
sdkconfig is too: change the settings files, not that sdkconfig. After a build every asked setting is checked, because
Kconfig drops unknown names without a word.
"""
import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[1]


def pinned_commit():
    m = re.search(r"^ESP_IDF_COMMIT=(\w+)", (REPO / "tools/versions.lock").read_text("utf-8"), re.M)
    return m.group(1)


def not_applied(project, layers, sdkconfig):
    want = {}
    for f in layers:
        for line in (project / f).read_text("utf-8").splitlines():
            m = re.match(r"(CONFIG_\w+)=(.*)", line)
            if m:
                want[m.group(1)] = m.group(2).strip()
            m = re.match(r"# (CONFIG_\w+) is not set$", line)
            if m:
                want[m.group(1)] = "n"
    have = dict(re.findall(r"^(CONFIG_\w+)=(.*)$", sdkconfig.read_text("utf-8"), re.M))
    return [f"{k}={v}" for k, v in want.items() if (k in have if v == "n" else have.get(k) != v)]


def main():
    projects = sorted(p.parent.name for p in REPO.glob("fw-*/CMakeLists.txt"))
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("project", choices=projects)
    ap.add_argument("-v", "--variant", default="", help="settings files to add, separated by commas")
    ap.add_argument("-b", "--build-root", default=str(REPO / "build"), help="where the build folders go")
    ap.add_argument("-p", "--port", help="serial port for flash and monitor")
    ap.add_argument("actions", nargs="*", help="idf.py actions (default: build)")
    argv = sys.argv[1:]
    cut = argv.index("--") if "--" in argv else len(argv)
    a = ap.parse_intermixed_args(argv[:cut])
    a.actions += argv[cut + 1:]
    if "IDF_PATH" not in os.environ or not shutil.which("idf.py"):
        sys.exit("build: ESP-IDF is not active here; run its export.sh or export.ps1 first (README.md)")
    head = subprocess.run(["git", "-C", os.environ["IDF_PATH"], "rev-parse", "HEAD"], capture_output=True, text=True)
    if head.returncode == 0 and head.stdout.strip() != pinned_commit():
        print(f"build: WARNING: ESP-IDF is at {head.stdout.strip()[:8]}, tested with {pinned_commit()[:8]}", file=sys.stderr)

    project = REPO / a.project
    variants = [v for v in a.variant.split(",") if v]
    layers = ["sdkconfig.defaults"] + sorted(f"sdkconfig.d/{p.name}" for p in project.glob("sdkconfig.d/*.defaults"))
    for v in variants:
        if not (project / f"sdkconfig.variant.{v}").is_file():
            sys.exit(f"build: {a.project} has no sdkconfig.variant.{v}")
        layers.append(f"sdkconfig.variant.{v}")
    build = pathlib.Path(a.build_root).resolve() / "--".join([a.project] + (["-".join(variants)] if variants else []))
    sdkconfig = build / "sdkconfig"
    # An existing sdkconfig wins over changed settings files, so a change starts it afresh.
    stamp, now = build / "settings.txt", "".join(f"== {f}\n" + (project / f).read_text("utf-8") for f in layers)
    if not stamp.is_file() or stamp.read_text("utf-8") != now:
        sdkconfig.unlink(missing_ok=True)
        build.mkdir(parents=True, exist_ok=True)
        stamp.write_text(now, "utf-8")
    env = dict(os.environ)
    if os.name == "nt":
        env.setdefault("IDF_CONFIGDEP_ENABLE", "0")  # it writes a file named "aux", which Windows does not allow
    idf = [sys.executable, str(pathlib.Path(os.environ["IDF_PATH"]) / "tools" / "idf.py")]
    actions = a.actions or ["build"]
    r = subprocess.run(idf + ["-B", str(build)] + (["-p", a.port] if a.port else []) +
                       [f"-DSDKCONFIG={sdkconfig}", "-DSDKCONFIG_DEFAULTS=" + ";".join(layers)] + actions,
                       cwd=project, env=env)
    if r.returncode:
        return r.returncode
    if sdkconfig.is_file():
        bad = not_applied(project, layers, sdkconfig)
        if bad:
            print("build: these settings did not apply:\n  " + "\n  ".join(bad), file=sys.stderr)
            return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
