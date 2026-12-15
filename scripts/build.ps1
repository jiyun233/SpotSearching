<#
.SYNOPSIS
    SpotSearching 统一构建入口。

.DESCRIPTION
    构建分两段：
      1. CMake + Ninja + MSVC 构建 C17 核心、平台层、服务层、UI 逻辑库与测试；
      2. MSBuild 构建 WinUI 3 XAML 外壳（apps/launcher/SpotSearching.vcxproj）。

    通过 VS 自带的 Launch-VsDevShell.ps1 激活 MSVC 环境，不依赖 cmd.exe。
    构建外壳前自动停止当前配置输出路径的运行实例，释放 exe/DLL 文件锁。

.PARAMETER Config
    Debug / Release / RelWithDebInfo，与 CMakePresets.json 一一对应。

.EXAMPLE
    ./scripts/build.ps1 -Config Debug
    ./scripts/build.ps1 -Config Release
    ./scripts/build.ps1 -Config Debug -SkipUi
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'RelWithDebInfo',

    [switch]$SkipUi,
    [switch]$SkipNative,
    [switch]$Clean,

    # 警告视为错误（CI 使用）
    [switch]$WarningsAsErrors
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

$presetMap = @{ Debug = 'debug'; Release = 'release'; RelWithDebInfo = 'relwithdebinfo' }
$preset = $presetMap[$Config]

function Get-VsInstallationPath {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($path) {
            return $path.Trim()
        }
        # 安装/更新 Visual Studio 期间 vswhere 可能临时返回空，退一步不加过滤器再查
        $path = & $vswhere -latest -products * -property installationPath
        if ($path) {
            return $path.Trim()
        }
    }

    # 仍为空时直接扫描磁盘，避免安装期/异常状态下完全无法构建
    $roots = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio'),
        (Join-Path ${env:ProgramFiles} 'Microsoft Visual Studio')
    )
    foreach ($root in $roots) {
        if (-not (Test-Path $root)) {
            continue
        }
        $found = Get-ChildItem $root -Directory -ErrorAction SilentlyContinue |
            ForEach-Object { Get-ChildItem $_.FullName -Directory -ErrorAction SilentlyContinue } |
            Where-Object { Test-Path (Join-Path $_.FullName 'VC\Auxiliary\Build\vcvars64.bat') } |
            Sort-Object FullName -Descending |
            Select-Object -First 1
        if ($found) {
            Write-Warning "vswhere 未返回实例，回退使用：$($found.FullName)"
            return $found.FullName
        }
    }

    throw '未找到 MSVC x64 工具集。请安装 Visual Studio 的“使用 C++ 的桌面开发”工作负载；若正在安装或更新 Visual Studio，请等待完成后再试。'
}

function Import-VcVarsEnvironment {
    <#
      Launch-VsDevShell 不可用时的兜底：直接执行 vcvars64.bat 并导入它设置的环境变量。
      chcp 65001 保证 set 输出不因中文路径被 ANSI 截断。
    #>
    param([Parameter(Mandatory = $true)][string]$VsPath)

    $vcvars = Join-Path $VsPath 'VC\Auxiliary\Build\vcvars64.bat'
    if (-not (Test-Path $vcvars)) {
        throw "未找到 vcvars64.bat：$vcvars"
    }

    Write-Host '==> 通过 vcvars64.bat 导入编译环境' -ForegroundColor Cyan

    $savedEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
        $lines = & cmd.exe /d /c ('chcp 65001>nul && "' + $vcvars + '" >nul && set')
    } finally {
        [Console]::OutputEncoding = $savedEncoding
    }

    foreach ($line in $lines) {
        # 只接收 NAME=VALUE 形式；cmd 的 "=C:=" 之类（以 = 开头）会被跳过。
        if ($line -match '^([^=]+)=(.*)$') {
            Set-Item -Path ('env:' + $matches[1]) -Value $matches[2]
        }
    }
}

