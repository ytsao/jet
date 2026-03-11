cmake_minimum_required(VERSION 3.5)
project(MyIbexProject)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# 或者加入忽略該警告的標籤
add_definitions(-Wno-error=template-body)

find_package(IBEX REQUIRED)

# So IDEs (clangd, etc.) get correct include paths for ibex
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(my_solver ./src/main.cpp)

# Use IBEX target (provides includes + link); fallback to ibex for older configs
if(TARGET Ibex::ibex)
  target_link_libraries(my_solver PRIVATE Ibex::ibex)
  get_target_property(IBEX_INCS Ibex::ibex INTERFACE_INCLUDE_DIRECTORIES)
  if(IBEX_INCS)
    target_include_directories(my_solver PRIVATE ${IBEX_INCS})
  endif()
else()
  target_link_libraries(my_solver PRIVATE ibex)
endif()

# Ensure include path is set (needed for ibex namespace / ibex_Setting.h)
if(NOT IBEX_INCS AND IBEX_INCLUDE_DIRS)
  target_include_directories(my_solver PRIVATE ${IBEX_INCLUDE_DIRS})
elseif(NOT IBEX_INCS AND IBEX_INCLUDE_DIR)
  target_include_directories(my_solver PRIVATE ${IBEX_INCLUDE_DIR})
endif()
