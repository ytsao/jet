cmake_minimum_required(VERSION 3.10)
project(Project)

# When no build type is set, default to Debug so breakpoints work in the IDE
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0" CACHE STRING "C++ flags for Debug")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# 或者加入忽略該警告的標籤
add_definitions(-Wno-error=template-body)

# So IDEs (clangd, etc.) get correct include paths for ibex
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include_directories(/usr/include)
link_directories(/usr/lib)
add_executable(gurobi_unsound ./gurobi_unsound.cpp)

# Gurobi 
set(GUROBI_DIR "/opt/gurobi1203/linux64")
include_directories(${GUROBI_DIR}/include)
find_library(GUROBI_CPP_LIB NAMES gurobi_c++ PATHS "${GUROBI_DIR}/lib")
find_library(GUROBI_C_LIB NAMES gurobi120 PATHS "${GUROBI_DIR}/lib") # 120 代表 12.0 版本

target_link_libraries(gurobi_unsound PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})

# IBEX-based verifier: checks a Gurobi candidate solution with rigorous
# (outward-rounded) interval arithmetic to certify whether it actually
# satisfies the exact (non-approximated) constraint system.
find_package(IBEX)
add_executable(ibex_verify ./ibex_verify.cpp)
if(TARGET Ibex::ibex)
  target_link_libraries(ibex_verify PRIVATE Ibex::ibex)
else()
  target_link_libraries(ibex_verify PRIVATE ibex)
endif()
target_link_libraries(ibex_verify PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})

# Demonstrates a genuine Gurobi soundness gap: an honestly/correctly
# formulated, ill-conditioned linear system (no injected bug) whose exact
# algebraic solution Gurobi's own floating-point presolve/simplex fails to
# find, reporting GRB_INFEASIBLE instead.
add_executable(gurobi_nn_unsound ./gurobi_nn_unsound.cpp)
target_link_libraries(gurobi_nn_unsound PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})

# Solves the SAME standard-form robustness query as gurobi_nn_unsound.cpp
# with IBEX's rigorous interval arithmetic instead of Gurobi, to check
# whether IBEX has any analogous soundness issue on the same setting.
add_executable(ibex_nn_sound ./ibex_nn_sound.cpp)
if(TARGET Ibex::ibex)
  target_link_libraries(ibex_nn_sound PRIVATE Ibex::ibex)
else()
  target_link_libraries(ibex_nn_sound PRIVATE ibex)
endif()