function Enter-DevShell {
    param([Parameter(Mandatory = $true)][string]$VsPath)

    $launcher = Join-Path $VsPath 'Common7\Tools\Launch-VsDevShell.ps1'
    if (Test-Path $launcher) {
        # VS 17 的参数名是 -VsInstallPath，VS 18 改成了 -VsInstallationPath；
        # 显式传安装路径可以绕开 vswhere 自动探测（安装期间它会返回空）。
        $parameterNames = (Get-Command $launcher).Parameters.Keys
        $arguments = @{ Arch = 'amd64'; HostArch = 'amd64'; SkipAutomaticLocation = $true }
        if ($parameterNames -contains 'VsInstallationPath') {
            $arguments['VsInstallationPath'] = $VsPath
        } elseif ($parameterNames -contains 'VsInstallPath') {
            $arguments['VsInstallPath'] = $VsPath
        }

        # Windows PowerShell 5.1 按控制台代码页（中文系统是 GBK）解码子进程输出，
        # 而 VS 的安装清单是 UTF-8：中文描述里的破折号会吃掉后面的引号，
        # 让 Launch-VsDevShell 内部的 ConvertFrom-Json 直接失败。这里临时切成 UTF-8。
        $savedEncoding = [Console]::OutputEncoding
        try {
            [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
            & $launcher @arguments | Out-Null
        } catch {
            Write-Warning "Launch-VsDevShell 激活失败：$($_.Exception.Message)"
        } finally {
            [Console]::OutputEncoding = $savedEncoding
        }
    }

    # 激活失败（编码、安装期异常等）时退回 vcvars64.bat，保证构建仍可继续。
    if (-not (Get-Command cl -ErrorAction SilentlyContinue)) {
        Import-VcVarsEnvironment -VsPath $VsPath
    }

    # Ninja 随 VS 的 CMake 组件分发，但不在 dev shell 的 PATH 中。
    $ninjaDir = Join-Path $VsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
    if (Test-Path (Join-Path $ninjaDir 'ninja.exe')) {
        $env:PATH = "$ninjaDir;$env:PATH"
    }

    if (-not (Get-Command cl -ErrorAction SilentlyContinue)) {
        throw 'MSVC 环境激活失败：cl.exe 不在 PATH 中。'
    }
    if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
        throw '未找到 ninja.exe。请在 Visual Studio Installer 中安装“C++ CMake 工具”组件。'
    }
}

function Get-PlatformToolset {
    param([Parameter(Mandatory = $true)][string]$VsPath)

    $roots = Get-ChildItem (Join-Path $VsPath 'MSBuild\Microsoft\VC') -Directory -ErrorAction SilentlyContinue
    $toolsets = foreach ($root in $roots) {
        $path = Join-Path $root.FullName 'Platforms\x64\PlatformToolsets'
        if (Test-Path $path) {
            Get-ChildItem $path -Directory | Select-Object -ExpandProperty Name
        }
    }
    if (-not $toolsets) {
        throw '未找到任何 x64 平台工具集。'
    }
    return ($toolsets | Sort-Object { [int]($_.TrimStart('v')) } -Descending | Select-Object -First 1)
}

function Get-WindowsSdkVersion {
    <#
      .vcxproj 默认写死 10.0.26100.0；CI 或旧机器可能只装了别的版本。
      优先 26100，其次取本机已安装的最高版本，避免 MSB8036。
    #>
    $roots = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\Include'),
        (Join-Path $env:ProgramFiles 'Windows Kits\10\Include')
    )
    $versions = foreach ($root in $roots) {
        if (Test-Path $root) {
            Get-ChildItem $root -Directory -ErrorAction SilentlyContinue |
                Where-Object {
                    $_.Name -match '^10\.0\.\d+\.\d+$' -and (Test-Path (Join-Path $_.FullName 'um\windows.h'))
                } |
                Select-Object -ExpandProperty Name
        }
    }
    if (-not $versions) {
        return $null
    }
    $preferred = $versions | Where-Object { $_ -eq '10.0.26100.0' } | Select-Object -First 1
    if ($preferred) {
        return $preferred
    }
    return ($versions | Sort-Object { [version]$_ } -Descending | Select-Object -First 1)
}

function Ensure-Vcpkg {
    $vcpkgRoot = Join-Path $root '.vcpkg'
    $vcpkgExe = Join-Path $vcpkgRoot 'vcpkg.exe'
    $manifest = Get-Content -LiteralPath (Join-Path $root 'vcpkg.json') -Raw | ConvertFrom-Json
    $baseline = [string]$manifest.'builtin-baseline'
    if ($baseline -notmatch '^[0-9a-fA-F]{40}$') {
        throw 'vcpkg.json 的 builtin-baseline 必须是完整的 40 位 Git 提交哈希。'
    }

    if (-not (Test-Path $vcpkgRoot)) {
        Write-Host "==> 初始化 vcpkg 到 $vcpkgRoot" -ForegroundColor Cyan
        & git clone --depth 1 https://github.com/microsoft/vcpkg.git $vcpkgRoot
        if ($LASTEXITCODE -ne 0) {
            throw 'git clone vcpkg 失败。请确认网络与 git 可用。'
        }
    }

    # 浅克隆只有最新提交；即使 vcpkg.exe 已存在，也必须确保固定 baseline 的文件可读。
    $baselineObject = "${baseline}:versions/baseline.json"
    $null = & git -C $vcpkgRoot rev-parse --verify --quiet $baselineObject
    if ($LASTEXITCODE -ne 0) {
        Write-Host "==> 获取 vcpkg 固定 baseline：$baseline" -ForegroundColor Cyan
        & git -C $vcpkgRoot fetch --depth 1 origin $baseline
        if ($LASTEXITCODE -ne 0) {
            throw "获取 vcpkg baseline $baseline 失败。请确认网络与 git 可用。"
        }
        $null = & git -C $vcpkgRoot rev-parse --verify --quiet $baselineObject
        if ($LASTEXITCODE -ne 0) {
            throw "vcpkg baseline $baseline 中不存在 versions/baseline.json。"
        }
    }

    if (Test-Path $vcpkgExe) {
        return $vcpkgRoot
    }
    & (Join-Path $vcpkgRoot 'bootstrap-vcpkg.bat') -disableMetrics
    if ($LASTEXITCODE -ne 0) {
        throw 'vcpkg bootstrap 失败。'
    }
    return $vcpkgRoot
}

