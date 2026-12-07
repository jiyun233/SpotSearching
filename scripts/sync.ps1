<#
.SYNOPSIS
    把工作区的改动同步到 git（add + commit），并拦截误入库的构建产物。

.DESCRIPTION
    配合 AGENTS.md「提交与同步约束」使用：每次新增/修改文件后运行本脚本，
    保证工作区不留未提交改动。脚本会先扫描改动列表，命中构建产物特征时拒绝提交，
    提示先把规则补进 .gitignore；确认属于例外时用 -Force 跳过。

    只做本地提交，不执行 push。

.PARAMETER Message
    提交信息。缺省时按改动文件数生成 "chore: 同步改动（N 个文件）"。

.PARAMETER Force
    跳过构建产物拦截（仅用于确认过的例外情况）。

.PARAMETER DryRun
    只打印将要提交的改动，不做任何修改。

.EXAMPLE
    ./scripts/sync.ps1
    ./scripts/sync.ps1 -Message "feat(core): 支持拼音首字母"
#>
[CmdletBinding()]
param(
    [string]$Message,
    [switch]$Force,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

# 构建产物特征：命中即认为"不该入库"，应先补 .gitignore
$artifactPatterns = @(
    '(^|/)out/',
    '(^|/)build/',
    '(^|/)cmake-build-[^/]*/',
    '(^|/)\.vcpkg/',
    '(^|/)vcpkg_installed/',
    '(^|/)obj/',
    '(^|/)bin/',
    '(^|/)packages/',
    '(^|/)\.screenshots/',
    '\.(exe|dll|lib|pdb|obj|winmd|pri|xbf|log|ilk|exp|tlog|idb|ipdb|iobj)$'
)

function Test-ArtifactPath {
    param([Parameter(Mandatory = $true)][string]$Path)

    foreach ($pattern in $artifactPatterns) {
        if ($Path -match $pattern) {
            return $true
        }
    }
    return $false
}

function Get-ChangedPaths {
    # porcelain 格式：前两位是状态，第三位是空格，其后是路径
    $lines = & git status --porcelain=v1 -uall
    if ($LASTEXITCODE -ne 0) {
        throw 'git status 执行失败，请确认当前目录是 git 仓库。'
    }
    foreach ($line in $lines) {
        if ($line.Length -le 3) {
            continue
        }
        $path = $line.Substring(3).Trim()
        if ($path -match ' -> ') {
            $path = ($path -split ' -> ')[-1].Trim('"')
        }
        $path.Trim('"')
    }
}

function Assert-NoArtifacts {
    param([string[]]$Paths, [string]$Stage)

    $hits = @($Paths | Where-Object { Test-ArtifactPath -Path $_ })
    if ($hits.Count -eq 0 -or $Force) {
        return $true
    }

    Write-Warning "检测到疑似构建产物（$Stage），已停止同步："
    $hits | ForEach-Object { Write-Host "  $_" -ForegroundColor Yellow }
    Write-Host '请先补全 .gitignore（推荐），确认属于例外时再加 -Force 重试。' -ForegroundColor Yellow
    return $false
}

$changed = @(Get-ChangedPaths)
if ($changed.Count -eq 0) {
    Write-Host '工作区干净，无需同步。' -ForegroundColor Green
    exit 0
}

if ($DryRun) {
    Write-Host "将同步 $($changed.Count) 个文件：" -ForegroundColor Cyan
    $changed | ForEach-Object { Write-Host "  $_" }
    exit 0
}

if (-not (Assert-NoArtifacts -Paths $changed -Stage '提交前')) {
    exit 1
}

& git add -A
if ($LASTEXITCODE -ne 0) {
    throw 'git add 失败。'
}

$staged = @(& git diff --cached --name-only)
if ($staged.Count -eq 0) {
    Write-Host '没有可提交的改动。' -ForegroundColor Green
    exit 0
}

if (-not (Assert-NoArtifacts -Paths $staged -Stage '暂存区')) {
    & git reset --quiet
    exit 1
}

if (-not $Message) {
    $Message = "chore: 同步改动（$($staged.Count) 个文件）"
}

& git commit -m $Message --quiet
if ($LASTEXITCODE -ne 0) {
    throw 'git commit 失败。'
}

Write-Host "已提交：$Message" -ForegroundColor Green
Write-Host "文件数：$($staged.Count)" -ForegroundColor Green
& git log --oneline -1
