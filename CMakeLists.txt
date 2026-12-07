# -----------------------------------------------------------------------------
# X-HiBer-SPIStream
#
# 把 SPI 事务经 X-HiBer-CANStream 透传到对端执行，并计量往返延迟。
#
# 模块（只建当前真正需要的）：
#   xhiber_spis   记录编解码 + 请求/应答配对 + 延迟统计 + 角色（MASTER/SERVANT）
#
# 依赖：X-HiBer-OS、X-HiBer-CANStream（后者间接带入 CANP/CAN）。
# 用法：
#   set(XH_SPIS_LIB_TYPE "STATIC" CACHE STRING "" FORCE)
#   add_subdirectory(submodules/X-HiBer-SPIStream)
#   target_link_libraries(app PRIVATE xhiber_spis)
# -----------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.20)

project(X-HiBer-SPIStream VERSION 0.1.0 LANGUAGES C CXX)

set(XH_SPIS_LIB_TYPE "STATIC" CACHE STRING "X-HiBer-SPIStream library type: STATIC or OBJECT")
set_property(CACHE XH_SPIS_LIB_TYPE PROPERTY STRINGS STATIC OBJECT)

set(XH_SPIS_C_STANDARD 23)
set(XH_SPIS_CXX_STANDARD 17)

if(NOT XH_SPIS_LIB_TYPE MATCHES "^(STATIC|OBJECT)$")
    message(FATAL_ERROR "X-HiBer-SPIStream: XH_SPIS_LIB_TYPE must be STATIC or OBJECT")
endif()

add_library(xhiber_spis ${XH_SPIS_LIB_TYPE}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/module/xh_spis.cpp
)
add_library(XH::spis ALIAS xhiber_spis)

target_include_directories(xhiber_spis PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

set_target_properties(xhiber_spis PROPERTIES
    C_STANDARD ${XH_SPIS_C_STANDARD}
    C_STANDARD_REQUIRED ON
    CXX_STANDARD ${XH_SPIS_CXX_STANDARD}
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE OFF
)

target_compile_definitions(xhiber_spis PUBLIC
    XH_SPIS_VERSION_STRING_VALUE="${PROJECT_VERSION}"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(xhiber_spis PRIVATE -Wall -Wextra)
endif()

# 依赖：OS（时间/临界区）与 CANStream（通道）
if(TARGET xhiber_os)
    target_link_libraries(xhiber_spis PUBLIC xhiber_os)
endif()
if(TARGET xhiber_canstream)
    target_link_libraries(xhiber_spis PUBLIC xhiber_canstream)
endif()
if(TARGET stm32cubemx)
    target_link_libraries(xhiber_spis PRIVATE stm32cubemx)
endif()

message(STATUS "X-HiBer-SPIStream: type = ${XH_SPIS_LIB_TYPE}")
