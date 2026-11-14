cmake_minimum_required(VERSION 3.14) # 提升至 3.14 以支援更完善的子專案結構
project(Jet)

# Same option names/defaults as turbo/CMakeLists.txt, so the CPU/fbarebones
# dev copies under include/ (sections 6/7 below) behave identically to
# Turbo's own build. Only WITH_NNV/TURBO_NO_ENTAILED_PROP_REMOVAL/
# TURBO_IPC_ABSTRACT_DOMAIN/WITH_XCSP3PARSER actually affect anything here
# (turbo.cpp-specific options like TURBO_VERBOSE/WITH_ASAN are kept for
# parity but only matter once fbarebones/cpu sources are compiled).
option(TURBO_VERBOSE "Compile with verbose output" ON)
option(WITH_ASAN "Compile with the Address Sanitizer to check for memory corruption errors" OFF)
# Defaults to OFF here (turbo defaults ON): lala/XCSP3_parser.hpp breaks
# battery::string resolution in jet's minimal CPU/fbarebones dev copies, and
# jet doesn't use XCSP3 for NN verification anyway.
option(WITH_XCSP3PARSER "Add support for parsing XCSP3 .xml files" OFF)
option(WITH_NNV "Add support for neural network verification .onnx and .vnnlib" ON)
option(NO_CONCURRENT_MANAGED_MEMORY "Add support for platform not supporting concurrent managed access to memory on GPUs (use pinned memory instead)." OFF)
option(TURBO_IPC_ABSTRACT_DOMAIN "Use the interval propagator completion (PC) abstract domain instead of PIR." OFF)
option(TURBO_NO_ENTAILED_PROP_REMOVAL "Do not remove the entailed propagators." ON)

# Width of the interval bounds used by the cpu/fbarebones backends. With
# WITH_NNV these are *floating-point* bounds (common_solving.hpp's FItv), so
# 32 means float and 64 means double. float carries ~7 significant digits,
# which is not enough to refute a property that holds by less than one ulp:
# e.g. with X_0 = 0.3333333432674407959, float gives 3*X_0 in
# [1 .. 1.0000001192], so `Y_0 = 3*X_0 - 1 <= 0` survives as the point box
# Y_0 = [0..0] and is reported as a solution, whereas double computes
# 3*X_0 = 1.0000000298023223877 exactly and refutes it. Prefer 64 for
# verification; 32 is faster and packs better on a GPU.
set(JET_ITV_BITS 32 CACHE STRING "Bit width of interval bounds for the cpu/fbarebones backends (16, 32 or 64)")
set_property(CACHE JET_ITV_BITS PROPERTY STRINGS 16 32 64)

# Compile definitions gated by the options above, same as turbo/CMakeLists.txt's
# own `if(WITH_NNV) target_compile_definitions(turbo PRIVATE WITH_NNV) endif()`
# pattern — shared between the CPU and fbarebones sections below (6/7).
set(JET_TURBO_OPTION_DEFS "")
if(WITH_NNV)
  list(APPEND JET_TURBO_OPTION_DEFS WITH_NNV)
endif()
if(WITH_XCSP3PARSER)
  list(APPEND JET_TURBO_OPTION_DEFS WITH_XCSP3PARSER)
endif()
if(TURBO_IPC_ABSTRACT_DOMAIN)
  list(APPEND JET_TURBO_OPTION_DEFS TURBO_IPC_ABSTRACT_DOMAIN)
endif()
if(TURBO_NO_ENTAILED_PROP_REMOVAL)
  list(APPEND JET_TURBO_OPTION_DEFS TURBO_NO_ENTAILED_PROP_REMOVAL)
endif()
if(NO_CONCURRENT_MANAGED_MEMORY)
  list(APPEND JET_TURBO_OPTION_DEFS NO_CONCURRENT_MANAGED_MEMORY)
endif()

# Same name/default as turbo/CMakeLists.txt's own `option(GPU "GPU" ON)` —
# controls whether fbarebones (CUDA) is built at all, independently of
# whether src/fbarebones_verifier.cu happens to be present. The cpu-*/gpu-*
# presets (CMakePresets.json) set this explicitly.
option(GPU "Build with CUDA support (needed for fbarebones)" ON)

