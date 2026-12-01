param(
    [switch]$InstallLocal,
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"

$Root = $PSScriptRoot
$SdkInclude = Join-Path $Root "third_party\ts3client-pluginsdk\include"
$SdkSrc = Join-Path $Root "third_party\ts3client-pluginsdk\src"
$BuildDir = Join-Path $Root "build"
$LoaderObjDir = Join-Path $BuildDir "loader"
$CoreObjDir = Join-Path $BuildDir "core"
$TestObjDir = Join-Path $BuildDir "tests"
$DistDir = Join-Path $Root "dist"
$ReleaseDir = Join-Path $Root "release"

if (-not (Test-Path (Join-Path $SdkInclude "ts3_functions.h"))) {
    throw "未找到 TS3 Plugin SDK 头文件：$SdkInclude"
}

$PkgIniPath = Join-Path $Root "package.ini"
$PkgIniLines = Get-Content -Path $PkgIniPath -Encoding UTF8
$PluginVersion = ""
$PluginApi = 26
foreach ($line in $PkgIniLines) {
    if ($line -match '^\s*Version\s*=\s*(.+?)\s*$') {
        $PluginVersion = $Matches[1]
    } elseif ($line -match '^\s*Api\s*=\s*(\d+)\s*$') {
        $PluginApi = [int]$Matches[1]
    }
}
if (-not $PluginVersion) {
    throw "未在 package.ini 中找到 Version 字段：$PkgIniPath"
}

$VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $VsWhere)) {
    throw "未找到 vswhere.exe：$VsWhere"
}

$VsPath = & $VsWhere -products * -latest -property installationPath | Select-Object -First 1
if (-not $VsPath) {
    throw "未检测到 Visual Studio / BuildTools 安装。"
}

$VcVars = Join-Path $VsPath "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $VcVars)) {
    throw "未找到 vcvars64.bat：$VcVars"
}

New-Item -ItemType Directory -Force -Path $BuildDir, $LoaderObjDir, $CoreObjDir, $TestObjDir, $DistDir, $ReleaseDir | Out-Null

$CommonFlags = "/nologo /std:c++17 /O2 /MT /W4 /WX /utf-8 /EHsc /DUNICODE /D_UNICODE /I`"$Root\src`""

$RequiredExports = @(
    "ts3plugin_name",
    "ts3plugin_version",
    "ts3plugin_apiVersion",
    "ts3plugin_author",
    "ts3plugin_description",
    "ts3plugin_setFunctionPointers",
    "ts3plugin_init",
    "ts3plugin_shutdown",
    "ts3plugin_offersConfigure",
    "ts3plugin_configure",
    "ts3plugin_registerPluginID",
    "ts3plugin_freeMemory",
    "ts3plugin_initMenus",
    "ts3plugin_onMenuItemEvent",
    "ts3plugin_currentServerConnectionChanged",
    "ts3plugin_onConnectStatusChangeEvent",
    "ts3plugin_onUpdateClientEvent"
)

function Assert-Exports {
    param([string]$DllPath, [string]$Label)
    Write-Host "==> 校验 $Label 导出符号 ..."
    $ExportsOut = cmd /c "call `"$VcVars`" >nul && dumpbin /exports `"$DllPath`""
    if ($LASTEXITCODE -ne 0) {
        throw "dumpbin /exports 执行失败：$DllPath"
    }
    $ExportsText = $ExportsOut -join "`n"
    foreach ($sym in $RequiredExports) {
        if ($ExportsText -notmatch "\b$sym\b") {
            throw "$Label 缺少必需的导出符号：$sym"
        }
    }
    Write-Host "$Label 导出符号校验通过（共 $($RequiredExports.Count) 个符号）。"
}

