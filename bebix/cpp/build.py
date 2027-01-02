"""Build godot-cpp scripts for live editing or a statically linked game."""

import argparse
import filecmp
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CUSTOM_BINDINGS = os.environ.get("GODOT_CPP_PATH")
BINDINGS = Path(CUSTOM_BINDINGS or HERE.parents[1] / "bin/godot-cpp").resolve()
UPSTREAM = "https://github.com/godotengine/godot-cpp.git"
API = "gdextension/extension_api-4-7.json"
ABIS = {"arm64": "arm64-v8a", "arm32": "armeabi-v7a", "x86_64": "x86_64", "x86_32": "x86"}
LIBRARIES = {
    "linux.x86_64": "libgame.linux.so",
    "windows.x86_64": "game.windows.dll",
    "web.nothreads.wasm32": "game.web.wasm",
    "web.threads.wasm32": "game.threads.wasm",
    **{f"android.{arch}": f"libgame.{arch}.so" for arch in ABIS},
}
ENTRY = """
using namespace godot;

static void initialize(ModuleInitializationLevel level) {
    if (level != MODULE_INITIALIZATION_LEVEL_SCENE) return;
REGISTRATIONS
}

static void uninitialize(ModuleInitializationLevel) {}

extern "C" GDExtensionBool ENTRY_POINT(
        GDExtensionInterfaceGetProcAddress get_proc, GDExtensionClassLibraryPtr library,
        GDExtensionInitialization *init) {
    GDExtensionBinding::InitObject bindings(get_proc, library, init);
    bindings.register_initializer(initialize);
    bindings.register_terminator(uninitialize);
    bindings.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);
    return bindings.init();
}
"""


def write(path, content):
    if not path.exists() or path.read_text() != content:
        path.write_text(content)


def configure_clangd(root, folder, scripts):
    # Keep one stable path across compiler and generator changes.
    database = folder / "compile_commands.json"
    if not database.is_file():
        return
    try:
        # Keep GCC flags in CMake's real commands, but omit unsupported options in clangd.
        commands = json.loads(database.read_text())
        for entry in commands:
            args = entry.get("arguments") or shlex.split(entry.pop("command"))
            entry["arguments"] = [arg for arg in args if arg != "-fno-gnu-unique"]
        # Header-only scripts share the generated registration unit's compile flags.
        unit = next((c for c in commands if Path(c["file"]) == folder / "register.cpp"), None)
        if unit:
            for path in scripts.values():
                if path.endswith(".hpp"):
                    header = str(root / path)
                    args = [header if arg == unit["file"] else arg for arg in unit["arguments"]]
                    commands.append({"file": header, "directory": unit["directory"], "arguments": args})
        write(root / ".godot/cpp/compile_commands.json", json.dumps(commands, indent=2) + "\n")
        with (root / ".clangd").open("x") as config:
            config.write("CompileFlags:\n  CompilationDatabase: .godot/cpp\n")
    except FileExistsError:
        pass  # Preserve project-specific clangd settings.
    except OSError as error:
        print(f"Could not configure clangd: {error}", file=sys.stderr)


def setup(update=False):
    if not CUSTOM_BINDINGS and (not BINDINGS.exists() or (BINDINGS.is_dir() and not any(BINDINGS.iterdir()))):
        BINDINGS.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=BINDINGS.parent) as tmp:
            checkout = Path(tmp) / "godot-cpp"
            try:
                subprocess.run(["git", "clone", "--depth=1", "--branch", "master", UPSTREAM, checkout], check=True)
            except (OSError, subprocess.CalledProcessError) as error:
                raise SystemExit(
                    "Could not download godot-cpp. Check Git and network access or set GODOT_CPP_PATH."
                ) from error
            if not (checkout / API).is_file():
                raise SystemExit(
                    "The current godot-cpp checkout lacks the 4.7 API. Set GODOT_CPP_PATH to a compatible checkout."
                )
            checkout.rename(BINDINGS)
        return
    if not (BINDINGS / "CMakeLists.txt").is_file() or not (BINDINGS / API).is_file():
        raise SystemExit(f"Expected a godot-cpp checkout with the 4.7 API at {BINDINGS}. Check GODOT_CPP_PATH.")
    if CUSTOM_BINDINGS or not update or not (BINDINGS / ".git").is_dir():
        return

    def git(*args):
        return subprocess.check_output(
            ["git", *args], cwd=BINDINGS, text=True, stderr=subprocess.PIPE, timeout=20
        ).strip()

    # Keep Play and export offline. Only editor builds refresh a clean checkout.
    try:
        if git("branch", "--show-current") not in ("", "master") or git("status", "--porcelain"):
            print("Keeping local godot-cpp changes.")
            return
        git("fetch", "--quiet", "--no-tags", UPSTREAM, "master")
        if git("rev-parse", "HEAD") != git("rev-parse", "FETCH_HEAD"):
            git("cat-file", "-e", f"FETCH_HEAD:{API}")
            git("merge", "--ff-only", "FETCH_HEAD")
            print("Updated godot-cpp.")
    except (OSError, subprocess.SubprocessError) as error:
        reason = (
            error.stderr.strip().splitlines()[0]
            if isinstance(error, subprocess.CalledProcessError) and error.stderr
            else str(error)
        )
        print(f"Keeping the installed godot-cpp checkout. Update skipped ({reason}).", file=sys.stderr)


