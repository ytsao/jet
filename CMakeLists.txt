cmake_minimum_required(VERSION 3.10)
project(Jet)

# When no build type is set, default to Debug so breakpoints work in the IDE
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0" CACHE STRING "C++ flags for Debug")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# 或者加入忽略該警告的標籤
add_definitions(-Wno-error=template-body)

find_package(IBEX REQUIRED)
#find_package(SCIP REQUIRED)
#find_package(GCG REQUIRED)

# So IDEs (clangd, etc.) get correct include paths for ibex
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include_directories(/usr/include)
link_directories(/usr/lib)
add_executable(jet ./src/jet.cpp
        include/ibex.hpp
        include/gurobi.hpp
#        include/scip.hpp
        include/z3.hpp)
target_include_directories(jet PRIVATE include)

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

# Z3 
target_link_libraries(jet PRIVATE z3)

# Gurobi 
# set(GUROBI_DIR "/opt/gurobi1203/linux64")
# include_directories(${GUROBI_DIR}/include)
# find_library(GUROBI_CPP_LIB NAMES gurobi_c++ PATHS "${GUROBI_DIR}/lib")
# find_library(GUROBI_C_LIB NAMES gurobi120 PATHS "${GUROBI_DIR}/lib") # 120 代表 12.0 版本

# target_link_libraries(jet PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})


if(NOT DEFINED GUROBI_DIR)
  if(DEFINED ENV{GUROBI_HOME})
    set(GUROBI_DIR "$ENV{GUROBI_HOME}")
  else()
    set(GUROBI_DIR "/opt/gurobi1203/linux64")
  endif()
endif()

message(STATUS "Using Gurobi directory: ${GUROBI_DIR}")

# 引入標頭檔路徑
target_include_directories(jet PRIVATE "${GUROBI_DIR}/include")

# 尋找 C++ 庫
find_library(GUROBI_CPP_LIB NAMES gurobi_c++ PATHS "${GUROBI_DIR}/lib" NO_DEFAULT_PATH)

# 修正：讓 CMake 自動尋找包含完整版本號的 C 庫，避免抓錯
find_library(GUROBI_C_LIB 
             NAMES gurobi120 gurobi libgurobi120.so.12.0.3
             PATHS "${GUROBI_DIR}/lib" 
             NO_DEFAULT_PATH)

# 偵錯檢查：確保編譯前就發現路徑是否有抓錯
message(STATUS "Found Gurobi CPP Lib: ${GUROBI_CPP_LIB}")
message(STATUS "Found Gurobi C Lib: ${GUROBI_C_LIB}")

target_link_libraries(jet PRIVATE ${GUROBI_CPP_LIB} ${GUROBI_C_LIB})

# onnxruntime
get_filename_component(ONNXRUNTIME_ROOT 
  "${CMAKE_CURRENT_LIST_DIR}/include/onnxruntime-linux-x64-gpu-1.26.0" 
  ABSOLUTE
)
include_directories(${ONNXRUNTIME_ROOT}/include)
add_library(ort_cpu SHARED IMPORTED)
set_target_properties(ort_cpu PROPERTIES
    IMPORTED_LOCATION "${ONNXRUNTIME_ROOT}/lib/libonnxruntime.so"
)
target_link_libraries(jet PRIVATE ort_cpu)