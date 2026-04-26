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

find_package(SCIP REQUIRED)
find_package(GCG REQUIRED)

# So IDEs (clangd, etc.) get correct include paths for ibex
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include_directories(/usr/include)
link_directories(/usr/lib)
add_executable(scip_unsound ./scip_unsound.cpp)

# SCIP + GCG
target_link_libraries(scip_unsound PRIVATE gcg scip)