CACHE = ".godot/cpp"
DESCRIPTOR = f"res://{CACHE}/game.gdextension"


def descriptor(directory):
    config = '[configuration]\nentry_symbol = "game_library_init"\ncompatibility_minimum = "4.7"\nreloadable = true\n\n[libraries]\n'
    return config + "".join(f'{k} = "res://{directory}/{v}"\n' for k, v in LIBRARIES.items())


def migrate(root, cache):
    legacy = root / "game.cpp.json"
    extension = root / "game.gdextension"
    if not legacy.is_file() or not extension.is_file():
        return
    if extension.read_text() != descriptor("cpp_bin"):
        raise SystemExit("Existing game.gdextension is not the generated Bebix file. Leaving it unchanged.")
    # Only move known artifacts from the previous generator, never arbitrary project files.
    old = root / "cpp_bin"
    output = cache / "bin"
    if old.is_symlink() or output.is_symlink():
        raise SystemExit("Cannot automatically move a linked C++ output directory.")
    output.mkdir(exist_ok=True)
    moves = [(legacy, cache / legacy.name), (extension, cache / extension.name)]
    uid = root / "game.gdextension.uid"
    if uid.is_file():
        moves.append((uid, cache / uid.name))
    moves += [(old / name, output / name) for name in (*LIBRARIES.values(), ".gdignore") if (old / name).is_file()]
    if any(dst.exists() or src.is_symlink() or dst.is_symlink() for src, dst in moves):
        raise SystemExit("Conflicting C++ project files. Check cpp_bin and .godot/cpp before migrating.")
    for src, dst in moves:
        src.rename(dst)
    if old.is_dir() and not any(old.iterdir()):
        old.rmdir()
    write(cache / extension.name, descriptor(f"{CACHE}/bin"))
    listing = root / ".godot/extension_list.cfg"
    if listing.is_file():
        write(
            listing,
            "".join(
                (DESCRIPTOR if line == "res://game.gdextension" else line) + "\n"
                for line in listing.read_text().splitlines()
            ),
        )


def script_header(source):
    if source.suffix == ".cpp":
        for suffix in (".h", ".hpp"):
            header = source.with_suffix(suffix)
            if header.is_file():
                return header
    return source


def discover(root, previous, paired):
    scripts = {}
    for source in project_files(root, (".hpp", ".cpp")):
        header = script_header(source)
        if source.suffix == ".hpp" and source.with_suffix(".cpp").is_file():
            continue
        if header.is_symlink():
            continue
        declaration = re.sub(r"/\*.*?\*/|//[^\n]*", "", header.read_text(errors="replace"), flags=re.S)
        match = DECLARATION.search(declaration)
        if not match or not re.search(r"\bclass\s+" + re.escape(match[1]) + r"(?:\s+final)?\s*:", declaration):
            continue
        path = source.relative_to(root).as_posix()
        if scripts.setdefault(match[1], path) != path:
            raise SystemExit(f"Duplicate C++ class {match[1]}")
    # An incomplete save or syntax error should fail compilation without
    # detaching a script from its nodes. A deleted .h of a pair is different.
    for name, path in previous.items():
        source = root / path
        if (
            source.suffix in (".cpp", ".hpp")
            and source.is_file()
            and source.resolve().is_relative_to(root)
            and name not in scripts
            and path not in scripts.values()
        ):
            if source.suffix == ".hpp" and source.with_suffix(".cpp").is_file():
                continue
            if path not in paired or script_header(source) != source:
                scripts[name] = path
    return scripts


# Skip quoted values (including multiline shader code) and comments. Only edit
# the type attribute in a node declaration, preserving UIDs and all properties.
NODE_TAG = re.compile(r'(?m)^\[node (?:[^"\r\n]|"(?:[^"\\]|\\.)*")*\](?=\r?$)|"(?:[^"\\]|\\.)*"|;[^\n]*')
ATTRIBUTE = re.compile(r' (type|instance|instance_placeholder)=("(?:[^"\\]|\\.)*"|ExtResource\()|"(?:[^"\\]|\\.)*"')
DECLARATION = re.compile(r"\bGDCLASS\s*\(\s*(\w+)\s*,\s*(?:godot::)?(\w+)\s*\)")


