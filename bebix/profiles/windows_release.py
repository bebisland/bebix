platform = "windows"
target = "template_release"
arch = "x86_64"

use_mingw = "yes"
use_llvm = "yes"

production = "yes"
optimize = "speed"
lto = "full"
debug_symbols = "no"

scu_build = "yes"
scu_limit = 8

vulkan = "yes"
opengl3 = "yes"
