#!/usr/bin/env python3
"""Build the Bebix editor and release templates."""

import os
import re
import runpy
import shutil
import subprocess
import sys
from pathlib import Path

from build_ui import BuildOutput, menu

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "bin"
TEMPLATES = ("linux", "windows", "web", "android")
PROFILES = {"linux": "linux_x86_64", "windows": "win_x86_64"}
USAGE = "Usage: ./build [all|editor|templates|linux|windows|web|android]"


def targets():
    if not (sys.stdin.isatty() and sys.stdout.isatty()):
        raise RuntimeError("Run ./build in an interactive terminal.")
    if len(sys.argv) == 1:
        return menu(TEMPLATES, ROOT / "bebix/build.config")

    aliases = {v: k for k, v in PROFILES.items()}
    name = sys.argv[1]
    if name in ("Exit", "-h", "--help"):
        if name != "Exit":
            print(USAGE)
        return []
    if name == "Release Templates - All":
        return TEMPLATES
    name = aliases.get(name, name.removeprefix("Release Template - ").lower())
    if name == "all":
        return ("editor", *TEMPLATES)
    if name == "templates":
        return TEMPLATES
    if name in ("editor", *TEMPLATES):
        return [name]
    raise ValueError(USAGE)


def prepend_path(env, directory):
    env["PATH"] = str(directory) + os.pathsep + env["PATH"]


def link(source, dest):
    if dest.is_symlink():
        if dest.readlink() == source:
            return
        dest.unlink()
    dest.symlink_to(source)


def android_overlay(ndk, arch, ccache, env):
    # Preserve the NDK layout for SCons while routing clang through ccache.
    base = BIN / "android-ccache-wrappers"
    wrappers = base / arch
    overlay = base / f"ndk-{arch}"
    tools = Path("toolchains/llvm/prebuilt/linux-x86_64")
    wrappers.mkdir(parents=True, exist_ok=True)
    (overlay / tools).mkdir(parents=True, exist_ok=True)
    for tool in (ndk / tools / "bin").iterdir():
        link(ccache if tool.name in ("clang", "clang++") else tool, wrappers / tool.name)
    for folder, exclude in [(Path("."), "toolchains"), (tools, "bin")]:
        for item in (ndk / folder).iterdir():
            if item.name != exclude:
                link(item, overlay / folder / item.name)
    link(wrappers, overlay / tools / "bin")
    link(Path(env["ANDROID_HOME"]), overlay / "sdk")
    prepend_path(env, ndk / tools / "bin")
    return overlay


