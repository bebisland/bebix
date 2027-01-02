"""Build a game executable with the preset key and optional godot-cpp archives."""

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


def link_template(args, folder, destination, ndk=None, has_game=True):
    # Reuse the engine build profiles, compiler wrappers and incremental Ninja graph.
    sys.path[:0] = [str(ENGINE / "bebix"), str(ENGINE)]
    from build import BuildOutput, android, build

    platform, arch = args.target.split(".")[:2]
    mode = "template_debug" if args.debug else "template_release"
    options = [f"target={mode}"]
    kwargs = {}
    kind = "linked" if has_game else "packed"
    if has_game:
        options.append("bebix_static_game=yes")
    if platform == "web":
        threads = arch == "threads"
        options += ["threads=" + ("yes" if threads else "no"), "dlink_enabled=" + ("yes" if args.dlink else "no")]
        suffix = "" if threads else ".nothreads"
        if args.dlink:
            suffix += ".dlink"
        variant = f"web.{mode}.wasm32{suffix}.{kind}"
        artifact = f"godot.{variant}.zip"
    elif platform == "android":
        sdk = (
            args.sdk or os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
            or str(ndk.parent.parent if ndk else Path.home() / "Android/Sdk")
        )
        ndk = ndk or Path(os.environ.get("ANDROID_NDK_HOME") or Path(sdk) / "ndk/29.0.14206865")
        kwargs = dict(arch=arch, ndk=ndk, swappy="no", ANDROID_HOME=sdk, ANDROID_SDK_ROOT=sdk)
        variant = f"android.{mode}.{arch}.{kind}"
        artifact = f"libgodot.{variant}.so"
    elif platform == "windows":
        variant = f"windows.{mode}.x86_64.llvm.{kind}"
        artifact = f"godot.{variant}.exe"
    else:
        variant = f"linuxbsd.{mode}.x86_64.llvm.{kind}"
        artifact = f"godot.{variant}"

    stage = BIN / "linked" / variant
    stage.mkdir(parents=True, exist_ok=True)
    destination.parent.mkdir(parents=True, exist_ok=True)
    key = Path(args.key_file).read_bytes()
    if len(key) != 32:
        raise ValueError("Expected a 256-bit project export key")
    output = BuildOutput(folder / "logs", str(args.jobs))
    # The engine tree is shared by all projects. Hold the lock through the copy
    # and use fresh mtimes when switching games so Ninja always relinks.
    with (stage.parent / "export.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if has_game:
            game, bindings = (folder / "archives.txt").read_text().splitlines()
            publish(game, stage / "game.a")
            publish(bindings, stage / "bindings.a")
        key_source = stage / "script_encryption_key.gen.cpp"
        content = "#include <cstdint>\nuint8_t script_encryption_key[32] = {" + ", ".join(map(str, key)) + "};\n"
        if not key_source.exists() or key_source.read_text() != content:
            temporary = key_source.with_suffix(".tmp")
            temporary.touch(mode=0o600)
            temporary.write_text(content)
            temporary.replace(key_source)
        previous = Path.cwd()
        try:
            os.chdir(ENGINE)
            if platform == "android":
                # Bootstrap the Java resources and stock ABI slots for APK/AAB packaging.
                package = BIN / ("android_debug.apk" if args.debug else "android_release.apk")
                if not package.is_file() or not (BIN / "android_source.zip").is_file():
                    android(output, sdk_path=sdk, debug=args.debug)
            build(output, platform, linked_options=options, **kwargs)
            publish(BIN / artifact, destination)
        finally:
            output.finish()
            os.chdir(previous)
