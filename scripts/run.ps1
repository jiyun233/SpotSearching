<#
.SYNOPSIS
    构建并启动 SpotSearching（CLion 运行按钮与手动调试共用）。

.DESCRIPTION
    先调用 scripts/build.ps1 完成原生库 + WinUI 外壳构建，再启动 exe。
    外壳使用运行时 XAML，VS Build Tools 即可构建，无需完整 Visual Studio。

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
    Write-Host '  请先执行 scripts/build.ps1 -Config ' -NoNewline -ForegroundColor Yellow
    Write-Host $Config -NoNewline -ForegroundColor Yellow
    Write-Host ' 完成外壳构建' -ForegroundColor Yellow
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
