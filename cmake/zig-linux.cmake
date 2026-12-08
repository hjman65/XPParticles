# Local cross-build with Zig (see README "Building locally with Zig").
# Expects wrapper scripts zig-cc-linux / zig-c++-linux / zig-ar / zig-ranlib on PATH
# or in ~/.local/bin, each running "zig <tool> [-target ...]".
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
find_program(ZIG_CC zig-cc-linux HINTS $ENV{HOME}/.local/bin REQUIRED)
find_program(ZIG_CXX zig-c++-linux HINTS $ENV{HOME}/.local/bin REQUIRED)
find_program(ZIG_AR zig-ar HINTS $ENV{HOME}/.local/bin REQUIRED)
find_program(ZIG_RANLIB zig-ranlib HINTS $ENV{HOME}/.local/bin REQUIRED)
set(CMAKE_C_COMPILER ${ZIG_CC})
set(CMAKE_CXX_COMPILER ${ZIG_CXX})
set(CMAKE_AR ${ZIG_AR} CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB ${ZIG_RANLIB} CACHE FILEPATH "" FORCE)
