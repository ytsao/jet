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
# Same list, but as "-DNAME" strings for try_compile's COMPILE_DEFINITIONS below.
set(JET_TURBO_OPTION_DEFS_DASH_D "")
foreach(_def ${JET_TURBO_OPTION_DEFS})
  list(APPEND JET_TURBO_OPTION_DEFS_DASH_D "-D${_def}")
endforeach()

# Same name/default as turbo/CMakeLists.txt's own `option(GPU "GPU" ON)` —
# controls whether fbarebones (CUDA) is built at all, independently of
# whether src/fbarebones_verifier.cu happens to be present. The cpu-*/gpu-*
# presets (CMakePresets.json) set this explicitly.
option(GPU "Build with CUDA support (needed for fbarebones)" ON)

# fbarebones (Turbo's GPU solver, see section 5 below) only builds when GPU
# is enabled AND its CUDA source is present — it's being developed as a
# detachable dev copy, so whoever is iterating on it can drop/restore
# src/fbarebones_verifier.cu without needing to touch this file otherwise.
set(JET_FBAREBONES_CU "${CMAKE_CURRENT_LIST_DIR}/src/fbarebones_verifier.cu")
set(JET_CPU_SOLVER_CPP "${CMAKE_CURRENT_LIST_DIR}/src/cpu_verifier.cpp")
# lala_parsing (pulled in below whenever either dev copy is present) already
# INTERFACE-provides its own vendored onnx.proto3.pb.cc + protobuf link
# (target_sources(lala_parsing INTERFACE ...) in lala-parsing/CMakeLists.txt)
# — compiled directly into whatever links it. jet's own separate ONNX/
# protobuf vendoring in section 3 below must be skipped in that case, or the
# two copies collide at link time with "multiple definition of ...".
if(EXISTS "${JET_FBAREBONES_CU}" OR EXISTS "${JET_CPU_SOLVER_CPP}")
  set(JET_USES_LALA_PARSING TRUE)
endif()

if(GPU)
  # Needed whenever GPU is on, regardless of whether fbarebones_verifier.cu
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
# set(IBEX_SOURCE_DIR "/project/home/p201230/ibex-lib-ibex-2.9.1")
# add_subdirectory(${IBEX_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/ibex_build)
find_package(IBEX)

# So IDEs (clangd, etc.) get correct include paths for ibex
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include_directories(/usr/include)
link_directories(/usr/lib)

# 建立核心執行檔
add_executable(jet ./src/jet.cpp
	include/ibex.hpp
	include/z3.hpp
	include/gurobi.hpp)
target_include_directories(jet PRIVATE include)

# 連結本地編譯的 IBEX 庫
# target_link_libraries(jet PRIVATE ibex)
# Use IBEX target (provides includes + link); fallback to ibex for older configs
if(TARGET Ibex::ibex)
  target_link_libraries(jet PRIVATE Ibex::ibex)
  get_target_property(IBEX_INCS Ibex::ibex INTERFACE_INCLUDE_DIRECTORIES)
  if(IBEX_INCS)
    target_include_directories(jet PRIVATE ${IBEX_INCS})
  endif()
else()
  target_link_libraries(jet PRIVATE ibex)
endif()

# Ensure include path is set (needed for ibex namespace / ibex_Setting.h)
if(NOT IBEX_INCS AND IBEX_INCLUDE_DIRS)
  target_include_directories(jet PRIVATE ${IBEX_INCLUDE_DIRS})
elseif(NOT IBEX_INCS AND IBEX_INCLUDE_DIR)
  target_include_directories(jet PRIVATE ${IBEX_INCLUDE_DIR})
endif()


# ==============================================================================
# 2. GUROBI ON MELUXINA (自動偵測模組環境)
# ==============================================================================
set(GUROBI_DIR "$ENV{GUROBI_HOME}")
if(NOT GUROBI_DIR)
    set(GUROBI_DIR "/opt/gurobi1203/linux64") # 備用路徑
endif()
message(STATUS "Using Gurobi directory: ${GUROBI_DIR}")

find_library(GUROBI_CPP_LIB NAMES gurobi_c++ HINTS ${GUROBI_DIR} PATH_SUFFIXES lib)
find_library(GUROBI_C_LIB NAMES gurobi gurobi120 gurobi110 HINTS ${GUROBI_DIR} PATH_SUFFIXES lib)

if(NOT GUROBI_CPP_LIB OR NOT GUROBI_C_LIB)
    message(FATAL_ERROR "Gurobi libraries missing! Checked: ${GUROBI_DIR}")
else()
    message(STATUS "Found GUROBI_CPP_LIB: ${GUROBI_CPP_LIB}")
    message(STATUS "Found GUROBI_C_LIB: ${GUROBI_C_LIB}")
endif()

target_include_directories(jet PRIVATE "${GUROBI_DIR}/include")
target_link_libraries(jet PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})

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
# Z3
target_link_libraries(jet PRIVATE z3)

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
# without the CUDA language enabled. Skipped when src/cpu_verifier.cpp isn't
# present, same detachable-dev-copy pattern as fbarebones below.
if(EXISTS "${JET_CPU_SOLVER_CPP}")
  target_sources(jet PRIVATE
    "${JET_CPU_SOLVER_CPP}"
    src/config.cpp
    include/cpu_verifier.hpp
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
    TURBO_ITV_BITS=32
  )
  target_link_libraries(jet PRIVATE lala_parsing lala_pc lala_power)