def project_files(root, suffixes):
    for folder, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if not d.startswith(".")]
        if ".gdignore" in files:
            dirs.clear()
            continue
        for filename in sorted(files):
            path = Path(folder) / filename
            if filename.endswith(suffixes) and not path.is_symlink():
                yield path


def detach_scripts(root, removed):
    def restore(match):
        tag = match[0]
        if not tag.startswith("[node "):
            return tag
        attrs = {m[1]: m for m in ATTRIBUTE.finditer(tag) if m[1]}
        field = attrs.get("type")
        if not field or field[2][1:-1] not in removed:
            return tag
        base = removed[field[2][1:-1]]
        replacement = "" if "instance" in attrs or "instance_placeholder" in attrs else f' type="{base}"'
        return tag[: field.start()] + replacement + tag[field.end() :]

    for scene in project_files(root, ".tscn"):
        data = scene.read_bytes()
        if not any(f'type="{name}"'.encode() in data for name in removed):
            continue
        updated = NODE_TAG.sub(restore, data.decode()).encode()
        if updated != data:
            with tempfile.NamedTemporaryFile(dir=scene.parent, delete=False) as temp:
                temp.write(updated)
            temporary = Path(temp.name)
            try:
                shutil.copymode(scene, temporary)
                if scene.read_bytes() != data:
                    raise SystemExit(f"Scene changed during C++ script removal: {scene}")
                temporary.replace(scene)
                print("res://" + scene.relative_to(root).as_posix())
            finally:
                temporary.unlink(missing_ok=True)


def prepare(root, legacy_bases=None):
    cache = root / CACHE
    cache.mkdir(parents=True, exist_ok=True)
    migrate(root, cache)
    manifest = cache / "game.cpp.json"
    base_file = cache / "bases.json"
    bases = json.loads(base_file.read_text()) if base_file.exists() else (legacy_bases or {})
    previous = json.loads(manifest.read_text()) if manifest.exists() else {}
    pairs = cache / "pairs.json"
    paired = json.loads(pairs.read_text()) if pairs.exists() else [p for p in previous.values() if p.endswith(".cpp")]
    scripts = discover(root, previous, paired)
    paired = [path for path in scripts.values() if script_header(root / path) != root / path]
    for name, path in scripts.items():
        header = script_header(root / path)
        match = DECLARATION.search(header.read_text(errors="replace"))
        if match and match[1] == name:
            bases[name] = match[2]
    removed = {name: base for name, base in bases.items() if name not in scripts and base.isidentifier()}
    if removed:
        detach_scripts(root, removed)
        if not scripts:
            listing = root / ".godot/extension_list.cfg"
            if listing.exists():
                write(
                    listing,
                    "".join(line for line in listing.read_text().splitlines(True) if line.strip() != DESCRIPTOR),
                )
            write(cache / "compile_commands.json", "[]\n")
    write(manifest, json.dumps(scripts, indent=4) + "\n")
    write(base_file, json.dumps({k: v for k, v in bases.items() if k in scripts}, indent=4) + "\n")
    write(pairs, json.dumps(paired, indent=4) + "\n")
    return scripts


def create_file(path, content):
    with path.open("x") as file:
        file.write(content)