# cpu/fbarebones (Turbo's CPU/GPU solvers, sections 6/7 below) are dev copies
# of Turbo's own headers under include/ — jet.cpp includes/calls them
# directly (mirroring turbo/src/turbo.cpp's own structure), rather than
# through a separate wrapper translation unit. Detecting them by header
# presence keeps this detachable: drop/restore include/cpu_solving.hpp or
# include/fbarebones_dive_and_solve.hpp without needing to touch this file.
set(JET_CPU_SOLVING_HPP "${CMAKE_CURRENT_LIST_DIR}/include/cpu_solving.hpp")
set(JET_FBAREBONES_HPP "${CMAKE_CURRENT_LIST_DIR}/include/fbarebones_dive_and_solve.hpp")
# lala_parsing (pulled in below whenever either dev copy is present) already
# INTERFACE-provides its own vendored onnx.proto3.pb.cc + protobuf link
# (target_sources(lala_parsing INTERFACE ...) in lala-parsing/CMakeLists.txt)
# — compiled directly into whatever links it. jet's own separate ONNX/
# protobuf vendoring in section 3 below must be skipped in that case, or the
# two copies collide at link time with "multiple definition of ...".
if(EXISTS "${JET_FBAREBONES_HPP}" OR EXISTS "${JET_CPU_SOLVING_HPP}")
  set(JET_USES_LALA_PARSING TRUE)
endif()

if(GPU)
  # Needed whenever GPU is on, regardless of whether fbarebones_dive_and_solve.hpp
  # exists yet: cuda-battery/lala-core/lala-pc each declare their own
  # `project(... LANGUAGES CUDA CXX)` once fetched (section 5 below) as soon
  # as GPU=ON, and CMake's CUDA language detection fails with "No known
  # features for CUDA compiler" if CMAKE_CUDA_ARCHITECTURES isn't set first.
  # There is no physical GPU on this machine to auto-detect an architecture
  # via CMAKE_CUDA_ARCHITECTURES=native, so pick an explicit fallback
  # (overridable).
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    set(CMAKE_CUDA_ARCHITECTURES 80 CACHE STRING "Targeted CUDA architectures (no local GPU to auto-detect from)")
  endif()
  enable_language(CUDA)
endif()

# Same as turbo/CMakeLists.txt's own
# `set_source_files_properties(src/turbo.cpp src/config.cpp PROPERTIES LANGUAGE CUDA)`
# when GPU is on — jet.cpp itself (not a separate wrapper file) needs to be
# compiled by nvcc once it directly includes fbarebones_dive_and_solve.hpp.
# Must happen before add_executable() below.
if(GPU AND EXISTS "${JET_FBAREBONES_HPP}")
  set_source_files_properties(src/jet.cpp src/config.cpp PROPERTIES LANGUAGE CUDA)
endif()

include(CheckCXXCompilerFlag)

# 抑制舊版 GAOL（IBEX 內部依賴）觸發的現代 CMake 附檔名警告
#if(POLICY CMP0115)
#    cmake_policy(SET CMP0115 OLD)
#endif()

# 檢查編譯器是否支援 GCC 15 的專屬參數，支援才加入
# GCC 15 turns Ibex's bundled soplex/datahashtable.h array-assignment into a
# hard error under -Wtemplate-body; downgrade it so the build doesn't require
# patching the system-installed Ibex headers.
check_cxx_compiler_flag("-Wno-error=template-body" COMPILER_SUPPORTS_TEMPLATE_BODY)
if(COMPILER_SUPPORTS_TEMPLATE_BODY)
    # CXX-only: nvcc forwards this to its own host compiler, which may be a
    # different (older) GCC that doesn't recognize -Wtemplate-body at all.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-error=template-body>)
endif()

