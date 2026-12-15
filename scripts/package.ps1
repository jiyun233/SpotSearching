<#
.SYNOPSIS
    生成可分发产物：便携 zip、Inno Setup 安装包、更新清单与 SHA-256。

.DESCRIPTION
    1. 构建（默认 Release）原生库与 WinUI 外壳；
    2. 收集 exe、WinAppSDK 自包含 DLL、vcpkg DLL、XAML、resources.pri 与 VC++ 运行库；
    3. 生成便携 zip；
    4. 找到 Inno Setup 时编译安装包（找不到只在 -RequireInstaller 下失败）；
    5. 生成 latest.json（自动更新清单）与 SHA256SUMS.txt。

    安装包按当前用户安装到 %LOCALAPPDATA%\Programs\SpotSearching，不需要管理员权限。
    解锁回滚：安装器会把自身复制到 %LOCALAPPDATA%\SpotSearching\update\cache，
    应用在“高级”页列出低于当前版本的安装包，可一键回滚。

.PARAMETER Config
    Debug / Release / RelWithDebInfo。

.PARAMETER Channel
    写进更新清单的发布通道：stable / beta。

.PARAMETER BaseUrl
    发布资源的基础 URL（HTTPS）。为空时清单里使用安装包文件名，便于本地/内网分发。

.PARAMETER RequireInstaller
    找不到 Inno Setup 或编译失败时直接报错（CI 使用）。

.PARAMETER RequireSignature
    在清单里标记 signatureRequired=true；应用会要求安装包具备有效的 Authenticode 签名。

.EXAMPLE
    ./scripts/package.ps1 -Config Release
    ./scripts/package.ps1 -Config Release -Channel beta -BaseUrl https://example.com/spotsearching/releases
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'Release',

    [ValidateSet('stable', 'beta')]
    [string]$Channel = 'stable',

    [string]$BaseUrl = '',
    [string]$OutputDir = '',

    [switch]$SkipBuild,
    [switch]$SkipInstaller,
    [switch]$RequireInstaller,
    [switch]$RequireSignature
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

function Get-ProductVersion {
    $header = Join-Path $root 'core\include\spot\common\version.h'
    $text = Get-Content -LiteralPath $header -Raw
    if ($text -notmatch 'SPOT_VERSION_STRING\s+"([^"]+)"') {
        throw "无法从 $header 解析 SPOT_VERSION_STRING。"
    }
    return $Matches[1]
}

function Get-FourPartVersion {
    param([Parameter(Mandatory = $true)][string]$Version)

    $parts = $Version.Split('.')
    if ($parts.Count -gt 4 -or ($parts | Where-Object { $_ -notmatch '^\d+$' })) {
        throw "版本号 $Version 必须是 1~4 段数字（Inno Setup VersionInfoVersion 要求）。"
    }
    while ($parts.Count -lt 4) {
        $parts += '0'
    }
    return ($parts -join '.')
}

