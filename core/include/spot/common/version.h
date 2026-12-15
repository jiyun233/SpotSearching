#ifndef SPOT_COMMON_VERSION_H
#define SPOT_COMMON_VERSION_H

/*
 * 产品版本号的唯一来源。
 * scripts/package.ps1 会解析这里的字符串生成安装包与更新清单；
 * 修改版本时同步 CMakeLists.txt 的 project(VERSION) 与 vcpkg.json 的 version-string。
 */
#define SPOT_VERSION_MAJOR 0
#define SPOT_VERSION_MINOR 1
#define SPOT_VERSION_PATCH 0
#define SPOT_VERSION_STRING "0.1.0"

#endif /* SPOT_COMMON_VERSION_H */