# 強制關閉所有編譯器優化，回復到最安全的 Debug 狀態
# Only as a fallback default (no FORCE) — CMakePresets.json's cpu-release/
# gpu-release presets set CMAKE_BUILD_TYPE=Release explicitly, and a FORCE
# here would silently override that, making the release presets pointless.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type")
endif()
# Not forcing CMAKE_CXX_FLAGS_RELEASE anymore (was "-O0", i.e. no
# optimization even in Release) so the cpu-release/gpu-release presets'
# CMAKE_BUILD_TYPE=Release actually optimizes; CMake's own default
# (-O3 -DNDEBUG) applies instead. Base -g stays for all configs.
set(CMAKE_CXX_FLAGS "-g" CACHE STRING "Base compiler flags")

set(CMAKE_CXX_STANDARD_REQUIRED ON)
# 或者加入忽略該警告的標籤
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
#add_definitions(-Wno-error=template-body)

# ==============================================================================
# 1. LOCAL IBEX INTEGRATION (免去系統安裝權限限制)
# ==============================================================================
# Optional: an HPC cluster typically won't have Ibex installed at all (it's
# not needed for the cpu/fbarebones backends), so this gracefully degrades to
# "ibex-default"/"ibex-hc4" just not being available, rather than failing the
# whole configure — see JET_WITH_IBEX below and its use in verifier.hpp/jet.cpp.
# set(IBEX_SOURCE_DIR "/project/home/p201230/ibex-lib-ibex-2.9.1")
# add_subdirectory(${IBEX_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/ibex_build)
# Ibex and SCIP are mutually exclusive in the same binary (see the SCIP
# section below): both #define bare TRUE/FALSE macros, which collide once
# both headers land in the same translation unit (verifier.hpp, included
# from jet.cpp). On a machine with both installed, configure two separate
# build directories, one per backend, passing -DJET_DISABLE_IBEX=ON to the
# one that should get scip instead of ibex-default/ibex-hc4, e.g.:
#   cmake -S . -B build/scip -DJET_DISABLE_IBEX=ON ...
option(JET_DISABLE_IBEX "Skip probing for Ibex, so SCIP can be enabled instead (they can't coexist in one binary)" OFF)
# On clusters without an installed Ibex (Aion, MeluXina), point IBEX_SOURCE_DIR
# (env var or -D) at an ibex-lib source tree to build it in-tree instead, e.g.
#   export IBEX_SOURCE_DIR=$HOME/ibex-lib-ibex-2.9.1
# Read from the environment so it survives the presets' `--fresh`.
set(IBEX_SOURCE_DIR "$ENV{IBEX_SOURCE_DIR}" CACHE PATH "ibex-lib source tree to build in-tree (empty: use an installed Ibex)")
if(NOT JET_DISABLE_IBEX)
  if(IBEX_SOURCE_DIR)
    if(NOT EXISTS "${IBEX_SOURCE_DIR}/CMakeLists.txt")
      message(FATAL_ERROR "IBEX_SOURCE_DIR=${IBEX_SOURCE_DIR} is not an ibex-lib source tree (no CMakeLists.txt)")
    endif()
    message(STATUS "ibex: building in-tree from ${IBEX_SOURCE_DIR}")
    add_subdirectory(${IBEX_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/ibex_build)
  else()
    find_package(IBEX QUIET)
  endif()
endif()

# So IDEs (clangd, etc.) get correct include paths for ibex
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include_directories(/usr/include)
link_directories(/usr/lib)

# 建立核心執行檔
add_executable(jet ./src/jet.cpp
	include/ibex.hpp
	include/z3.hpp
	include/gurobi.hpp
	include/scip.hpp)
target_include_directories(jet PRIVATE include)

if(TARGET Ibex::ibex)
  set(JET_WITH_IBEX TRUE)
  target_link_libraries(jet PRIVATE Ibex::ibex)
  get_target_property(IBEX_INCS Ibex::ibex INTERFACE_INCLUDE_DIRECTORIES)
  if(IBEX_INCS)
    target_include_directories(jet PRIVATE ${IBEX_INCS})
  endif()
elseif(TARGET ibex AND NOT JET_DISABLE_IBEX)
  # In-tree build via IBEX_SOURCE_DIR above (same as CMakeLists2.txt).
  set(JET_WITH_IBEX TRUE)
  target_link_libraries(jet PRIVATE ibex)
elseif(NOT JET_DISABLE_IBEX)
  # Fallback: an `ibex` target/library found some other way (e.g. plain
  # find_library, no IBEXConfig.cmake). Only claim success if it's real.
  find_library(JET_IBEX_LIB NAMES ibex)
  if(JET_IBEX_LIB)
    set(JET_WITH_IBEX TRUE)
    target_link_libraries(jet PRIVATE ${JET_IBEX_LIB})
  endif()
endif()

if(JET_WITH_IBEX)
  # Ensure include path is set (needed for ibex namespace / ibex_Setting.h)
  if(NOT IBEX_INCS AND IBEX_INCLUDE_DIRS)
    target_include_directories(jet PRIVATE ${IBEX_INCLUDE_DIRS})
  elseif(NOT IBEX_INCS AND IBEX_INCLUDE_DIR)
    target_include_directories(jet PRIVATE ${IBEX_INCLUDE_DIR})
  endif()
  target_compile_definitions(jet PRIVATE JET_WITH_IBEX)
  message(STATUS "ibex: found, ibex-default/ibex-hc4 backends enabled")
else()
  message(STATUS "ibex: not found, skipping ibex-default/ibex-hc4 backends")
endif()

# ==============================================================================
# 2. GUROBI ON MELUXINA (自動偵測模組環境)
# ==============================================================================
# Optional, same reasoning as Ibex above — see JET_WITH_GUROBI.
set(GUROBI_DIR "$ENV{GUROBI_HOME}")
if(NOT GUROBI_DIR)
    set(GUROBI_DIR "/opt/gurobi1203/linux64") # 備用路徑
endif()

find_library(GUROBI_CPP_LIB NAMES gurobi_c++ HINTS ${GUROBI_DIR} PATH_SUFFIXES lib)
find_library(GUROBI_C_LIB NAMES gurobi gurobi120 gurobi110 HINTS ${GUROBI_DIR} PATH_SUFFIXES lib)

if(NOT GUROBI_CPP_LIB OR NOT GUROBI_C_LIB)
    message(STATUS "gurobi: not found (checked ${GUROBI_DIR}), skipping gurobi backend")
else()
    message(STATUS "gurobi: found at ${GUROBI_DIR}, gurobi backend enabled")
    set(JET_WITH_GUROBI TRUE)
    target_include_directories(jet PRIVATE "${GUROBI_DIR}/include")
    target_link_libraries(jet PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})
    target_compile_definitions(jet PRIVATE JET_WITH_GUROBI)
