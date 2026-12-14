# WinUI 3 外壳（apps/launcher）实际由 MSBuild 构建，见 apps/launcher/SpotSearching.vcxproj。
#
# 这里的目标只为 IDE 服务（CLion 的 C++ 索引/跳转/补全）：把外壳源码登记成一个
# 「有完整编译参数、但永不参与构建」的 OBJECT 目标。
#   * EXCLUDE_FROM_ALL：cmake --build 不会编译它，CI 与 build.ps1 都不受影响；
#   * 不用 HEADER_FILE_ONLY：否则 IDE 拿不到编译参数，会报
#     "Cannot find file 'vector' / Cannot find directory 'spot' / 'winrt'" 之类的告警。
#
# 布局文件、资源与工程文件本身不是编译输入，仍然标记为 HEADER_FILE_ONLY。

# 独立特权索引服务（Windows 服务 + 同名命名管道 IPC）。
# 普通权限的启动器通过命名管道连接它；服务未安装/未启动时自动退回目录采集。
add_executable(spot_index_service index_service/main.cpp)
target_link_libraries(spot_index_service PRIVATE spot_platform)
target_compile_definitions(spot_index_service PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
)
spot_enable_warnings(spot_index_service)
spot_copy_runtime_dlls(spot_index_service)

set(SPOT_SHELL_HEADERS
    launcher/shell_common.h
    launcher/app_services.h
    launcher/App.h
    launcher/LauncherWindow.h
    launcher/ManagerWindow.h
    launcher/icon_provider.h
    launcher/theme.h
    launcher/window_utils.h
    launcher/xaml_loader.h
)

set(SPOT_SHELL_SOURCES
    launcher/main.cpp
    launcher/App.cpp
    launcher/LauncherWindow.cpp
    launcher/ManagerWindow.cpp
    launcher/icon_provider.cpp
    launcher/theme.cpp
    launcher/window_utils.cpp
    launcher/xaml_loader.cpp
    launcher/app_services.cpp
)

# 非编译输入：参与索引展示，但不产生编译命令。
set(SPOT_SHELL_ASSETS
    launcher/xaml/LauncherWindow.xaml
    launcher/xaml/ManagerWindow.xaml
    launcher/app.manifest
    launcher/SpotSearching.vcxproj
    launcher/Strings/en-US/Resources.resw
    launcher/Strings/zh-CN/Resources.resw
)

add_library(spot_shell_ide OBJECT EXCLUDE_FROM_ALL
    ${SPOT_SHELL_HEADERS}
    ${SPOT_SHELL_SOURCES}
    ${SPOT_SHELL_ASSETS}
)

set_source_files_properties(${SPOT_SHELL_ASSETS} PROPERTIES HEADER_FILE_ONLY TRUE)

target_compile_features(spot_shell_ide PRIVATE cxx_std_20)

target_include_directories(spot_shell_ide PRIVATE
    ${CMAKE_SOURCE_DIR}/core/include
    ${CMAKE_SOURCE_DIR}/core/cpp/include
    ${CMAKE_SOURCE_DIR}/platform/windows/include
    ${CMAKE_SOURCE_DIR}/services/include
    ${CMAKE_SOURCE_DIR}/ui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/launcher
)

# 与 SpotSearching.vcxproj 保持一致的宏，避免 IDE 里出现「只在 MSBuild 下成立」的误报。
target_compile_definitions(spot_shell_ide PRIVATE
    WIN32
    _WINDOWS
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    WINRT_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    SPDLOG_COMPILED_LIB
)

if(MSVC)
    target_compile_options(spot_shell_ide PRIVATE /utf-8 /Zc:__cplusplus /bigobj)
endif()

# vcpkg 依赖头（spdlog / yyjson / sqlite3）。
set(SPOT_VCPKG_INCLUDE "${CMAKE_SOURCE_DIR}/out/vcpkg_installed/x64-windows/include")
if(EXISTS "${SPOT_VCPKG_INCLUDE}")
    target_include_directories(spot_shell_ide PRIVATE "${SPOT_VCPKG_INCLUDE}")
endif()

# WindowsAppSDK / WebView2 的 NuGet 头（WinUI 的 interop 头，不含 cppwinrt 投影）。
function(spot_add_nuget_include target pattern)
    file(GLOB _dirs LIST_DIRECTORIES true "${pattern}")
    list(SORT _dirs)
    list(REVERSE _dirs)
    if(_dirs)
        list(GET _dirs 0 _dir)
        if(EXISTS "${_dir}")
            target_include_directories(${target} PRIVATE "${_dir}")
            message(STATUS "IDE 索引：${_dir}")
        endif()
    endif()
endfunction()

spot_add_nuget_include(spot_shell_ide "$ENV{USERPROFILE}/.nuget/packages/microsoft.windowsappsdk/*/include")
spot_add_nuget_include(spot_shell_ide "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*/build/native/include")
spot_add_nuget_include(spot_shell_ide "$ENV{USERPROFILE}/.nuget/packages/microsoft.web.webview2/*/build/native/include-winrt")

# cppwinrt 为 WinUI 生成的投影（winrt/Microsoft.UI.* 与 Windows.* 全都在这里）。
# 该目录由 MSBuild 生成：先跑一次 scripts/build.ps1（或 CLion 的 Run 配置）再重新加载 CMake。
# 必须排在 Windows SDK 的 cppwinrt 之前：两边的 winrt/base.h 版本不同，
# 混用会触发 “Mismatched C++/WinRT headers” 的 static_assert。
set(SPOT_SHELL_GENERATED_DIR "")
file(GLOB _spot_generated_dirs LIST_DIRECTORIES true
    "${CMAKE_CURRENT_SOURCE_DIR}/launcher/obj/x64/*/Generated Files")
list(SORT _spot_generated_dirs)
list(REVERSE _spot_generated_dirs)
if(_spot_generated_dirs)
    list(GET _spot_generated_dirs 0 _spot_generated_dir)
    if(EXISTS "${_spot_generated_dir}/winrt/Microsoft.UI.Xaml.h")
        set(SPOT_SHELL_GENERATED_DIR "${_spot_generated_dir}")
        target_include_directories(spot_shell_ide PRIVATE "${_spot_generated_dir}")
        message(STATUS "IDE 索引：WinUI 投影 ${_spot_generated_dir}")
    endif()
else()
    message(STATUS
        "IDE 索引：尚未找到 WinUI 投影（winrt/Microsoft.UI.*）。"
        "先执行一次 scripts/build.ps1，再重新加载 CMake 项目。")
endif()

# Windows SDK 自带 C++/WinRT 投影：仅在缺少 MSBuild 生成目录时兜底
# （否则两个版本的 base.h 会冲突）。
if(NOT SPOT_SHELL_GENERATED_DIR)
    file(GLOB _spot_cppwinrt_dirs LIST_DIRECTORIES true
        "C:/Program Files (x86)/Windows Kits/10/Include/*/cppwinrt")
    list(SORT _spot_cppwinrt_dirs)
    list(REVERSE _spot_cppwinrt_dirs)
    if(_spot_cppwinrt_dirs)
        list(GET _spot_cppwinrt_dirs 0 _spot_cppwinrt_dir)
        if(EXISTS "${_spot_cppwinrt_dir}/winrt/Windows.Foundation.h")
            target_include_directories(spot_shell_ide PRIVATE "${_spot_cppwinrt_dir}")
            message(STATUS "IDE 索引：C++/WinRT 投影（SDK 兜底）${_spot_cppwinrt_dir}")
        endif()
    endif()
endif()
