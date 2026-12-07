<#
.SYNOPSIS
    运行 CTest 测试套件。

.EXAMPLE
    ./scripts/test.ps1
    ./scripts/test.ps1 -Config Debug -NoBuild
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'Debug',

    [switch]$NoBuild
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$presetMap = @{ Debug = 'debug'; Release = 'release'; RelWithDebInfo = 'relwithdebinfo' }
$preset = $presetMap[$Config]
$buildDir = Join-Path $root "out\build\$preset"

if (-not $NoBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Config $Config -SkipUi
}

if (-not (Test-Path $buildDir)) {
    throw "构建目录不存在：$buildDir"
}

# ctest 与 cmake 同目录；解析一次，避免依赖 PATH。
$ctest = (Get-Command ctest -ErrorAction SilentlyContinue).Source
if (-not $ctest) {
    $cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
    if ($cmake) {
        $ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
    }
}
if (-not $ctest -or -not (Test-Path $ctest)) {
    throw '未找到 ctest.exe，请确认 CMake 已安装且在 PATH 中。'
}

& $ctest --test-dir $buildDir --output-on-failure
if ($LASTEXITCODE -ne 0) {
    exit 1
}
