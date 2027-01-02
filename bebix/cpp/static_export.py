"""Link a project's godot-cpp archives into a dedicated Bebix template."""

import fcntl
import filecmp
import os
import shutil
import sys
from pathlib import Path

ENGINE = Path(__file__).resolve().parents[2]
BIN = ENGINE / "bin"


def publish(source, destination):
    if destination.exists() and filecmp.cmp(source, destination, shallow=False):
        return
    temporary = destination.with_name(destination.name + ".tmp")
    shutil.copy(source, temporary)
    temporary.replace(destination)


def link_template(args, folder, destination, ndk=None):
    # Reuse the engine build profiles, compiler wrappers and incremental Ninja graph.
    sys.path[:0] = [str(ENGINE / "bebix"), str(ENGINE)]
    from build import BuildOutput, build

    platform, arch = args.target.split(".")[:2]
    mode = "template_debug" if args.debug else "template_release"
    options = [f"target={mode}"]
    kwargs = {}
    wrapper = None
    if platform == "web":
        threads = arch == "threads"
        options += ["threads=" + ("yes" if threads else "no"), "dlink_enabled=" + ("yes" if args.dlink else "no")]
        suffix = "" if threads else ".nothreads"
        if args.dlink:
            suffix += ".dlink"
        variant = f"web.{mode}.wasm32{suffix}.linked"
        artifact = f"godot.{variant}.zip"
    elif platform == "android":
        sdk = args.sdk or os.environ.get("ANDROID_HOME") or str(ndk.parent.parent)
        kwargs = dict(arch=arch, ndk=ndk, swappy="no", ANDROID_HOME=sdk, ANDROID_SDK_ROOT=sdk)
        variant = f"android.{mode}.{arch}.linked"
        artifact = f"libgodot.{variant}.so"
    elif platform == "windows":
        variant = f"windows.{mode}.x86_64.llvm.linked"
        artifact = f"godot.{variant}.exe"
        wrapper = artifact.removesuffix(".exe") + ".console.exe"
    else:
        variant = f"linuxbsd.{mode}.x86_64.llvm.linked"
        artifact = f"godot.{variant}"

    stage = BIN / "linked" / variant
    stage.mkdir(parents=True, exist_ok=True)
    destination.parent.mkdir(parents=True, exist_ok=True)
    game, bindings = (folder / "archives.txt").read_text().splitlines()
    output = BuildOutput(folder / "logs", str(args.jobs))
    # The engine tree is shared by all projects. Hold the lock through the copy
    # and use fresh mtimes when switching games so Ninja always relinks.
    with (stage.parent / "export.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        publish(game, stage / "game.a")
        publish(bindings, stage / "bindings.a")
        previous = Path.cwd()
        try:
            os.chdir(ENGINE)
            build(output, platform, linked_options=options, **kwargs)
            publish(BIN / artifact, destination)
            if wrapper:
                publish(BIN / wrapper, destination.with_suffix(".console.exe"))
        finally:
            output.finish()
            os.chdir(previous)