$LoaderOut = Join-Path $DistDir "steam_game_status_win64.dll"
$LoaderCmd = "call `"$VcVars`" >nul && cl $CommonFlags /I`"$SdkInclude`" /I`"$SdkSrc`" " +
    "`"$Root\src\ab_slot.cpp`" " +
    "`"$Root\src\loader.cpp`" " +
    "/Fo`"$LoaderObjDir\\`" /LD /Fe`"$LoaderOut`" " +
    "/link bcrypt.lib /IMPLIB:`"$LoaderObjDir\steam_game_status_win64.lib`""

Write-Host "==> 编译 Thin Loader (steam_game_status_win64.dll) ..."
cmd /c $LoaderCmd
if ($LASTEXITCODE -ne 0) {
    throw "编译 Thin Loader 失败，退出码：$LASTEXITCODE"
}
Assert-Exports -DllPath $LoaderOut -Label "Thin Loader"

$CoreOut = Join-Path $DistDir "core_win64.dll"
$CoreCmd = "call `"$VcVars`" >nul && cl $CommonFlags /I`"$SdkInclude`" /I`"$SdkSrc`" " +
    "`"$Root\src\ab_slot.cpp`" " +
    "`"$Root\src\nickname_formatter.cpp`" " +
    "`"$Root\src\config.cpp`" " +
    "`"$Root\src\core_updater.cpp`" " +
    "`"$Root\src\idle_detector.cpp`" " +
    "`"$Root\src\process_detector.cpp`" " +
    "`"$Root\src\rules_updater.cpp`" " +
    "`"$Root\src\steam_appinfo.cpp`" " +
    "`"$Root\src\steam_detector.cpp`" " +
    "`"$Root\src\state_controller.cpp`" " +
    "`"$Root\src\plugin.cpp`" " +
    "/Fo`"$CoreObjDir\\`" /LD /Fe`"$CoreOut`" " +
    "/link advapi32.lib user32.lib shell32.lib winhttp.lib winmm.lib bcrypt.lib /IMPLIB:`"$CoreObjDir\core_win64.lib`""

Write-Host "==> 编译核心插件 (core_win64.dll v$PluginVersion) ..."
cmd /c $CoreCmd
if ($LASTEXITCODE -ne 0) {
    throw "编译 core_win64.dll 失败，退出码：$LASTEXITCODE"
}
Assert-Exports -DllPath $CoreOut -Label "core_win64.dll"

$ReleaseCoreDll = Join-Path $ReleaseDir "core_win64.dll"
Copy-Item -Force $CoreOut $ReleaseCoreDll
$CoreSha256 = (Get-FileHash -Algorithm SHA256 $ReleaseCoreDll).Hash.ToLowerInvariant()
$CoreDownloadUrl = "https://git.123213.xyz/xxmod/TSplugins/raw/refs/heads/master/GameStatus/release/core_win64.dll"

$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$ManifestJson = @"
{
  "version": "$PluginVersion",
  "api_version": $PluginApi,
  "url": "$CoreDownloadUrl",
  "sha256": "$CoreSha256"
}
"@
$ManifestJson = ($ManifestJson -replace "`r`n", "`n").TrimEnd() + "`n"
$ReleaseManifestPath = Join-Path $ReleaseDir "manifest.json"
[System.IO.File]::WriteAllText($ReleaseManifestPath, $ManifestJson, $Utf8NoBom)
Write-Host "==> 已生成 release/manifest.json (v$PluginVersion, sha256=$CoreSha256)"

$ActiveSlotTmp = Join-Path $BuildDir "active_slot.ini"
$ActiveSlotContent = "active=a`npending=false`nversion=$PluginVersion`n"
[System.IO.File]::WriteAllText($ActiveSlotTmp, $ActiveSlotContent, $Utf8NoBom)

Write-Host "==> 打包 dist\steam_game_status.ts3_plugin (A/B 槽位版) ..."
$PkgOut = Join-Path $DistDir "steam_game_status.ts3_plugin"
if (Test-Path $PkgOut) {
    Remove-Item -Force $PkgOut
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$Archive = [System.IO.Compression.ZipFile]::Open($PkgOut, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $Archive, $PkgIniPath, "package.ini", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $Archive, $LoaderOut, "plugins/steam_game_status_win64.dll", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $Archive, $CoreOut, "plugins/steam_game_status/slot_a/core_win64.dll", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $Archive, $ActiveSlotTmp, "plugins/steam_game_status/active_slot.ini", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
} finally {
    $Archive.Dispose()
}

$ReadArchive = [System.IO.Compression.ZipFile]::OpenRead($PkgOut)
try {
    $EntryNames = $ReadArchive.Entries | ForEach-Object { $_.FullName }
    Write-Host "安装包内部结构：$($EntryNames -join ', ')"
} finally {
    $ReadArchive.Dispose()
}

$ReleasePkgOut = Join-Path $ReleaseDir "steam_game_status.ts3_plugin"
Copy-Item -Force $PkgOut $ReleasePkgOut
Write-Host "==> 已输出 release/steam_game_status.ts3_plugin"

if (-not $SkipTests) {
    $TestOut = Join-Path $BuildDir "steam_game_status_tests.exe"
    $TestCmd = "call `"$VcVars`" >nul && cl $CommonFlags " +
        "`"$Root\src\ab_slot.cpp`" " +
        "`"$Root\src\nickname_formatter.cpp`" " +
        "`"$Root\src\config.cpp`" " +
        "`"$Root\src\core_updater.cpp`" " +
        "`"$Root\src\idle_detector.cpp`" " +
        "`"$Root\src\process_detector.cpp`" " +
        "`"$Root\src\rules_updater.cpp`" " +
        "`"$Root\src\steam_appinfo.cpp`" " +
        "`"$Root\src\steam_detector.cpp`" " +
        "`"$Root\src\state_controller.cpp`" " +
        "`"$Root\tests\unit_tests.cpp`" " +
        "/Fo`"$TestObjDir\\`" /Fe`"$TestOut`" " +
        "/link advapi32.lib user32.lib winhttp.lib winmm.lib bcrypt.lib"

    Write-Host "==> 编译单元测试 ..."
    cmd /c $TestCmd
    if ($LASTEXITCODE -ne 0) {
        throw "编译单元测试失败，退出码：$LASTEXITCODE"
    }

    Write-Host "==> 运行单元测试 ..."
    & $TestOut
    if ($LASTEXITCODE -ne 0) {
        throw "单元测试未通过，退出码：$LASTEXITCODE"
    }
}

if ($InstallLocal) {
    $TsPluginDir = Join-Path $env:APPDATA "TS3Client\plugins"
    $AbRoot = Join-Path $TsPluginDir "steam_game_status"
    $SlotADir = Join-Path $AbRoot "slot_a"
    New-Item -ItemType Directory -Force -Path $TsPluginDir, $SlotADir | Out-Null

    Copy-Item -Force $LoaderOut (Join-Path $TsPluginDir "steam_game_status_win64.dll")
    Copy-Item -Force $CoreOut (Join-Path $SlotADir "core_win64.dll")
    [System.IO.File]::WriteAllText((Join-Path $AbRoot "active_slot.ini"), $ActiveSlotContent, $Utf8NoBom)

    Write-Host "已部署 A/B 槽位版到本地 TS3 插件目录：$TsPluginDir"
}

Write-Host "==> 构建完成！"
