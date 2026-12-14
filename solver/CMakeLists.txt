# The GPU solver of JET: `-arch jet` and `-arch fbarebones`, copied from Turbo (https://github.com/ptal/turbo,
# branch `nnv`, see VERSIONS.md at the root). The options and compile flags are those of turbo/CMakeLists.txt;
# the dependencies are the copies of third_party/ (add_subdirectory(third_party) must come first).
# Executable: jet_solver (same command-line options as turbo, e.g. `jet_solver -s -v -i -arch jet ...`).
cmake_minimum_required(VERSION 3.24)

option(NO_CONCURRENT_MANAGED_MEMORY "Add support for platform not supporting concurrent managed access to memory on GPUs (use pinned memory instead)." OFF)
option(TURBO_IPC_ABSTRACT_DOMAIN "Use the interval propagator completion (PC) abstract domain instead of PIR." OFF)
option(TURBO_NO_ENTAILED_PROP_REMOVAL "Do not remove the entailed propagators." ON)
option(TURBO_VERBOSE "Compile with verbose output" ON)
option(WITH_ASAN "Compile with the Address Sanitizer to check for memory corruption errors" OFF)
option(JET_SOLVER_WITH_SCIP "Link SCIP (10 or later, built with exact solving) for -under scip of -arch jet. Point CMake to it with -DSCIP_DIR=<prefix>/lib/cmake/scip or -DSCIP_ROOT=<prefix>." ON)

set_source_files_properties(src/main.cpp src/config.cpp PROPERTIES LANGUAGE CUDA)
add_executable(jet_solver src/main.cpp src/config.cpp)
target_include_directories(jet_solver PRIVATE include)
target_compile_options(jet_solver PRIVATE
    "$<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CUDA_COMPILER_ID:NVIDIA>>:SHELL:--ptxas-options=-v>"
    "$<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CUDA_COMPILER_ID:NVIDIA>>:--keep$<$<BOOL:${TURBO_VERBOSE}>:;--verbose>>"
    "$<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CUDA_COMPILER_ID:NVIDIA>,$<CONFIG:Debug>>:-ftemplate-backtrace-limit=0>"
    "$<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CUDA_COMPILER_ID:NVIDIA>>:-lineinfo>"
    "$<$<AND:$<BOOL:${WITH_ASAN}>,$<COMPILE_LANGUAGE:CXX>>:-fsanitize=address>"
    "$<$<AND:$<BOOL:${WITH_ASAN}>,$<COMPILE_LANGUAGE:CUDA>,$<CUDA_COMPILER_ID:NVIDIA>>:SHELL:--compiler-options -fsanitize=address>"
)
target_compile_definitions(jet_solver PRIVATE
  WITH_NNV
  DISABLE_FULL_GPU_SOLVING
  DISABLE_HYBRID_GPU_SOLVING
  CUDA_THREADS_PER_BLOCK=256
  TURBO_ITV_BITS=32
)
if(TURBO_IPC_ABSTRACT_DOMAIN)
  target_compile_definitions(jet_solver PRIVATE TURBO_IPC_ABSTRACT_DOMAIN)
endif()
if(TURBO_NO_ENTAILED_PROP_REMOVAL)
  target_compile_definitions(jet_solver PRIVATE TURBO_NO_ENTAILED_PROP_REMOVAL)
endif()
if(NO_CONCURRENT_MANAGED_MEMORY)
  target_compile_definitions(jet_solver PRIVATE NO_CONCURRENT_MANAGED_MEMORY)
endif()

# -under scip (include/jet_scip.hpp): SCIP in exact mode searches the nodes of JET for counterexamples.
# The variables are prefixed JET_SOLVER_ so that they do not mix with the SCIP backend of the `jet` target.
if(JET_SOLVER_WITH_SCIP)
  set(SCIP_ROOT "$ENV{SCIP_ROOT}" CACHE PATH "Install prefix of SCIP 10 (exact solving)")
  find_package(SCIP 10 CONFIG QUIET HINTS ${SCIP_ROOT})
  set(JET_SOLVER_SCIP FALSE)
  # SCIP_FOUND (not only TARGET libscip): the root CMakeLists.txt may have imported another SCIP version.
  if(SCIP_FOUND AND TARGET libscip)
    set(JET_SOLVER_SCIP TRUE)
    target_link_libraries(jet_solver PRIVATE libscip)
    set(JET_SOLVER_SCIP_CONFIG_DIRS ${SCIP_INCLUDE_DIRS})
  else()
    find_library(JET_SOLVER_SCIP_LIB NAMES scip HINTS ${SCIP_ROOT} PATH_SUFFIXES lib lib64)
    # scip_exact.h only exists from SCIP 10 on.
    find_path(JET_SOLVER_SCIP_INCLUDE_DIR NAMES scip/scip_exact.h HINTS ${SCIP_ROOT} PATH_SUFFIXES include)
    if(JET_SOLVER_SCIP_LIB AND JET_SOLVER_SCIP_INCLUDE_DIR)
      set(JET_SOLVER_SCIP TRUE)
      target_include_directories(jet_solver PRIVATE ${JET_SOLVER_SCIP_INCLUDE_DIR})
      target_link_libraries(jet_solver PRIVATE ${JET_SOLVER_SCIP_LIB})
      set(JET_SOLVER_SCIP_CONFIG_DIRS ${JET_SOLVER_SCIP_INCLUDE_DIR})
    endif()
  endif()
  # SCIP must have been built with exact solving (cmake -DEXACTSOLVE=ON).
  if(JET_SOLVER_SCIP)
    find_file(JET_SOLVER_SCIP_CONFIG_H scip/config.h PATHS ${JET_SOLVER_SCIP_CONFIG_DIRS} NO_DEFAULT_PATH)
    if(JET_SOLVER_SCIP_CONFIG_H)
      file(STRINGS "${JET_SOLVER_SCIP_CONFIG_H}" JET_SOLVER_SCIP_EXACT REGEX "define SCIP_WITH_EXACTSOLVE")
    endif()
    if(NOT JET_SOLVER_SCIP_EXACT)
      message(WARNING "jet_solver: scip found (${JET_SOLVER_SCIP_CONFIG_H}) but not built with exact solving, -under scip disabled")
      set(JET_SOLVER_SCIP FALSE)
    endif()
  endif()
  if(JET_SOLVER_SCIP)
    message(STATUS "jet_solver: scip found, -under scip (exact solving mode) enabled")
    target_compile_definitions(jet_solver PRIVATE JET_WITH_SCIP)
  else()
    message(STATUS "jet_solver: scip not found, -under scip disabled (set -DSCIP_DIR=<prefix>/lib/cmake/scip or -DSCIP_ROOT=<prefix>)")
  endif()
endif()

target_link_libraries(jet_solver PRIVATE lala_parsing lala_pc lala_power lala_interval cuda cudart)
target_link_options(jet_solver PRIVATE
    $<$<AND:$<BOOL:${WITH_ASAN}>,$<CXX_COMPILER_ID:GNU>>:-fsanitize=address;-static-libasan>
    $<$<AND:$<BOOL:${WITH_ASAN}>,$<CXX_COMPILER_ID:Clang>>:-fsanitize=address>
)
