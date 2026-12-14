cmake_minimum_required(VERSION 3.14) # 提升至 3.14 以支援更完善的子專案結構
project(Jet)

# Options shared with the GPU solver of JET (solver/, copied from Turbo's `nnv` branch): same names and
# defaults as turbo/CMakeLists.txt.
option(TURBO_VERBOSE "Compile with verbose output" ON)
option(WITH_ASAN "Compile with the Address Sanitizer to check for memory corruption errors" OFF)
# The XCSP3 parser of lala-parsing is not part of third_party/ (not needed for NN verification).
option(WITH_NNV "Add support for neural network verification .onnx and .vnnlib" ON)
option(NO_CONCURRENT_MANAGED_MEMORY "Add support for platform not supporting concurrent managed access to memory on GPUs (use pinned memory instead)." OFF)
option(TURBO_IPC_ABSTRACT_DOMAIN "Use the interval propagator completion (PC) abstract domain instead of PIR." OFF)
option(TURBO_NO_ENTAILED_PROP_REMOVAL "Do not remove the entailed propagators." ON)

# Same name/default as turbo/CMakeLists.txt's own `option(GPU "GPU" ON)`: whether the GPU solver of JET
# (solver/, CUDA) is built. The cpu-*/gpu-* presets (CMakePresets.json) set it explicitly.
option(GPU "Build with CUDA support (needed for the GPU solver in solver/)" ON)

if(GPU)
  # CMAKE_CUDA_ARCHITECTURES must be set before the CUDA language is enabled. There is not always a
  # GPU on the machine that configures (CMAKE_CUDA_ARCHITECTURES=native would fail), so pick an explicit
  # fallback (overridable, e.g. -DCMAKE_CUDA_ARCHITECTURES=native).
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
# For the `jet` target (the Ibex/Z3/Gurobi/SCIP backends). PROTOBUF_DIR is also used by
# third_party/ (lala_parsing of the GPU solver), so protobuf is built once.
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
# 5. The GPU solver of JET (-arch jet and -arch fbarebones)
# ==============================================================================
# solver/: the JET and fbarebones code of Turbo (branch `nnv`); third_party/: the headers of the
# Lattice Land libraries that it includes (cuda-battery, lala-core, lala-interval, lala-pc, lala-power,
# lala-parsing) and cpp-peglib. See VERSIONS.md for the commits they come from. Executable: jet_solver.
if(GPU)
  add_subdirectory(third_party)
  add_subdirectory(solver)
  message(STATUS "jet_solver: GPU=ON, the GPU solver of JET is built (solver/)")
else()
  message(STATUS "jet_solver: GPU=OFF, the GPU solver of JET (solver/) is not built")
endif()
