# WinUI 3 外壳（apps/launcher）由 MSBuild 构建，见 apps/launcher/SpotSearching.vcxproj。
# 这里只把源码登记到一个不参与构建的 IDE 索引目标，让 CLion 等工具能正确归属与导航。
#
# 注意：HEADER_FILE_ONLY 保证这些文件不会被 CMake 编译；它们需要 MSBuild + WindowsAppSDK
# 才能构建，CMake 侧解析不到 winrt/* 头属于预期现象。

set(SPOT_SHELL_SOURCES
    launcher/main.cpp
    launcher/App.h
    launcher/App.cpp
    launcher/LauncherWindow.h
    launcher/LauncherWindow.cpp
    launcher/ManagerWindow.h
    launcher/ManagerWindow.cpp
    launcher/xaml_loader.h
    launcher/xaml_loader.cpp
    launcher/xaml/LauncherWindow.xaml
    launcher/xaml/ManagerWindow.xaml
    launcher/app_services.h
    launcher/app_services.cpp
    launcher/shell_common.h
    launcher/app.manifest
    launcher/SpotSearching.vcxproj
    launcher/Strings/en-US/Resources.resw
    launcher/Strings/zh-CN/Resources.resw
)

add_library(spot_shell_ide OBJECT EXCLUDE_FROM_ALL ${SPOT_SHELL_SOURCES})

set_source_files_properties(${SPOT_SHELL_SOURCES} PROPERTIES HEADER_FILE_ONLY TRUE)

target_compile_features(spot_shell_ide PRIVATE cxx_std_20)

target_include_directories(spot_shell_ide PRIVATE
    ${CMAKE_SOURCE_DIR}/core/include
    ${CMAKE_SOURCE_DIR}/core/cpp/include
    ${CMAKE_SOURCE_DIR}/platform/windows/include
    ${CMAKE_SOURCE_DIR}/services/include
    ${CMAKE_SOURCE_DIR}/ui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/launcher
)

# 让 IDE 能解析 winrt/* 头（CMake 不参与编译，仅提供索引路径）：
#   1. Windows SDK 的 C++/WinRT 投影，覆盖 winrt/Windows.*
#   2. cppwinrt 为 WinUI 生成的投影，覆盖 winrt/Microsoft.UI.*（需先跑过一次 MSBuild）
file(GLOB _spot_cppwinrt_dirs LIST_DIRECTORIES true
    "C:/Program Files (x86)/Windows Kits/10/Include/*/cppwinrt")
list(SORT _spot_cppwinrt_dirs)
list(REVERSE _spot_cppwinrt_dirs)
if(_spot_cppwinrt_dirs)
    list(GET _spot_cppwinrt_dirs 0 _spot_cppwinrt_dir)
    if(EXISTS "${_spot_cppwinrt_dir}/winrt/Windows.Foundation.h")
        target_include_directories(spot_shell_ide PRIVATE "${_spot_cppwinrt_dir}")
        message(STATUS "IDE 索引：C++/WinRT 投影 ${_spot_cppwinrt_dir}")
    endif()
endif()

file(GLOB _spot_generated_dirs LIST_DIRECTORIES true
    "${CMAKE_CURRENT_SOURCE_DIR}/launcher/obj/x64/*/Generated Files")
list(SORT _spot_generated_dirs)
list(REVERSE _spot_generated_dirs)
if(_spot_generated_dirs)
    list(GET _spot_generated_dirs 0 _spot_generated_dir)
    if(EXISTS "${_spot_generated_dir}/winrt/Microsoft.UI.Xaml.h")
        target_include_directories(spot_shell_ide PRIVATE "${_spot_generated_dir}")
        message(STATUS "IDE 索引：WinUI 投影 ${_spot_generated_dir}")
    endif()
endif()