endif()

# ==============================================================================
# 1.5. SCIP (exact solving mode, for floating-point-sound verification)
# ==============================================================================
# Optional, same reasoning as Ibex/Gurobi above — see JET_WITH_SCIP. Mutually
# exclusive with Ibex in the *same build*: SCIP's headers and Ibex's bundled
# GAOL dependency both #define bare TRUE/FALSE macros, which collide once
# both land in the same translation unit (verifier.hpp, included from
# jet.cpp) — see the comment in verifier.hpp. On a machine with both Ibex and
# SCIP installed, this defaults to Ibex; pass -DJET_DISABLE_IBEX=ON (see
# section 1 above) to a separate build directory to get scip instead of
# ibex-default/ibex-hc4 there, e.g.:
#   cmake -S . -B build/scip -DJET_DISABLE_IBEX=ON ...
if(JET_WITH_IBEX)
  message(STATUS "scip: skipping (mutually exclusive with ibex in the same binary — reconfigure with -DJET_DISABLE_IBEX=ON in a separate build dir to get scip)")
else()
  find_package(SCIP QUIET)
  if(TARGET libscip)
    set(JET_WITH_SCIP TRUE)
    target_link_libraries(jet PRIVATE libscip)
  else()
    find_library(JET_SCIP_LIB NAMES scip)
    find_path(JET_SCIP_INCLUDE_DIR NAMES scip/scip.h)
    if(JET_SCIP_LIB AND JET_SCIP_INCLUDE_DIR)
      set(JET_WITH_SCIP TRUE)
      target_include_directories(jet PRIVATE ${JET_SCIP_INCLUDE_DIR})
      target_link_libraries(jet PRIVATE ${JET_SCIP_LIB})
    endif()
  endif()
  if(JET_WITH_SCIP)
    target_compile_definitions(jet PRIVATE JET_WITH_SCIP)
    message(STATUS "scip: found, scip backend (exact solving mode) enabled")
  else()
    message(STATUS "scip: not found, skipping scip backend")
  endif()