def setup_cache(target, env, args, ccache):
    if target != "android":
        wrappers = BIN / "ccache-wrappers"
        wrappers.mkdir(parents=True, exist_ok=True)
        prefixes = ["", "x86_64-w64-mingw32-"] if target == "windows" else [""]
        for prefix in prefixes:
            for compiler in ("clang", "clang++"):
                link(ccache, wrappers / (prefix + compiler))
        prepend_path(env, wrappers)
        if target == "web":
            env["EM_COMPILER_WRAPPER"] = str(ccache)
    keys = ["HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "EM_COMPILER_WRAPPER"]
    keys.extend(key for key in env if key.startswith("CCACHE_"))
    args.append("import_env_vars=" + ",".join(keys))
    return subprocess.check_output([ccache, "--get-config", "cache_dir"], env=env, text=True).strip()


def build(output, target, *, arch=None, ndk=None, swappy=None, linked_options=None, **environment):
    profile = PROFILES.get(target, target)
    path = ROOT / "bebix/profiles" / f"{profile}.py"
    if not path.is_file():
        raise RuntimeError(f"Profile not found: {profile}")
    env = os.environ.copy() | environment
    args = [f"profile={path}"]
    name = profile
    if target == "windows":
        mingw = Path(env.get("LLVM_MINGW_ROOT") or "/opt/llvm-mingw") / "bin"
        if not os.access(mingw / "x86_64-w64-mingw32-clang++", os.X_OK):
            raise RuntimeError(f"LLVM-MinGW is not installed. Expected location: {mingw.parent}")
        prepend_path(env, mingw)
    elif target == "web":
        env["EM_CACHE"] = env.get("EM_CACHE") or str(BIN / "emscripten-cache")
        Path(env["EM_CACHE"]).mkdir(parents=True, exist_ok=True)
        args.extend(["platform=web", "target=template_release"])

    cache = "Disabled"
    ccache = shutil.which("ccache", path=env["PATH"])
    if ccache:
        ccache = Path(ccache).absolute()
        cache = setup_cache(target, env, args, ccache)
    if target == "android":
        name = f"android-{arch}"
        # SCons can install a missing NDK on the first build.
        if ccache and ndk.is_dir():
            ndk = android_overlay(ndk, arch, ccache, env)
        args.extend([f"arch={arch}", f"swappy={swappy}", f"android_ndk_root={ndk}", "target=template_release"])

    if linked_options:
        name += "-linked"
        overrides = {option.partition("=")[0] for option in linked_options}
        args = [arg for arg in args if arg.partition("=")[0] not in overrides]
        args.extend(["bebix_static_game=yes", *linked_options])

    use_lld = target == "linux" and shutil.which("ld.lld")
    if use_lld:
        args.append("linker=lld")
    if use_lld or target in ("windows", "web", "android"):
        directory = Path("bin/thinlto-cache") / target / (arch or "")
        directory.mkdir(parents=True, exist_ok=True)
        args.extend(["lto=thin", f"linkflags=-Wl,--thinlto-cache-dir={directory}"])

    if (env.get("USE_NINJA") or "1") == "1" and shutil.which("ninja", path=env["PATH"]):
        command = [sys.executable, "bebix/ninja_build.py", name, output.jobs]
        args.extend(["ninja=yes", "ninja_auto_run=no", "bebix_ninja=yes", f"ninja_file=build.{name}.ninja"])
        backend = "Ninja"
    else:
        command = ["scons"]
        args.append("ninja=no")
        backend = "SCons"
    output.run(name, backend, [*command, *args, f"-j{output.jobs}"], env, cache=cache)
    if ccache and not output.compact:
        subprocess.run([ccache, "-s"], env=env)


def sdk_candidates():
    for key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.getenv(key):
            yield Path(os.environ[key])
    yield Path.home() / "Android/Sdk"
    for tool in ("adb", "sdkmanager"):
        if executable := shutil.which(tool):
            for parent in Path(executable).resolve().parents:
                if parent.name in ("platform-tools", "cmdline-tools", "tools"):
                    yield parent.parent
                    break


def java_home():
    homes = sorted(Path("/usr/lib/jvm").glob("*")) + [Path("/opt/java/openjdk")]
    if os.getenv("JAVA_HOME"):
        homes.insert(0, Path(os.environ["JAVA_HOME"]))
    if java := shutil.which("java"):
        homes.append(Path(java).resolve().parents[1])
    for home in homes:
        java = home / "bin/java"
        if os.access(java, os.X_OK):
            version = subprocess.run([java, "-version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if re.search(r'version "17\.|openjdk 17 ', version.stdout):
                return home.resolve()
    raise RuntimeError("Android packaging requires Java 17. Set JAVA_HOME to its JDK directory.")


def android(output, optional):
    config = Path("platform/android/java/app/config.gradle").read_text()
    match = re.search(r"^\s*compileSdk\s*:\s*(\d+),", config, re.M)
    if not match:
        raise RuntimeError("Missing compileSdk in config.gradle")
    platform = "android-" + match[1]
    version = runpy.run_path("platform/android/detect.py")["get_ndk_version"]()
    for candidate in sdk_candidates():
        sdk = candidate.resolve()
        ndk = sdk / "ndk" / version
        if not os.access(sdk / "platforms" / platform / "android.jar", os.R_OK):
            continue
        if ndk.is_dir() or os.access(sdk / "cmdline-tools/latest/bin/sdkmanager", os.X_OK):
            break
    else:
        message = f"Android SDK with {platform} and NDK {version} (or sdkmanager) not found. Check ANDROID_HOME."
        if optional:
            output.notice(f"Skipping Android templates: {message}")
            return
        raise RuntimeError(message)

    sdk_env = {"ANDROID_HOME": str(sdk), "ANDROID_SDK_ROOT": str(sdk)}
    abis = ("arm64-v8a", "armeabi-v7a", "x86", "x86_64")
    swappy = all(Path("thirdparty/swappy-frame-pacing", abi, "libswappy_static.a").is_file() for abi in abis)
    for arch in ("arm64", "arm32", "x86_64", "x86_32"):
        build(output, "android", arch=arch, ndk=ndk, swappy="yes" if swappy else "no", **sdk_env)

    home = java_home()
    env = os.environ.copy() | sdk_env | {"JAVA_HOME": str(home)}
    prepend_path(env, home / "bin")
    command = ["./gradlew", "--no-daemon", "--console=plain", "generateGodotTemplates"]
    output.run("android-package", "Gradle", command, env, cwd="platform/android/java")
    for artifact in (BIN / "android_release.apk", BIN / "android_source.zip"):
        if not artifact.is_file() or not artifact.stat().st_size:
            raise RuntimeError(f"Gradle did not generate {artifact}")


def main():
    os.chdir(ROOT)
    sys.path.insert(0, str(ROOT))  # Android detect.py imports project modules.
    selected = targets()
    if not selected:
        return
    if not shutil.which("scons"):
        raise RuntimeError("scons is not installed.")
    if "editor" in selected:
        subprocess.run([sys.executable, ROOT / "bebix/cpp/build.py", "--setup"], check=True)
    output = BuildOutput(BIN / "build-logs", os.getenv("JOBS") or str(os.cpu_count() or 1))
    try:
        for target in selected:
            if target == "android":
                android(output, optional=len(selected) > 1)
            else:
                build(output, target)
    finally:
        output.finish()
    print(f"\nBebix build completed successfully.\nOutput directory: {BIN}/")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except subprocess.CalledProcessError as error:
        print(error, file=sys.stderr)
        sys.exit(error.returncode)
    except (OSError, RuntimeError, ValueError) as error:
        sys.exit(f"Error: {error}")