else()
  message(STATUS "cpu: src/cpu_verifier.cpp not present, skipping CPU solver backend")
endif()

# ==============================================================================
# 7. FBAREBONES: Turbo's GPU solver backend (dev copy under include/, see below)
# ==============================================================================
# Whole section is skipped when GPU is off or src/fbarebones_verifier.cu
# isn't present — see the GPU option and JET_FBAREBONES_CU check at the top.
if(GPU AND EXISTS "${JET_FBAREBONES_CU}")
# The Ubuntu-packaged nvidia-cuda-toolkit ships an incomplete/older libcu++
# snapshot under /usr/include/cuda/std (e.g. missing <cuda/std/numeric>,
# needed by cuda-battery for battery::midpoint). Fetch NVIDIA's own CCCL and
# put its include dir first on the search path so it shadows the system one.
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

# Same vendored ONNXRuntime-GPU build fbarebones_dive_and_solve.hpp hardcodes
# the include path for (lala-parsing/include/lala/onnxruntime-linux-x64-gpu-1.19.2).
get_filename_component(FBAREBONES_ORT_ROOT
  "${CMAKE_CURRENT_LIST_DIR}/../lala-parsing/include/lala/onnxruntime-linux-x64-gpu-1.19.2"
  ABSOLUTE
)

# Some local CUDA toolchains (e.g. the Ubuntu-packaged nvcc 12.0 used here)
# internally crash ("catastrophic error") on Turbo's heavily templated GPU
# code; a newer toolkit (e.g. the CUDA 12.8 already used for Turbo's own GPU
# build on the cluster) is required. Probe for that at configure time instead
# of hard-failing the whole `jet` build (which would also take down the
# Ibex/Z3/Gurobi backends) when the local toolchain can't handle it.
# try_compile's temp project can't see targets from this build (e.g.
# lala_parsing) via $<TARGET_PROPERTY:...> generator expressions, so resolve
# their include dirs to plain paths here first.
get_target_property(LALA_PARSING_INCS lala_parsing INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(LALA_PC_INCS      lala_pc      INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(LALA_POWER_INCS   lala_power   INTERFACE_INCLUDE_DIRECTORIES)

try_compile(FBAREBONES_CUDA_COMPILES
  "${CMAKE_CURRENT_BINARY_DIR}/fbarebones_probe"
  SOURCES "${JET_FBAREBONES_CU}"
  CXX_STANDARD 20
  CUDA_STANDARD 20
  COMPILE_DEFINITIONS
    "-DCUDA_THREADS_PER_BLOCK=256" "-DTURBO_ITV_BITS=32" ${JET_TURBO_OPTION_DEFS_DASH_D}
  CMAKE_FLAGS
    "-DINCLUDE_DIRECTORIES=${CMAKE_CURRENT_LIST_DIR}/include;${cccl_SOURCE_DIR}/libcudacxx/include;${FBAREBONES_ORT_ROOT}/include;${LALA_PARSING_INCS};${LALA_PC_INCS};${LALA_POWER_INCS}"
  OUTPUT_VARIABLE FBAREBONES_PROBE_LOG
)
if(NOT FBAREBONES_CUDA_COMPILES)
  message(WARNING "fbarebones (Turbo's GPU solver) disabled: local CUDA toolchain failed to compile it. "
                   "This is expected on machines without a recent CUDA toolkit (needs ~12.6+); "
                   "the rest of jet (ibex, z3, gurobi) is unaffected. "
                   "Run `./jet fbarebones ...` on a machine with a capable toolchain (e.g. the cluster).")
else()
  target_sources(jet PRIVATE
    "${JET_FBAREBONES_CU}"
    src/config.cpp
    include/fbarebones_verifier.hpp
    include/fbarebones_dive_and_solve.hpp
    include/common_solving.hpp
    include/memory_gpu.hpp
    include/config.hpp
    include/statistics.hpp
    include/nnv.hpp
  )
  target_include_directories(jet BEFORE PRIVATE "${cccl_SOURCE_DIR}/libcudacxx/include")
  target_include_directories(jet PRIVATE "${FBAREBONES_ORT_ROOT}/include")
  target_compile_definitions(jet PRIVATE
    ${JET_TURBO_OPTION_DEFS}
    JET_WITH_FBAREBONES
    CUDA_THREADS_PER_BLOCK=256
    TURBO_ITV_BITS=32
  )
  add_library(ort_gpu SHARED IMPORTED)
  set_target_properties(ort_gpu PROPERTIES
    IMPORTED_LOCATION "${FBAREBONES_ORT_ROOT}/lib/libonnxruntime.so"
  )
  target_link_libraries(jet PRIVATE lala_parsing lala_pc lala_power ort_gpu cuda cudart)
endif()
else()
  message(STATUS "fbarebones: GPU is off or src/fbarebones_verifier.cu not present, skipping GPU solver backend")
endif()


