platform = "linuxbsd"
target = "editor"

use_llvm = "yes"
linker = "mold"

optimize = "debug"
lto = "none"
debug_symbols = "no"
dev_build = "no"

scu_build = "yes"
scu_limit = 8

wayland = "yes"
x11 = "yes"