endif()

# ==============================================================================
# 3. THIRD PARTY: PROTOBUF & ONNX
# ==============================================================================
# Skipped when lala_parsing is linked (section 5 below) — it INTERFACE-
# provides its own vendored onnx.proto3.pb.cc + protobuf link, and compiling
# jet's separate copy of the same generated protobuf code alongside it
# causes "multiple definition of ..." at link time (identical symbols).
if(NOT JET_USES_LALA_PARSING)
set(NNV_TOOLS_DIR "${CMAKE_CURRENT_LIST_DIR}/include")
set(PROTOBUF_VERSION 3.19.2)
set(PROTOBUF_DEFAULT_DIR "${NNV_TOOLS_DIR}/protobuf-${PROTOBUF_VERSION}")
if(NOT PROTOBUF_DIR)
  set(PROTOBUF_DIR "${PROTOBUF_DEFAULT_DIR}")
endif()

# Download & build protobuf if missing
if(NOT EXISTS "${PROTOBUF_DIR}/installed/lib/libprotobuf.a")
  message(STATUS "Protobuf not found, installing ...")
  execute_process(COMMAND ${NNV_TOOLS_DIR}/download_protobuf.sh ${PROTOBUF_VERSION})
endif()

add_library(JET_PROTOBUF_LIB SHARED IMPORTED)
set_target_properties(JET_PROTOBUF_LIB PROPERTIES IMPORTED_LOCATION "${PROTOBUF_DIR}/installed/lib/libprotobuf.a")
target_include_directories(JET_PROTOBUF_LIB INTERFACE "${PROTOBUF_DIR}/installed/include")

# ONNX
set(ONNX_VERSION 1.15.0)
set(ONNX_DIR "${NNV_TOOLS_DIR}/onnx-${ONNX_VERSION}")
if(NOT EXISTS "${ONNX_DIR}/onnx.proto3.pb.h")
  message(STATUS "Generating ONNX protobuf file")
  execute_process(COMMAND ${NNV_TOOLS_DIR}/download_onnx.sh ${ONNX_VERSION} ${PROTOBUF_VERSION})
endif()
file(GLOB DEPS_ONNX "${ONNX_DIR}/*.cc")
include_directories(SYSTEM "${ONNX_DIR}" "${PROTOBUF_DIR}/installed/include")
target_include_directories(jet PRIVATE "${PROTOBUF_DIR}/installed/include" "${ONNX_DIR}")
target_include_directories(jet INTERFACE include ${PROTOBUF_DIR}/installed/include ${ONNX_DIR})
target_sources(jet PRIVATE ${DEPS_ONNX})
target_link_libraries(jet PRIVATE JET_PROTOBUF_LIB)
else()
  message(STATUS "protobuf/onnx: reusing lala_parsing's vendored copy instead of jet's own")
endif()

# ==============================================================================
# 4. THIRD PARTY: Z3 & ONNXRUNTIME
# ==============================================================================
# Optional, same reasoning as Ibex/Gurobi above — see JET_WITH_Z3.
find_library(JET_Z3_LIB NAMES z3)
if(JET_Z3_LIB)
  message(STATUS "z3: found, z3 backend enabled")
  set(JET_WITH_Z3 TRUE)
  target_link_libraries(jet PRIVATE ${JET_Z3_LIB})
  target_compile_definitions(jet PRIVATE JET_WITH_Z3)
else()
  message(STATUS "z3: not found, skipping z3 backend")
endif()

## onnxruntime
#get_filename_component(ONNXRUNTIME_ROOT
#  "${CMAKE_CURRENT_LIST_DIR}/include/onnxruntime-linux-x64-gpu-1.26.0"
#  ABSOLUTE
#)
#include_directories(${ONNXRUNTIME_ROOT}/include)
#add_library(ort_cpu SHARED IMPORTED)
#set_target_properties(ort_cpu PROPERTIES
#    IMPORTED_LOCATION "${ONNXRUNTIME_ROOT}/lib/libonnxruntime.so"
#)

