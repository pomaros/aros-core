#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# SPDX-License-Identifier: APL-1.1
"""Exercise the stdc worker exit path and posixc handlers with modeled delivery."""
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
crt = here.parents[4] / "compiler/crt"
signals = (crt / "posixc/__posixc_signal.c").read_text()
header = (crt / "posixc/__posixc_signal.h").read_text()
startup = (crt / "stdc/__stdc_startup.c").read_text()


def section(text, first, stop="\n}"):
    start = text.index(first)
    return text[start:text.index(stop, start)]


def replace(text, key, new):
    if text.count(key) != 1:
        raise ValueError(f"expected a unique match for {key}")
    return text.replace(key, new)


parts = {
    "THREAD": section(header, "struct __posixc_sigthread\n") + "\n}",
    "INIT": section(signals, "    memset(thr, 0, sizeof(*thr));", "    if (!space)"),
    "LEAVE": section(signals, "    threadexit = thr->threadexit"),
    "PROVIDERS": "\n".join(section(signals, f"static void {name}(") + "\n}"
                           for name in ("ending", "provider_exit", "provider_threadexit")),
    "REGISTER": section(startup[startup.index("void __stdc_set_taskexit("):],
                        "    struct StdCIntBase *StdCBase ="),
    "REQUEST": section(startup, "    if (StdCBase->startup_task && FindTask(NULL) !=",
                       "    if (!normal)"),
}
source = (here / "host.c.in").read_text()
for name, text in parts.items():
    source = replace(source, f"@{name}@", text)

controls = [
    ("constant", "threadexit(RETURN_FAIL);", "value == 37"),
    ("process-wide", "threadexit(proc->exitcode);", "value == RETURN_FAIL"),
]
with tempfile.TemporaryDirectory() as work:
    for name, substitute, error in [("actual", None, None), *controls]:
        candidate = source if not substitute else replace(
            source, "threadexit(thr->threadexitcode);", substitute)
        path = Path(work) / (name + ".c")
        path.write_text(candidate)
        binary = path.with_suffix("")
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        path, "-o", binary], check=True, timeout=30)
        run = subprocess.run([binary], text=True, capture_output=True, timeout=10)
        if error is None:
            if run.returncode or "PASS" not in run.stdout:
                raise RuntimeError(run.stdout + run.stderr)
            print(run.stdout.strip())
        elif not run.returncode or error not in run.stderr:
            raise RuntimeError(f"{name} control missed expected assertion: {run.stderr}")
        else:
            print("REJECTED", name)
