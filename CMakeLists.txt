cmake_minimum_required(VERSION 3.16)
project(WebsiteBlockerManager LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_language(RC)

# MSYS2/binutils 的 windres 不支持 GCC 风格的 -MD/-MF 依赖文件选项（CMake 4 默认会注入）
if(NOT MSVC)
    set(CMAKE_DEPFILE_FLAGS_RC "")
endif()

# 图标以 icon.ico.b64 文本保存（便于纯文本仓库分发），缺失或损坏时在本机还原
find_program(WBM_POWERSHELL NAMES pwsh powershell)
if(WBM_POWERSHELL)
    execute_process(
        COMMAND ${WBM_POWERSHELL} -NoProfile -ExecutionPolicy Bypass -File
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/materialize-icon.ps1"
        RESULT_VARIABLE WBM_ICON_RESULT
        OUTPUT_QUIET)
    if(NOT WBM_ICON_RESULT EQUAL 0)
        message(WARNING "icon.ico 还原失败（退出码 ${WBM_ICON_RESULT}）")
    endif()
endif()

# 静态运行库：产物不依赖 VC 运行库 / libstdc++ DLL，便于直接分发
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(WBM_BUILD_TESTS "同时构建 tests/stub_module.cpp（供 tests/m2_tests.ps1 使用）" OFF)

add_executable(manager
    src/main.cpp
    src/backend.cpp
    src/http.cpp
    src/json.cpp
    src/state.cpp
    src/util.cpp
    src/package.cpp
    src/minijson.cpp
    src/semver.cpp
    src/sha256.cpp
    src/job.cpp
    src/pipe.cpp
    src/runtime.cpp
    src/modules.cpp
    src/manager.rc
)

target_compile_definitions(manager PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    # std::getenv 在 MSVC/ucrt 下被标记为不安全函数，这里显式关闭该警告
    _CRT_SECURE_NO_WARNINGS)
# manager.rc 内的 "icon.ico" 通过头文件搜索路径解析（rc.exe / windres 都会接收该目录）
target_include_directories(manager PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(manager PRIVATE winhttp bcrypt)

if(MSVC)
    # /utf-8：源码与执行字符集统一为 UTF-8（中文字面量依赖此项）
    target_compile_options(manager PRIVATE /utf-8 /W4)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(manager PRIVATE -Wall -Wextra)
    target_link_options(manager PRIVATE -static)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # clang 的驱动不支持 -fexec-charset，字符集选项只给 GCC
        target_compile_options(manager PRIVATE -finput-charset=UTF-8 -fexec-charset=UTF-8)
        target_link_options(manager PRIVATE -static-libgcc -static-libstdc++)
    endif()
endif()

set_target_properties(manager PROPERTIES OUTPUT_NAME "manager")

if(WBM_BUILD_TESTS)
    add_executable(stub_module tests/stub_module.cpp)
    target_include_directories(stub_module PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(stub_module PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    if(MSVC)
        target_compile_options(stub_module PRIVATE /utf-8)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_link_options(stub_module PRIVATE -static)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(stub_module PRIVATE -finput-charset=UTF-8 -fexec-charset=UTF-8)
        endif()
    endif()
    set_target_properties(stub_module PROPERTIES OUTPUT_NAME "stub_module")
endif()