#find_package(Threads REQUIRED)
#target_link_libraries(jet PRIVATE ort_cpu Threads::Threads)
##target_link_libraries(jet PRIVATE ort_cpu)

# ==============================================================================
# 5. Shared lala-* deps for Turbo's CPU/GPU solver backends (dev copies under
#    include/, see sections 6/7 below)
# ==============================================================================
# Whole section is skipped when neither dev copy's source file is present —
# see the JET_USES_LALA_PARSING check at the top of this file.
# cpu_verifier.cpp (plain C++) and fbarebones_verifier.cu (CUDA) both need
# lala-pc/lala-parsing/lala-power; fetch them once here.
if(JET_USES_LALA_PARSING)
# Mirrors turbo/CMakeLists.txt's own LOCAL_DEPS=ON recipe: lala-pc,
# lala-parsing and lala-power are sibling directories of jet/ in this
# lattice-land workspace, same as they are siblings of turbo/.
# lala-pc/lala-parsing/lala-power each have their own LOCAL_DEPS option
# controlling whether *their* sub-dependencies (lala-core, cuda-battery, ...)
# also resolve to local sibling dirs vs. a pinned git tag. Force it ON so the
# whole dependency graph is internally consistent with the local checkouts
# (mixing a pinned-tag lala-core with a newer local lala-pc/lala-power is
# what caused "battery::midpoint"/"SimplifierStats::..." API mismatches).
set(LOCAL_DEPS ON CACHE BOOL "Use local sibling lattice-land repos for transitive deps" FORCE)