function Get-Sha256 {
    param([Parameter(Mandatory = $true)][string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Find-VcRuntimeDirectory {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vsPath = ''
    if (Test-Path $vswhere) {
        $vsPath = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
                -property installationPath).Trim()
    }
    if (-not $vsPath) {
        return $null
    }
    $redistRoot = Join-Path $vsPath 'VC\Redist\MSVC'
    if (-not (Test-Path $redistRoot)) {
        return $null
    }
    # v145 之类的别名目录只有 vc_redist.exe；只接受真正带 CRT DLL 的 x64 目录。
    $crtDirs = foreach ($versionDir in Get-ChildItem $redistRoot -Directory -ErrorAction SilentlyContinue) {
        $x64 = Join-Path $versionDir.FullName 'x64'
        if (Test-Path $x64) {
            Get-ChildItem $x64 -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue |
                Where-Object { Test-Path (Join-Path $_.FullName 'vcruntime140.dll') }
        }
    }
    $crt = $crtDirs | Sort-Object { [version]$_.Parent.Parent.Name } -Descending -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($crt) {
        return $crt.FullName
    }
    return $null
}

function Find-InnoCompiler {
    $candidates = @(
        $env:INNO_SETUP_ISCC,
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'),
        (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 5\ISCC.exe')
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path $candidate)) {
            return $candidate
        }
    }
    $command = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($command) {
        return $command.Source
    }
    return $null
}

$version = Get-ProductVersion
$versionQuad = Get-FourPartVersion -Version $version
if (-not $OutputDir) {
    $OutputDir = Join-Path $root 'out\package'
}

if (-not $SkipBuild) {
    Write-Host "==> 构建 $Config（原生层 + WinUI 外壳）" -ForegroundColor Cyan
    & (Join-Path $PSScriptRoot 'build.ps1') -Config $Config
}

$source = Join-Path $root "apps\launcher\x64\$Config"
$exe = Join-Path $source 'SpotSearching.exe'
if (-not (Test-Path $exe)) {
    throw "未找到外壳产物：$exe。请先执行 scripts/build.ps1 -Config $Config。"
}

$stage = Join-Path $OutputDir 'stage'
if (Test-Path $stage) {
    Remove-Item $stage -Recurse -Force
}
New-Item -ItemType Directory -Path $stage -Force | Out-Null

Write-Host "==> 收集应用文件到 $stage" -ForegroundColor Cyan
Copy-Item -Path (Join-Path $source '*') -Destination $stage -Recurse -Force
$excluded = @('.pdb', '.ilk', '.exp', '.obj', '.tlog', '.iobj', '.ipdb', '.lib')
Get-ChildItem $stage -Recurse -File | Where-Object { $excluded -contains $_.Extension } | Remove-Item -Force

Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination $stage -Force
if (-not (Test-Path (Join-Path $stage 'spot_plugin_worker.exe'))) {
    Write-Warning '未找到 spot_plugin_worker.exe：插件宿主将无法启动工作进程。'
}
if (-not (Test-Path (Join-Path $stage 'resources.pri'))) {
    throw '产物缺少 resources.pri（非打包应用的 MRT 资源）。'
}

# VC++ 运行库采用 app-local 部署，保证干净的 Windows 10 1809 无需预装 Redistributable。
$crt = Find-VcRuntimeDirectory
if ($crt) {
    Copy-Item -Path (Join-Path $crt '*.dll') -Destination $stage -Force
    Write-Host "==> 已复制 VC++ 运行库：$crt" -ForegroundColor Cyan
} else {
    Write-Warning '未找到 VC++ Redist（VC\Redist\MSVC），目标机器可能需要预装 VC++ 2015-2022 运行库。'
}

$zipPath = Join-Path $OutputDir "SpotSearching-$version-portable-x64.zip"
if (Test-Path $zipPath) {
    Remove-Item $zipPath -Force
}
Write-Host "==> 生成便携包 $zipPath" -ForegroundColor Cyan
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal

$installerPath = ''
$iscc = $null
if (-not $SkipInstaller) {
    $iscc = Find-InnoCompiler
}
if ($SkipInstaller) {
    Write-Host '==> 已跳过安装包编译（-SkipInstaller）' -ForegroundColor Yellow
} elseif (-not $iscc) {
    $message = '未找到 Inno Setup 6（ISCC.exe）。请安装后重试，或加 -SkipInstaller 只生成便携包。'
    if ($RequireInstaller) {
        throw $message
    }
    Write-Warning $message
} else {
    Write-Host "==> 编译安装包（$iscc）" -ForegroundColor Cyan
    & $iscc "/DAppVersion=$version" "/DAppVersionQuad=$versionQuad" "/DStageDir=$stage" `
        "/DOutputDir=$OutputDir" /Qp (Join-Path $root 'installer\SpotSearching.iss')
    if ($LASTEXITCODE -ne 0) {
        throw 'Inno Setup 编译失败。'
    }
    $installerPath = Join-Path $OutputDir "SpotSearching-Setup-$version.exe"
    if (-not (Test-Path $installerPath)) {
        throw "安装包编译成功但未找到输出：$installerPath"
    }
}

$artifacts = @($zipPath)
if ($installerPath) {
    $artifacts += $installerPath

    $fileName = Split-Path -Leaf $installerPath
    $installerUrl = if ($BaseUrl) {
        $BaseUrl.TrimEnd('/') + '/' + $fileName
    } else {
        $fileName
    }
    $notesUrl = if ($BaseUrl) { $BaseUrl.TrimEnd('/') + "/RELEASE-$version.md" } else { '' }
    $manifest = [ordered]@{
        version           = $version
        channel           = $Channel
        installerUrl      = $installerUrl
        sha256            = Get-Sha256 -Path $installerPath
        notesUrl          = $notesUrl
        minVersion        = ''
        signatureRequired = [bool]$RequireSignature
    } | ConvertTo-Json

    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $manifestPath = Join-Path $OutputDir 'latest.json'
    [System.IO.File]::WriteAllText($manifestPath, $manifest, $utf8)
    [System.IO.File]::WriteAllText((Join-Path $OutputDir "latest-$Channel.json"), $manifest, $utf8)
    Write-Host "==> 更新清单 $manifestPath" -ForegroundColor Cyan
} else {
    Write-Warning '未生成 latest.json：自动更新需要安装包。'
}

$sumLines = foreach ($artifact in $artifacts) {
    "$(Get-Sha256 -Path $artifact)  $(Split-Path -Leaf $artifact)"
}
[System.IO.File]::WriteAllLines((Join-Path $OutputDir 'SHA256SUMS.txt'), $sumLines,
    (New-Object System.Text.UTF8Encoding($false)))

Write-Host ''
Write-Host "打包完成：$version（$Channel）" -ForegroundColor Green
foreach ($artifact in $artifacts) {
    Write-Host "  $artifact" -ForegroundColor Green
}
Write-Host "  产物目录：$OutputDir" -ForegroundColor Green
