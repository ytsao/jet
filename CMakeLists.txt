cmake_minimum_required(VERSION 3.14) # 提升至 3.14 以支援更完善的子專案結構
project(Jet)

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
    add_compile_options(-Wno-error=template-body)
endif()

# 強制關閉所有編譯器優化，回復到最安全的 Debug 狀態
set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
set(CMAKE_CXX_FLAGS_RELEASE "-O0" CACHE STRING "Force no optimization")
set(CMAKE_CXX_FLAGS "-O0 -g" CACHE STRING "Force no optimization")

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

add_library(PROTOBUF_LIB SHARED IMPORTED)
set_target_properties(PROTOBUF_LIB PROPERTIES IMPORTED_LOCATION "${PROTOBUF_DIR}/installed/lib/libprotobuf.a")
target_include_directories(PROTOBUF_LIB INTERFACE "${PROTOBUF_DIR}/installed/include")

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
target_link_libraries(jet PRIVATE PROTOBUF_LIB)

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


