<#
.SYNOPSIS
    语法检查（编译 + 警告即错误）与代码风格检查（clang-format / clang-tidy）。

.DESCRIPTION
    默认顺序：编译检查 → clang-format 格式检查；-Tidy 追加 clang-tidy 静态检查。
    clang-format / clang-tidy 优先从 PATH 查找，其次使用 CLion 与 Visual Studio 自带的版本；
    找不到工具时对应步骤标记为跳过（CI 环境会预先安装）。

.PARAMETER SkipBuild
    跳过编译检查（只做风格/静态检查）。

.PARAMETER Tidy
    追加 clang-tidy；需要先配置过 CMake（依赖 compile_commands.json）。

.PARAMETER Config
    Debug / Release / RelWithDebInfo，用于定位编译数据库。

.EXAMPLE
    ./scripts/check.ps1
    ./scripts/check.ps1 -Tidy
    ./scripts/check.ps1 -SkipBuild
#>
[CmdletBinding()]
param(
    [switch]$SkipBuild,
    [switch]$Tidy,

    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'Debug'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$presetMap = @{ Debug = 'debug'; Release = 'release'; RelWithDebInfo = 'relwithdebinfo' }
$preset = $presetMap[$Config]

$failures = New-Object System.Collections.Generic.List[string]

function Find-Tool {
    param([string]$Name)

    $command = Get-Command $Name -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }

    $candidates = @(
        "C:/Program Files/JetBrains/CLion 2026.3.0.1/bin/clang/win/x64/bin/$Name.exe",
        "C:/Program Files/LLVM/bin/$Name.exe",
        (Join-Path $env:USERPROFILE ".local/bin/$Name.exe")
    )
    foreach ($candidate in $candidates) {
        if (Test-Path $candidate) {
            return $candidate
        }
    }

    $vsRoot = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio'
    if (Test-Path $vsRoot) {
        $found = Get-ChildItem $vsRoot -Recurse -Filter "$Name.exe" -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($found) {
            return $found.FullName
        }
    }
    return $null
}

function Get-SourceFiles {
    $tracked = & git ls-files '*.c' '*.h' '*.cpp' '*.hpp'
    if ($LASTEXITCODE -ne 0) {
        throw 'git ls-files 失败，请确认当前目录是 git 仓库。'
    }
    return @($tracked | Where-Object { $_ -and (Test-Path (Join-Path $root $_)) })
}

$files = Get-SourceFiles
Write-Host "源文件：$($files.Count) 个" -ForegroundColor Cyan

# 1) 编译检查：/W4 + /WX
if (-not $SkipBuild) {
    Write-Host '==> 编译检查（警告即错误）' -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot 'build.ps1') -Config $Config -SkipUi -WarningsAsErrors
    if ($LASTEXITCODE -ne 0) {
        $failures.Add('编译检查失败')
    } else {
        Write-Host '编译检查通过' -ForegroundColor Green
    }
}

# 2) 格式检查
$clangFormat = Find-Tool 'clang-format'
if (-not $clangFormat) {
    Write-Warning '未找到 clang-format，跳过格式检查（可 pip install clang-format==18.1.8）。'
} else {
    Write-Host "==> 格式检查（$clangFormat）" -ForegroundColor Cyan
    $formatArgs = @('--dry-run', '--Werror') + $files
    $output = & $clangFormat @formatArgs 2>&1
    if ($LASTEXITCODE -ne 0) {
        $output | ForEach-Object { Write-Host $_ }
        $failures.Add('clang-format 检查未通过（运行 clang-format -i 修正）')
    } else {
        Write-Host '格式检查通过' -ForegroundColor Green
    }
}

# 3) 静态检查（可选）
if ($Tidy) {
    $clangTidy = Find-Tool 'clang-tidy'
    $compileDb = Join-Path $root "out/build/$preset/compile_commands.json"
    if (-not $clangTidy) {
        Write-Warning '未找到 clang-tidy，跳过静态检查。'
    } elseif (-not (Test-Path $compileDb)) {
        Write-Warning "缺少编译数据库（$compileDb），请先运行 scripts/build.ps1。"
    } else {
        Write-Host "==> 静态检查（$clangTidy）" -ForegroundColor Cyan
        $native = $files | Where-Object { $_ -match '^(core|platform|services|ui)/' }
        $output = & $clangTidy -p (Split-Path $compileDb) --quiet $native 2>&1
        $warnings = @($output | Where-Object { $_ -match 'warning:|error:' })
        if ($warnings.Count -gt 0) {
            $warnings | Select-Object -First 40 | ForEach-Object { Write-Host $_ }
            $failures.Add("clang-tidy 报告 $($warnings.Count) 条问题")
        } else {
            Write-Host '静态检查通过' -ForegroundColor Green
        }
    }
}

Write-Host ''
if ($failures.Count -gt 0) {
    Write-Warning "检查未全部通过（$($failures.Count) 项）："
    $failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Yellow }
    exit 1
}

Write-Host '全部检查通过。' -ForegroundColor Green
