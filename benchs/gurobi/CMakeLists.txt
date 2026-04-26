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