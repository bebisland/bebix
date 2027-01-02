# bebix

it's just a fork of [godot](https://github.com/godotengine/godot)

## what it does

- linux/wayland first, because that's what i use
- embedded games default to stretch to fit
- vulkan by default, opengl if things go wrong
- removed deprecated stuff, directx, metal, angle, metalfx, accesskit, webxr, macos, ios & visionos support
    - yeah, i'm deleting the good stuff too if i don't like them
- llvm-based build profiles, ninja integration, ccache support, and thinlto caching for windows & web

## lets go

yoink this:

```sh
git clone https://github.com/bebisland/bebix.git
cd bebix
```

### build bebix

it's for linux. penguin supremacy.

install those:

- fzf
- python
- clang, llvm, llvm-mingw & lld (23.1.7)
- ninja & python-ninja
- ccache
- scons & mold
- emscripten sdk
- android sdk, ndk 29.0.14206865, java 17 & gradle 8.14.5

now do the thing:

```sh
./build
```

- profiles live in `bebix/profiles/`.
- binaries end up in `bin/`.

### run bebix

```sh
./bin/godot.linuxbsd.editor.x86_64.llvm
```

### C++ node classes

Use the Linux x86_64 editor in this checkout. Install CMake 3.22+, Python 3, Git, a C++17 compiler and Ninja or Make. A regular clone or pull followed by `./build editor` is enough. The build downloads [godot-cpp](https://github.com/godotengine/godot-cpp) into `bin/godot-cpp` on first use. Later editor builds check for fast-forward updates that include the 4.7 API. If offline, the build keeps the installed copy.

Creating a class, playing and exporting also download missing bindings but skip update checks. Set `GODOT_CPP_PATH` to use your own compatible checkout without automatic downloads or updates.

Select a native node, choose **Attach Script** and keep **C++** selected. By default the editor creates a single `runner.hpp` with inline methods and registers `RunnerScript` as a native subclass through GDExtension. To split declarations and definitions, enter `runner.cpp` in the path field. This creates both `runner.cpp` and `runner.h`. The dialog shows elapsed time while the build runs in the background. The editor registers gameplay classes with `GDREGISTER_RUNTIME_CLASS` so callbacks run during play. The node keeps its path and children, including on linked scenes such as imported models. Undo restores the original type. Closing the dialog during a build leaves the node unchanged.

You can also use **New Script** in a FileSystem folder. Set **Inherits** to the target node's native type before creating the class. A native subclass of Node cannot replace a Node3D. Drag the `.hpp` or either file in a registered `.cpp` and `.h` pair onto a compatible node or its Inspector **Script** field, or choose **Load** or **Quick Load** in that field. Click the filename to open it. **Clear** restores the native base type. Quick Load indexes C++ sources with a standard `.uid` sidecar.

The editor drops the registration when a script goes missing. For split scripts, removing either file preserves its counterpart. Restore missing custom code from version control. Set the default under **Editor Settings → Text Editor → Behavior → General → Default Script Language**.

Edit the generated files in your C++ editor. Write gameplay code directly inside the public `_ready()` and `_process()` methods in `runner.hpp`. The class lives in the `godot` namespace, so you can use types such as `Vector2` directly. `_bind_methods()` is protected and static. For example, this moves a Node2D.

```cpp
void _process(double delta) override
{
    set_position(get_position() + Vector2(100 * delta, 0));
}
```

Play rebuilds the Linux library. The first build for each target compiles the bindings and can take a while. Subsequent builds reuse `.godot/cpp/`. Linux builds refresh `.godot/cpp/compile_commands.json` and create a project-level `.clangd` if missing so clangd can locate the generated headers. Existing clangd settings are preserved. **Project Settings → C++ → Build** controls Ninja or Make, parallelism, optimization, ccache, logging and the local compiler and linker. Only open trusted projects, since the editor loads native code.

Commit the `.hpp` scripts, any `.cpp` and `.h` pairs and their UID files. The generated manifest, GDExtension descriptor and libraries live under `.godot/cpp/`. Ignore `.godot/`. After cloning a game or clearing its cache, run the following command before opening it. The builder finds the generated `GDCLASS(NameScript, Base)` declarations and older namespace-qualified declarations and rebuilds the manifest and Linux library.

```sh
python3 bebix/cpp/build.py /path/to/game
```

### Exporting from Linux

Build release templates with `./build windows`, `./build web` or `./build android`. The editor looks beside its executable for the matching release template. Custom templates must support GDExtension. **Export Project** compiles the game library for the preset and packages it through Godot's GDExtension exporter.

| Target | Requirements |
| --- | --- |
| Windows x86_64 | LLVM-MinGW under `/opt/llvm-mingw` or `LLVM_MINGW_ROOT`. Distribute the DLL alongside the EXE and include the PCK unless embedded. |
| Web | Install Emscripten with `emcmake`. The Web profile enables dynamic linking. Keep threads off with this template and serve the whole directory over HTTP(S). |
| Android | Configure Java and Android SDK paths in Editor Settings. Use NDK 29.0.14206865 or set `ANDROID_NDK_HOME`. The preset selects the ARM and x86 ABIs. Configure signing before distribution. |

Run `python3 bebix/cpp/smoke.py` to check the Attach Script dialog, editor responsiveness, scene persistence, source visibility, incremental builds, a native Node2D callback and recovery from compiler errors.

## license & stuff

same licenses & md files as in [godot's repo](https://github.com/godotengine/godot). check those out.

it's their engine, i'm just messing with it.

## about ai

well, i really hate ai, but yeah, i've used it. i try not to let it take over, and i've been crying the whole time (sob sob).
