"""Ninja integration for bebix/build.py. Run from the project root."""

import hashlib
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path


def configure_ninja(env, generator_names):
    from SCons.Tool.ninja_tool.Utils import get_dependencies, get_outputs

    # SCons' default TEMPLATE rule depends on a daemon pidfile that changes
    # every time the graph is regenerated. Batch the Python generators into
    # one SCons invocation instead. SCons handles Value inputs and dependencies
    # between the generated files. Its Ninja rule has restat enabled.
    native_args = [arg for arg in sys.argv[1:] if not arg.startswith("ninja=")]
    outputs = []
    inputs = [env["ninja_file"]]

    def generate(build_env, node):
        first = not outputs
        outputs.extend(get_outputs(node))
        inputs.extend(get_dependencies(node))
        inputs[:] = set(inputs).difference(outputs)
        if first:
            return {
                "rule": "SCONS",
                "outputs": outputs,
                "implicit": inputs,
                "variables": {
                    "description": "Generating sources with SCons",
                    "SCONS_INVOCATION": shlex.join(["scons", "-s", *native_args, "ninja=no"]),
                },
            }

    for name in generator_names:
        env.NinjaRegisterFunctionHandler(name, generate)

    if env["platform"] != "web":
        return

    # The Textfile and Zip actions must not ask SCons to build the linked
    # JS/Wasm again. Ninja already owns those outputs and their dependencies.
    # Ninja sorts inputs. Preserve Textfile's JS order and newline separator.
    env.NinjaRule("WRAP_JS", '(cat "$js" && echo && cat "$engine") > "$out"', "Building $out")
    env.NinjaRule("WEB_ZIP", '"$PYTHON_BIN" -m zipfile -c $out $in', "Archiving $out")

    def textfile(build_env, node):
        if not str(node).endswith(".wrapped.js"):
            return generate(build_env, node)
        js, engine = map(str, node.sources)
        return {
            "rule": "WRAP_JS",
            "outputs": [str(node)],
            "inputs": [js, engine],
            "variables": {"js": js, "engine": engine},
        }

    def archive(build_env, node):
        return {"rule": "WEB_ZIP", "outputs": [str(node)], "inputs": list(map(str, node.sources))}

    env.NinjaRegisterFunctionHandler("_action", textfile)
    env.NinjaRegisterFunctionHandler("zip_builder", archive)


def graph_key(args):
    """Track configuration and glob/SCU membership. Ninja tracks file contents."""
    digest = hashlib.sha256()

    def add(data):
        digest.update(os.fsencode(str(data)) + b"\0")

    add(os.getcwd())
    add(args)
    for name in (
        "PATH",
        "PKG_CONFIG_PATH",
        "MINGW_PREFIX",
        "EM_CONFIG",
        "EM_CACHE",
        "EM_COMPILER_WRAPPER",
        "BUILD_NAME",
        "GODOT_VERSION_STATUS",
        "SCRIPT_AES256_ENCRYPTION_KEY",
        "GODOT_SCRIPT_ENCRYPTION_KEY",
    ):
        add(os.environ.get(name))
    if Path(".git").exists() and shutil.which("git"):
        add(subprocess.check_output(["git", "rev-parse", "HEAD"]).strip())

    for tool in ("scons", "ninja", "clang", "clang++", "ld.lld", "mold", "emcc", "em++", "x86_64-w64-mingw32-clang++"):
        path = shutil.which(tool)
        add(path)
        if path:
            add(os.stat(path).st_mtime_ns)

    for root, dirs, files in os.walk("."):
        dirs[:] = sorted(
            d
            for d in dirs
            if d != "__pycache__" and (not d.startswith(".") or d == ".scu") and not (root == "." and d == "bin")
        )
        for name in sorted(files):
            if name.startswith(".") or name.endswith(".ninja") or (".gen." in name and not root.endswith("/.scu")):
                continue
            path = os.path.join(root, name)
            add(path)
            if name in ("SCsub", "SConstruct") or name.endswith(".py"):
                digest.update(Path(path).read_bytes())
    return digest.hexdigest()


def main(profile, jobs, *args):
    Path(".ninja/manifests").mkdir(parents=True, exist_ok=True)
    manifest = Path(f".ninja/manifests/build.{profile}.ninja")
    state = Path(".ninja") / manifest.name / "configure.key"
    key = graph_key(args)
    needs_stamp = profile in ("web", "web-linked", "web-packed") and not Path("bin/obj/emscripten_version.stamp").is_file()
    if needs_stamp or not manifest.is_file() or not state.is_file() or state.read_text() != key:
        state.unlink(missing_ok=True)
        status = subprocess.call(["scons", *args])
        if status:
            return status
        state.write_text(graph_key(args))
    return subprocess.call(["ninja", "-f", manifest, "-j", jobs])


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
