# CMake + Ninja front end for the native build. The build steps themselves are the project's
# Python / shell tools (they rewrite and normalize objects, generate the game data from your ROM,
# and drive the link); CMake orders them, passes the toolchain and runs them incrementally.
#
#   cmake --preset windows-i686 -DALBW_ROM="C:/path/to/your USA game.3ds"
#   cmake --build --preset windows-i686            -> build/win/lorule.exe (+ SDL3.dll)
#
#   cmake --preset linux-x86 -DALBW_ROM=/path/to/game.3ds
#   cmake --build --preset linux-x86               -> build/albw (Linux ELF, as ./build.sh)
#
# The ROM is only read (tools/extract_code.py writes build/rom/<region>_code.bin); after the first
# build ALBW_ROM may be left empty. See docs/BUILDING.md.
cmake_minimum_required(VERSION 3.25)
project(albw NONE)

find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
include(ProcessorCount)
ProcessorCount(_ncpu)
if(_ncpu EQUAL 0)
  set(_ncpu 4)
endif()

set(ALBW_TARGET "" CACHE STRING "windows = standalone PE (i686), linux = Linux ELF (i386)")
set_property(CACHE ALBW_TARGET PROPERTY STRINGS windows linux)
set(ALBW_ROM "" CACHE FILEPATH "Your decrypted .3ds (read only; needed for the first build)")
set(ALBW_JOBS "${_ncpu}" CACHE STRING "Parallel compile jobs of the Python build steps")
set(ALBW_LLVM_MINGW "${CMAKE_SOURCE_DIR}/build/toolchains/llvm-mingw-20261117-ucrt-x86_64" CACHE PATH
    "LLVM-MinGW root (windows target); empty = use the clang on PATH")
option(ALBW_FETCH_TOOLCHAIN "Download LLVM-MinGW 20261117 into build/toolchains when it is missing (Windows host)" ON)

if(NOT ALBW_TARGET)
  if(CMAKE_HOST_WIN32)
    set(ALBW_TARGET windows)
  else()
    set(ALBW_TARGET linux)
  endif()
endif()
if(NOT ALBW_TARGET MATCHES "^(windows|linux)$")
  message(FATAL_ERROR "ALBW_TARGET must be windows or linux (got '${ALBW_TARGET}')")
endif()

set(SRC "${CMAKE_SOURCE_DIR}")
set(PY "${Python3_EXECUTABLE}")

# ------------------------------------------------------------------ 1. the game code from your ROM
set(_region_file "${SRC}/build/rom/region")
set(_extract_stamp "${SRC}/build/rom/extract.stamp")
if(ALBW_ROM)
  if(NOT EXISTS "${ALBW_ROM}")
    message(FATAL_ERROR "ALBW_ROM: ${ALBW_ROM} does not exist")
  endif()
  add_custom_command(
    OUTPUT "${_extract_stamp}"
    COMMAND "${PY}" tools/extract_code.py "${ALBW_ROM}" --region-out build/rom/region
    COMMAND "${CMAKE_COMMAND}" -E touch "${_extract_stamp}"
    DEPENDS "${ALBW_ROM}" "${SRC}/tools/extract_code.py" "${SRC}/tools/gamecode.py"
    WORKING_DIRECTORY "${SRC}"
    COMMENT "Reading the game code from your ROM"
    VERBATIM)
elseif(EXISTS "${_region_file}")
  add_custom_command(
    OUTPUT "${_extract_stamp}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${_extract_stamp}"
    DEPENDS "${_region_file}"
    COMMENT "Using the game code extracted earlier (build/rom)"
    VERBATIM)
else()
  message(FATAL_ERROR "First build: pass -DALBW_ROM=<your decrypted .3ds> (the USA or European release)")
endif()
add_custom_target(albw_code DEPENDS "${_extract_stamp}")

# ------------------------------------------------------------------ 2. the target's build
if(ALBW_TARGET STREQUAL "windows")
  # the LLVM-MinGW tools first on PATH for every step (clang, ld.lld, llvm-objdump, llvm-nm)
  set(_env "${CMAKE_COMMAND}" -E env)
  if(ALBW_LLVM_MINGW)
    list(APPEND _env --modify "PATH=path_list_prepend:${ALBW_LLVM_MINGW}/bin")
  endif()
  set(_fetch_tc "")
  if(ALBW_FETCH_TOOLCHAIN AND CMAKE_HOST_WIN32 AND ALBW_LLVM_MINGW STREQUAL "${SRC}/build/toolchains/llvm-mingw-20261117-ucrt-x86_64")
    set(_fetch_tc --toolchain)
  endif()
  set(_sdl_lib "${SRC}/build/win-deps/SDL3-3.4.20/i686-w64-mingw32/lib/libSDL3.dll.a")
  set(_zlib_lib "${SRC}/build/win-deps/zlib-i686/lib/libz.a")
  add_custom_command(
    OUTPUT "${_sdl_lib}" "${_zlib_lib}"
    COMMAND ${_env} "${PY}" tools/win_deps.py ${_fetch_tc}
    DEPENDS "${SRC}/tools/win_deps.py"
    WORKING_DIRECTORY "${SRC}"
    COMMENT "SDL3 + zlib for Windows (build/win-deps)"
    VERBATIM)
  add_custom_target(albw_win_deps DEPENDS "${_sdl_lib}" "${_zlib_lib}")

  # decompiled game code -> normalized COFF objects (incremental inside the tool)
  add_custom_target(albw_decomp
    COMMAND ${_env} "${PY}" tools/build_decomp.py --arch windows --snapshot decomp --jobs ${ALBW_JOBS}
    BYPRODUCTS "${SRC}/build/decomp-windows/report.json"
    WORKING_DIRECTORY "${SRC}"
    COMMENT "Compiling the decompiled game code (i686 COFF)"
    USES_TERMINAL VERBATIM)
  add_dependencies(albw_decomp albw_code albw_win_deps)

  # native layer + game data + adapters + link -> build/win/lorule.exe
  add_custom_target(albw ALL
    COMMAND ${_env} "${PY}" tools/link_pe.py --jobs ${ALBW_JOBS} --out build/win/lorule.exe
    BYPRODUCTS "${SRC}/build/win/lorule.exe" "${SRC}/build/win/SDL3.dll"
    WORKING_DIRECTORY "${SRC}"
    COMMENT "Linking the Windows game (build/win/lorule.exe)"
    USES_TERMINAL VERBATIM)
  add_dependencies(albw albw_decomp)
else()
  # Linux: the same steps ./build.sh runs after installing packages (tools/link.sh unchanged)
  find_program(BASH bash REQUIRED)
  add_custom_target(albw_decomp
    COMMAND "${PY}" tools/build_decomp.py --snapshot decomp --jobs ${ALBW_JOBS}
    BYPRODUCTS "${SRC}/build/decomp/report.json"
    WORKING_DIRECTORY "${SRC}"
    COMMENT "Compiling the decompiled game code (i386 ELF)"
    USES_TERMINAL VERBATIM)
  add_dependencies(albw_decomp albw_code)
  add_custom_target(albw ALL
    COMMAND "${CMAKE_COMMAND}" -E env ALBW_FCONV_INTERIM=0 ALBW_JOBS=${ALBW_JOBS} "${BASH}" tools/link.sh
    BYPRODUCTS "${SRC}/build/albw"
    WORKING_DIRECTORY "${SRC}"
    COMMENT "Linking the Linux game (build/albw)"
    USES_TERMINAL VERBATIM)
  add_dependencies(albw albw_decomp)
endif()