# cuda-battery/lala-core/lala-pc each have their own `option(GPU "GPU" ON)`
# controlling whether THEY declare `project(... LANGUAGES CUDA CXX)` — but
# option() is a no-op once the cache variable already exists, so the single
# `option(GPU ...)` declared at the top of this file (before FetchContent
# populates them) is the one that actually takes effect everywhere.
include(FetchContent)
FetchContent_Declare(lala_pc      SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../lala-pc/")
FetchContent_Declare(lala_parsing SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../lala-parsing/")
FetchContent_Declare(lala_power   SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../lala-power/")
FetchContent_MakeAvailable(lala_parsing lala_pc lala_power)
endif()

# ==============================================================================
# 6. CPU: Turbo's CPU solver backend (dev copy under include/, see below)
# ==============================================================================
# No CUDA needed at all -- matches how Turbo's own `-arch cpu` mode builds
# without the CUDA language enabled. jet.cpp includes/calls cpu_solve()
# directly (see src/jet.cpp); this section just adds the extra sources/link
# libs it needs. Skipped when include/cpu_solving.hpp isn't present, same
# detachable-dev-copy pattern as fbarebones below.
if(EXISTS "${JET_CPU_SOLVING_HPP}")
  target_sources(jet PRIVATE
    src/config.cpp
    include/cpu_solving.hpp
    include/common_solving.hpp
    include/memory_gpu.hpp
    include/config.hpp
    include/statistics.hpp
    include/nnv.hpp
  )
  target_compile_definitions(jet PRIVATE
    ${JET_TURBO_OPTION_DEFS}
    JET_WITH_CPU_SOLVER
    CUDA_THREADS_PER_BLOCK=256
    TURBO_ITV_BITS=${JET_ITV_BITS}
  )
  target_link_libraries(jet PRIVATE lala_parsing lala_pc lala_power)
  message(STATUS "cpu: include/cpu_solving.hpp found, cpu backend enabled")
else()
  message(STATUS "cpu: include/cpu_solving.hpp not present, skipping cpu backend")
endif()

# ==============================================================================
# 7. FBAREBONES: Turbo's GPU solver backend (dev copy under include/, see below)
# ==============================================================================
# Whole section is skipped when GPU is off or include/fbarebones_dive_and_solve.hpp
# isn't present. No compile probe here (matching turbo, which doesn't have
# one either) — if the local CUDA toolchain can't handle it, the build just
# fails with the real nvcc error, same as it would for turbo.cpp itself.
if(GPU AND EXISTS "${JET_FBAREBONES_HPP}")
# Some older/Ubuntu-packaged CUDA toolkits ship an incomplete libcu++
# snapshot under <toolkit>/include/cuda/std (e.g. missing <cuda/std/numeric>,
# needed by cuda-battery for battery::midpoint). Only fetch+inject NVIDIA's
# own CCCL as a fallback when that's actually the case: newer toolkits (e.g.
# CUDA 12.8, bundling CCCL 2.7.0) already have a complete, internally
# consistent libcu++/cub/thrust set, and forcibly prepending our older
# v2.6.1 libcudacxx headers there creates a *version mismatch* between our
# injected cuda::std and the toolkit's own newer cub/thrust (e.g. "namespace
# cuda::std has no member __accumulator_t", cub/version.cuh static_assert
# failures) — worse than the problem we're trying to work around.
find_package(CUDAToolkit REQUIRED)
set(JET_CUDA_LIBCUDACXX_COMPLETE FALSE)
foreach(_cuda_inc ${CUDAToolkit_INCLUDE_DIRS})
  if(EXISTS "${_cuda_inc}/cuda/std/numeric")
    set(JET_CUDA_LIBCUDACXX_COMPLETE TRUE)
  endif()
endforeach()

if(NOT JET_CUDA_LIBCUDACXX_COMPLETE)
  message(STATUS "fbarebones: CUDA toolkit's bundled libcu++ is incomplete, fetching NVIDIA CCCL v2.6.1 as fallback")
  FetchContent_Declare(
    cccl
    GIT_REPOSITORY "https://github.com/NVIDIA/cccl.git"
    GIT_TAG        v2.6.1
  )
  # Populate (not MakeAvailable): we only need the header tree, not to
  # add_subdirectory() the whole CCCL build (Thrust/CUB/tests/docs).
  FetchContent_GetProperties(cccl)
  if(NOT cccl_POPULATED)
    FetchContent_Populate(cccl)
  endif()
  target_include_directories(jet BEFORE PRIVATE "${cccl_SOURCE_DIR}/libcudacxx/include")
else()
  message(STATUS "fbarebones: CUDA toolkit's bundled libcu++ is complete, using it as-is (no CCCL fallback fetch)")
endif()

# Same vendored ONNXRuntime-GPU build fbarebones_dive_and_solve.hpp hardcodes
# the include path for (lala-parsing/include/lala/onnxruntime-linux-x64-gpu-1.19.2).
get_filename_component(FBAREBONES_ORT_ROOT
  "${CMAKE_CURRENT_LIST_DIR}/../lala-parsing/include/lala/onnxruntime-linux-x64-gpu-1.19.2"
  ABSOLUTE
)

target_sources(jet PRIVATE
  include/fbarebones_dive_and_solve.hpp
  include/common_solving.hpp
  include/memory_gpu.hpp
  include/config.hpp
  include/statistics.hpp
  include/nnv.hpp
)
target_include_directories(jet PRIVATE "${FBAREBONES_ORT_ROOT}/include")
target_compile_definitions(jet PRIVATE
  ${JET_TURBO_OPTION_DEFS}
  JET_WITH_FBAREBONES
  CUDA_THREADS_PER_BLOCK=256
  TURBO_ITV_BITS=${JET_ITV_BITS}
)
add_library(ort_gpu SHARED IMPORTED)
set_target_properties(ort_gpu PROPERTIES
  IMPORTED_LOCATION "${FBAREBONES_ORT_ROOT}/lib/libonnxruntime.so"
)
target_link_libraries(jet PRIVATE lala_parsing lala_pc lala_power ort_gpu cuda cudart)
message(STATUS "fbarebones: include/fbarebones_dive_and_solve.hpp found and GPU=ON, fbarebones backend enabled")
else()
  message(STATUS "fbarebones: GPU is off or include/fbarebones_dive_and_solve.hpp not present, skipping fbarebones backend")
endif()