function Stop-RunningLauncher {
    param([Parameter(Mandatory = $true)][string]$ExecutablePath)

    # 只停止本次要覆盖的产物；其他检出目录、安装目录或配置的实例不受影响。
    $running = @(Get-Process -Name 'SpotSearching' -ErrorAction SilentlyContinue |
        Where-Object { [string]::Equals($_.Path, $ExecutablePath, [StringComparison]::OrdinalIgnoreCase) })
    foreach ($process in $running) {
        Write-Host "==> 停止运行中的构建产物（PID $($process.Id)）：$ExecutablePath" -ForegroundColor Cyan
        try {
            if (-not $process.HasExited) {
                Stop-Process -InputObject $process -Force
            }
            if (-not $process.WaitForExit(5000)) {
                throw '等待进程退出超时。'
            }
        } catch {
            throw "无法停止构建产物（PID $($process.Id)），请退出该实例后重试。$($_.Exception.Message)"
        }
    }
}

$vsPath = Get-VsInstallationPath

if ($Clean) {
    $buildRoot = Join-Path $root 'out\build'
    if (Test-Path $buildRoot) {
        Write-Host "==> 清理 $buildRoot" -ForegroundColor Yellow
        Remove-Item $buildRoot -Recurse -Force
    }
}

Enter-DevShell -VsPath $vsPath

if (-not $SkipNative) {
    $null = Ensure-Vcpkg
    Write-Host "==> CMake 配置（preset: $preset）" -ForegroundColor Cyan
    $warningsStance = if ($WarningsAsErrors) { 'ON' } else { 'OFF' }
    & cmake --preset $preset "-DSPOT_WARNINGS_AS_ERRORS=$warningsStance"
    if ($LASTEXITCODE -ne 0) {
        throw 'CMake 配置失败。'
    }

    Write-Host '==> 编译原生库与测试' -ForegroundColor Cyan
    & cmake --build --preset $preset
    if ($LASTEXITCODE -ne 0) {
        throw '原生库编译失败。'
    }
}

if (-not $SkipUi) {
    $libDir = Join-Path $root "out\build\$preset\lib"
    if (-not (Test-Path (Join-Path $libDir 'spot_core.lib'))) {
        throw "未找到原生静态库（$libDir）。请先执行不带 -SkipNative 的构建。"
    }

    $msbuild = Join-Path $vsPath 'MSBuild\Current\Bin\MSBuild.exe'
    if (-not (Test-Path $msbuild)) {
        throw "未找到 MSBuild：$msbuild"
    }

    $exe = Join-Path $root "apps\launcher\x64\$Config\SpotSearching.exe"
    Stop-RunningLauncher -ExecutablePath $exe

    Write-Host "==> MSBuild 构建 WinUI 3 外壳（$Config）" -ForegroundColor Cyan
    $toolset = Get-PlatformToolset -VsPath $vsPath
    $sdk = Get-WindowsSdkVersion
    $msbuildArgs = @(
        (Join-Path $root 'apps\launcher\SpotSearching.vcxproj'),
        '/restore', '/m',
        "/p:Configuration=$Config",
        '/p:Platform=x64',
        "/p:PlatformToolset=$toolset",
        '/v:minimal'
    )
    if ($sdk) {
        Write-Host "    使用 Windows SDK $sdk" -ForegroundColor Cyan
        $msbuildArgs += "/p:WindowsTargetPlatformVersion=$sdk"
    }
    & $msbuild @msbuildArgs
    if ($LASTEXITCODE -ne 0) {
        throw 'WinUI 3 外壳构建失败。查看上方 MSBuild 输出；只想构建原生层请加 -SkipUi。'
    }

    $worker = Join-Path $root "out\build\$preset\bin\spot_plugin_worker.exe"
    if (Test-Path -LiteralPath $worker) {
        $appDir = Join-Path $root "apps\launcher\x64\$Config"
        Copy-Item -LiteralPath $worker -Destination (Join-Path $appDir 'spot_plugin_worker.exe') -Force
    } else {
        Write-Host "警告：未找到 $worker，插件宿主运行时将无法启动工作进程。" -ForegroundColor Yellow
    }
}

Write-Host "构建完成：$Config" -ForegroundColor Green
