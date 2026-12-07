<#
.SYNOPSIS
    构建并启动 SpotSearching（CLion 运行按钮与手动调试共用）。

.DESCRIPTION
    先调用 scripts/build.ps1 完成原生库 + WinUI 外壳构建，再启动 exe。
    WinUI 外壳需要 Visual Studio 的「Windows 应用程序开发」工作负载；
    缺少时 build.ps1 会跳过外壳，本脚本会给出明确提示并返回非零退出码。

.PARAMETER Config
    Debug / Release / RelWithDebInfo。

.PARAMETER NoBuild
    跳过构建，直接启动已存在的 exe。

.PARAMETER Wait
    等待应用退出并返回其退出码（便于在运行窗口观察启动阶段日志）。

.EXAMPLE
    ./scripts/run.ps1
    ./scripts/run.ps1 -Config Release -NoBuild
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'Debug',

    [switch]$NoBuild,
    [switch]$Wait
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "apps\launcher\x64\$Config\SpotSearching.exe"

if (-not $NoBuild) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Config $Config
}

if (-not (Test-Path $exe)) {
    Write-Host ''
    Write-Warning "未找到可执行文件：$exe"
    Write-Host '  WinUI 外壳需要 Visual Studio 的「Windows 应用程序开发」工作负载' -ForegroundColor Yellow
    Write-Host '  （提供 UAP 平台与 Windows Store 应用类型工具）。' -ForegroundColor Yellow
    Write-Host '  安装后重新运行本配置；只验证原生库请使用 Test 配置。' -ForegroundColor Yellow
    exit 1
}

Write-Host "==> 启动 $exe" -ForegroundColor Cyan
$process = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -PassThru

if ($Wait) {
    $process.WaitForExit()
    Write-Host "应用已退出，退出码 $($process.ExitCode)。" -ForegroundColor Cyan
    exit $process.ExitCode
}

Write-Host "已启动（PID $($process.Id)）。" -ForegroundColor Green
