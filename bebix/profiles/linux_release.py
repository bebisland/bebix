platform = "linuxbsd"
target = "template_release"
arch = "x86_64"

use_llvm = "yes"
linker = "mold"

production = "yes"
optimize = "speed"
lto = "full"
debug_symbols = "no"

scu_build = "yes"
scu_limit = 8

wayland = "yes"
x11 = "yes"