def create(root, scripts, path, name, base):
    source = (root / path).resolve()
    if (
        not source.is_relative_to(root)
        or source.suffix not in (".hpp", ".cpp")
        or "]]" in str(source)
        or any(c in str(source) for c in '"\n;\\')
    ):
        raise SystemExit("Choose a .hpp or .cpp path inside the project.")
    header = source if source.suffix == ".hpp" else source.with_suffix(".h")
    manifest = root / CACHE / "game.cpp.json"
    if scripts.get(name) == path:
        return
    if name in scripts or path in scripts.values():
        raise SystemExit(f"Duplicate C++ class or source path for {name}")
    if source.exists() or header.exists():
        raise SystemExit("C++ source or header already exists. Choose a different name.")
    api = json.loads((BINDINGS / API).read_text())
    classes = {cls["name"]: cls for cls in api["classes"]}
    ancestor = base
    while ancestor in classes and ancestor != "Node":
        ancestor = classes[ancestor].get("inherits")
    if ancestor != "Node" or name in classes or not name.isidentifier():
        raise SystemExit("Choose a new class name and a native Node base supported by godot-cpp.")
    sys.path.insert(0, str(BINDINGS))
    from binding_generator import camel_to_snake

    source.parent.mkdir(parents=True, exist_ok=True)
    preamble = f"#pragma once\n\n#include <godot_cpp/classes/{camel_to_snake(base)}.hpp>\n\n"
    if source.suffix == ".hpp":
        create_file(
            header,
            preamble
            + f"""namespace godot
{{

class {name} : public {base}
{{
    GDCLASS({name}, {base})

  protected:
    static void _bind_methods()
    {{
    }}

  public:
    void _ready() override
    {{
    }}

    void _process(double delta) override
    {{
    }}
}};

}} // namespace godot
""",
        )
    else:
        create_file(
            header,
            preamble
            + f"""class {name} : public godot::{base} {{
    GDCLASS({name}, godot::{base})

private:
    // Member variables and helpers.

protected:
    static void _bind_methods();

public:
    void _ready() override;
    void _process(double delta) override;
}};
""",
        )
        create_file(
            source,
            f"""#include "{header.name}"

using namespace godot;

void {name}::_bind_methods() {{
}}

void {name}::_ready() {{
}}

void {name}::_process(double delta) {{
}}
""",
        )
    scripts[name] = path
    if source.suffix == ".cpp":
        pairs = manifest.with_name("pairs.json")
        write(pairs, json.dumps([*json.loads(pairs.read_text()), path], indent=4) + "\n")
    base_file = manifest.with_name("bases.json")
    bases = json.loads(base_file.read_text())
    bases[name] = base
    write(base_file, json.dumps(bases, indent=4) + "\n")
    write(manifest, json.dumps(scripts, indent=4) + "\n")


