"""Terminal menu, build logs and progress display."""

import os
import re
import select
import shutil
import subprocess
import sys
import termios
import tty


def read_key(fd):
    key = os.read(fd, 1)
    if key == b"\x1b":
        while len(key) < 3 and select.select([fd], [], [], 0.05)[0]:
            part = os.read(fd, 1)
            if not part:
                break
            key += part
    return key


def menu(platforms, config):
    enabled = dict.fromkeys(platforms, True)
    if config.exists():
        for line in config.read_text().splitlines():
            key, _, value = line.partition("=")
            if key.strip() in enabled and value.strip() in ("0", "1"):
                enabled[key.strip()] = value.strip() == "1"

    fd = sys.stdin.fileno()
    saved = termios.tcgetattr(fd)
    index = 0
    try:
        tty.setcbreak(fd)
        print("\033[?25l\033[2J", end="")
        while True:
            print("\033[H\033[1;33mbebis\033[0m\033[1m build\033[0m\n\n\033[1mrelease support\033[0m")
            rows = [f"[{'x' if active else ' '}] {name}" for name, active in enabled.items()]
            for i, label in enumerate([*rows, "build"]):
                if i == len(rows):
                    print()
                color = "\033[1;33m" if i == index else ""
                print(f"  {color}{label}\033[0m\033[K")
            print("\n\033[2m  j/k or arrows: move   space: toggle   enter: build   q: quit\033[0m", flush=True)
            key = read_key(fd)
            if key in (b"", b"q", b"\x1b"):
                return []
            if key in (b"\r", b"\n") or (key == b" " and index == len(rows)):
                return [name for name in platforms if enabled[name]] + ["editor"]
            if key == b" ":
                name = platforms[index]
                enabled[name] = not enabled[name]
                config.write_text("".join(f"{k}={int(v)}\n" for k, v in enabled.items()))
            elif key in (b"k", b"\x1b[A", b"\x1bOA"):
                index = (index - 1) % (len(rows) + 1)
            elif key in (b"j", b"\x1b[B", b"\x1bOB"):
                index = (index + 1) % (len(rows) + 1)
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, saved)
        print("\033[?25h\033[H\033[2J", end="", flush=True)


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
