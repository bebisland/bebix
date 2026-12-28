# bebix

it's just a fork of [godot](https://github.com/godotengine/godot)

## what it does

- linux/wayland first, because that's what i use
- embedded games default to stretch to fit
- vulkan by default, opengl if things go wrong
- removed directx, metal, angle, metalfx, accesskit, webxr & visionos support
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
- macos sdk 26.1
- moltenvk 1.4.1 (macos universal static xcframework)

now do the thing:

```sh
./bebix/build.sh
```

- profiles live in `bebix/profiles/`.
- binaries end up in `bin/`.

### run bebix

```sh
./bin/godot.linuxbsd.editor.x86_64.llvm --project-manager --display-driver wayland
```

## license & stuff

same licenses & md files as in [godot's repo](https://github.com/godotengine/godot). go check those out.

same as licenses & md files at , check out those

it's their engine, i'm just messing with it.

## about ai

well, i really hate ai, but yeah, i've used it. i try not to let it take over, and i've been crying the whole time (sob sob).