def build(args):
    root = Path(args.project).resolve()
    scripts = prepare(root)

    if args.sync and not scripts:
        return
    if not args.static or scripts:
        setup(update=False)
    if args.create:
        create(root, scripts, *args.create)
    output = root / CACHE / "bin"
    output.mkdir(exist_ok=True)
    write(output / ".gdignore", "")
    target = args.target
    library = LIBRARIES[target]
    generator = (
        "Ninja" if args.backend == "ninja" or (args.backend == "auto" and shutil.which("ninja")) else "Unix Makefiles"
    )
    folder = root / ".godot/cpp" / target
    if args.static:
        mode = "debug" if args.debug else "release"
        folder = root / CACHE / "static" / mode / target
        if args.dlink:
            folder /= "dlink"
        filenames = {
            "windows": "game.exe",
            "linux": "game",
            "web": "game.zip",
            "android": "libgodot_android.so",
        }
        destination = folder / filenames[target.partition(".")[0]]
        if not scripts:
            from static_export import link_template

            link_template(args, folder, destination, has_game=False)
            return
        folder /= "build"
    if generator != "Ninja":
        folder /= "make"
    if target.startswith("linux") and args.compiler != "c++":
        folder /= args.compiler
    folder.mkdir(exist_ok=True, parents=True)
    includes = "#include <godot_cpp/godot.hpp>\n"
    registrations = []
    sources = []
    for name, path in scripts.items():
        source = (root / path).resolve()
        if (
            not name.isascii()
            or not name.isidentifier()
            or not source.is_relative_to(root)
            or "]]" in str(source)
            or any(c in str(source) for c in '"\n;\\')
        ):
            raise SystemExit("Invalid C++ source path or class name.")
        includes += f'#include "{script_header(source)}"\n'
        registrations.append(f"    GDREGISTER_RUNTIME_CLASS({name});")
        if source.suffix == ".cpp" and script_header(source) != source:
            sources.append(f"  [[{source}]]")
    symbol = "bebix_game_initialize" if args.static else "GDE_EXPORT game_library_init"
    entry = ENTRY.replace("ENTRY_POINT", symbol).replace("REGISTRATIONS", "\n".join(registrations))
    write(folder / "register.cpp", includes + entry)
    write(folder / "sources.cmake", "set(GAME_SOURCES\n" + "\n".join(sources) + "\n)\n")
    options = {
        "BINDINGS": BINDINGS,
        "GAME_LIBRARY": library,
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_CXX_FLAGS_RELEASE": "-O" + args.optimize,
        "CMAKE_EXPORT_COMPILE_COMMANDS": "ON",
        "CMAKE_CXX_COMPILER_LAUNCHER": "ccache" if args.ccache or (args.static and shutil.which("ccache")) else "",
    }
    if args.static:
        options.update(
            BEBIX_STATIC_GAME="ON",
            BEBIX_PROJECT_ROOT=root,
            BEBIX_DLINK="ON" if args.dlink else "OFF",
            GODOTCPP_USE_HOT_RELOAD="OFF",
            GODOTCPP_TARGET="template_debug" if args.debug else "template_release",
        )
    ndk = None
    command = ["cmake"]
    if target.startswith("windows"):
        tools = Path(os.environ.get("LLVM_MINGW_ROOT", "/opt/llvm-mingw")) / "bin"
        options.update(
            CMAKE_SYSTEM_NAME="Windows",
            CMAKE_SYSTEM_PROCESSOR="x86_64",
            CMAKE_CXX_COMPILER=tools / "x86_64-w64-mingw32-clang++",
            CMAKE_RC_COMPILER=tools / "x86_64-w64-mingw32-windres",
        )
    elif target.startswith("android"):
        ndk = (
            os.environ.get("ANDROID_NDK_HOME")
            or Path(args.sdk or os.environ.get("ANDROID_HOME", "")) / "ndk/29.0.14206865"
        )
        ndk = Path(ndk).resolve()
        options.update(
            CMAKE_TOOLCHAIN_FILE=ndk / "build/cmake/android.toolchain.cmake",
            ANDROID_ABI=ABIS[target.split(".")[1]],
            ANDROID_PLATFORM="android-24",
            ANDROID_STL="c++_shared",
        )
    elif target.startswith("web"):
        command.insert(0, "emcmake")
        options.update(GODOTCPP_THREADS="ON" if ".threads." in target else "OFF")
    else:
        options.update(
            CMAKE_CXX_COMPILER=shutil.which(args.compiler) or args.compiler,
            CMAKE_SHARED_LINKER_FLAGS="-fuse-ld=" + args.linker if args.linker else "",
        )
    config = command + ["-S", HERE, "-B", folder, "-G", generator] + [f"-D{k}={v}" for k, v in options.items()]
    # Ninja and Make track CMake input changes. Reconfigure explicitly only when options change.
    stamp = folder / "configuration.json"
    fingerprint = json.dumps(list(map(str, config)))
    if not stamp.exists() or stamp.read_text() != fingerprint or not (folder / "CMakeCache.txt").exists():
        subprocess.run(config, check=True)
        write(stamp, fingerprint)
    try:
        subprocess.run(["cmake", "--build", folder, "--parallel", str(args.jobs)], check=True)
    finally:
        # CMake may regenerate the database before a source file fails to compile.
        if not args.static and target == "linux.x86_64":
            configure_clangd(root, folder, scripts)
    if args.static:
        from static_export import link_template

        link_template(args, folder, destination, ndk)
        return
    destination = output / library
    if not destination.exists() or not filecmp.cmp(folder / library, destination, shallow=False):
        temporary = output / (library + ".tmp")
        shutil.copyfile(folder / library, temporary)
        # Godot compares mtimes at second precision when checking for a reload.
        if destination.exists() and int(temporary.stat().st_mtime) == int(destination.stat().st_mtime):
            stamp = int(temporary.stat().st_mtime) + 1
            os.utime(temporary, (stamp, stamp))
        temporary.replace(destination)
    write(root / CACHE / "game.gdextension", descriptor(f"{CACHE}/bin"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("project", nargs="?")
    parser.add_argument("--key-file")
    parser.add_argument("--static", action="store_true")
    parser.add_argument("--debug", action="store_true")
    parser.add_argument("--dlink", action="store_true")
    parser.add_argument("--editor-log")
    parser.add_argument("--sync", action="store_true")
    parser.add_argument("--prepare", action="store_true")
    parser.add_argument("--legacy-bases", type=json.loads)
    parser.add_argument("--setup", action="store_true")
    parser.add_argument("--create", nargs=3)
    parser.add_argument("--target", choices=LIBRARIES, default="linux.x86_64")
    parser.add_argument("--sdk")
    parser.add_argument("--compiler", choices=("c++", "clang++", "g++"), default="c++")
    parser.add_argument("--backend", default="auto")
    parser.add_argument("--linker", default="")
    parser.add_argument("--jobs", type=int, default=6)
    parser.add_argument("--optimize", default="0")
    parser.add_argument("--ccache", action="store_true")
    args = parser.parse_args()
    if args.editor_log:
        with open(args.editor_log, "w") as log:
            os.dup2(log.fileno(), 1)
            os.dup2(log.fileno(), 2)
    if args.prepare:
        prepare(Path(args.project).resolve(), args.legacy_bases)
        sys.exit(0)
    if args.setup:
        setup(update=True)
    if args.project:
        try:
            build(args)
        except subprocess.CalledProcessError as error:
            raise SystemExit(error.returncode) from error
