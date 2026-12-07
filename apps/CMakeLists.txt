# WinUI 3 外壳（apps/launcher）由 MSBuild 构建，见 apps/launcher/SpotSearching.vcxproj。
# 这里只把源码登记到一个不参与构建的 IDE 索引目标，让 CLion 等工具能正确归属与导航。
#
# 注意：HEADER_FILE_ONLY 保证这些文件不会被 CMake 编译；它们需要 MSBuild + WindowsAppSDK
# 才能构建，CMake 侧解析不到 winrt/* 头属于预期现象。

set(SPOT_SHELL_SOURCES
    launcher/App.xaml
    launcher/App.xaml.h
    launcher/App.xaml.cpp
    launcher/LauncherWindow.xaml
    launcher/LauncherWindow.xaml.h
    launcher/LauncherWindow.xaml.cpp
    launcher/ManagerWindow.xaml
    launcher/ManagerWindow.xaml.h
    launcher/ManagerWindow.xaml.cpp
    launcher/app_services.h
    launcher/app_services.cpp
    launcher/pch.h
    launcher/pch.cpp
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
