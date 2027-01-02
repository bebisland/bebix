"""Build logs and progress display."""

import os
import re
import shutil
import subprocess
import sys


QUIET = (
    "SCU: Generating build files...",
    "Using linker program:",
    "Using LTO:",
    "Building for platform ",
    "Initializing ninja tool...",
    "SCons running in ninja mode.",
    "scons: done reading SConscript files.",
    "scons: done building targets.",
    "scons: Building targets ...",
    "Generating: build.",
    "ninja will be run with command line targets:",
    "Auto-detected ",
    "INFO: Time elapsed:",
    "WARNING: Swappy Frame Pacing not detected!",
    "Without Swappy, Godot apps on Android ",
    "w: file://",
    "Note: Some input files use or override a deprecated API.",
    "Note: Recompile with -Xlint:deprecation for details.",
    "[Incubating] Problems report is available at:",
)


def progress(percent, suffix=""):
    filled = min(28, percent * 28 // 100)
    return f"Building [{'#' * filled}{'-' * (28 - filled)}] {percent:3}%{suffix}"


class BuildOutput:
    def __init__(self, logs, jobs):
        self.logs = logs
        self.jobs = jobs
        self.compact = sys.stdout.isatty() and os.getenv("TERM", "dumb") != "dumb" and os.getenv("VERBOSE") != "1"
        self.diagnostics = []
        self.active = False

    def notice(self, line):
        if self.active:
            self.diagnostics.append(line)
        else:
            print(line, flush=True)

    def finish(self):
        if self.active:
            print()
            self.active = False
        for line in self.diagnostics:
            print(line)
        self.diagnostics.clear()
        sys.stdout.flush()

    def status(self, text):
        print("\r\033[2K" + text[: self.width], end="", flush=True)

    def render(self, line):
        line = re.sub(r"\033\[2?K", "", line.rstrip("\r\n").split("\r")[-1])
        if not line or line.startswith(QUIET) or (line.startswith("Executing: ") and "/ninja " in line):
            return
        if match := re.match(r"\[(\d+)/(\d+)\] ", line):
            done, total = map(int, match.groups())
            self.status(progress(done * 100 // max(total, 1), f" ({done}/{total})"))
        elif match := re.match(r"\[ *(\d+)%\]", line):
            self.status(progress(int(match[1])))
        elif line == "ninja: no work to do." or (line.startswith("scons:") and line.endswith(" is up to date.")):
            self.status("Up to date")
        elif line == "scons: Reading SConscript files ...":
            self.status("Configuring SCons")
        elif line.startswith("> Configure project "):
            self.status(f"Gradle [>---------------------------] {line[2:]}")
        elif line.startswith("> Task "):
            self.omit = False
            self.tasks += 1
            pos = self.tasks % 28
            self.status(f"Gradle [{'-' * pos}>{'-' * (27 - pos)}] {self.tasks} tasks | {line[7:]}")
        else:
            if line.startswith("FAILURE: "):
                self.omit = False
            if line.startswith("e: file://"):
                self.errors += 1
                self.omit = self.errors > 10
                if self.errors == 11:
                    self.notice("More Kotlin errors are available in the build log.")
            if not self.omit:
                self.notice(line)

    def run(self, name, backend, command, env, *, cache="Disabled", cwd=None):
        self.logs.mkdir(parents=True, exist_ok=True)
        path = self.logs / f"{name}.log"
        header = (
            f"Building Bebix: {name}\nParallel jobs: {self.jobs}\nCompiler cache: {cache}\nBuild backend: {backend}\n\n"
        )
        if self.compact:
            self.width = max(1, shutil.get_terminal_size((100, 24)).columns - 1)
            self.tasks = self.errors = 0
            self.omit = False
            print("\r\033[5A" if self.active else "\n", end="")
            for row in header.splitlines():
                print("\033[2K" + row[: self.width])
            self.active = True
            self.status(progress(0))
            env = env | {"NINJA_STATUS": "[%f/%t] ", "PYTHONUNBUFFERED": "1"}
        else:
            print("\n" + header, end="", flush=True)

        with path.open("wb") as log:
            log.write(header.encode())
            log.flush()
            with subprocess.Popen(command, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
                try:
                    for raw in proc.stdout:
                        log.write(raw)
                        if self.compact:
                            self.render(raw.decode(errors="replace"))
                        else:
                            sys.stdout.buffer.write(raw)
                            sys.stdout.buffer.flush()
                except BaseException:
                    proc.terminate()
                    raise
        if proc.returncode:
            if self.compact:
                self.status("Build failed")
            self.finish()
            code = proc.returncode if proc.returncode > 0 else 128 - proc.returncode
            print(f"Build failed (exit {code}). Full log: {path}", file=sys.stderr)
            raise SystemExit(code)
        if self.compact:
            self.status(progress(100, " Complete"))
        else:
            print(f"Build log: {path}", flush=True)
