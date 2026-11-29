param(
    [switch]$InstallLocal,
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"

$Root = $PSScriptRoot
$SdkInclude = Join-Path $Root "third_party\ts3client-pluginsdk\include"
$SdkSrc = Join-Path $Root "third_party\ts3client-pluginsdk\src"
$BuildDir = Join-Path $Root "build"
$DistDir = Join-Path $Root "dist"

if (-not (Test-Path (Join-Path $SdkInclude "ts3_functions.h"))) {
    throw "未找到 TS3 Plugin SDK 头文件：$SdkInclude"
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

New-Item -ItemType Directory -Force -Path $BuildDir, $DistDir | Out-Null

$CommonFlags = "/nologo /std:c++17 /O2 /MT /W4 /WX /utf-8 /EHsc /DUNICODE /D_UNICODE /I`"$Root\src`""

$DllOut = Join-Path $DistDir "steam_game_status_win64.dll"
$DllCmd = "call `"$VcVars`" >nul && cl $CommonFlags /I`"$SdkInclude`" /I`"$SdkSrc`" " +
    "`"$Root\src\nickname_formatter.cpp`" " +
    "`"$Root\src\config.cpp`" " +
    "`"$Root\src\idle_detector.cpp`" " +
    "`"$Root\src\process_detector.cpp`" " +
    "`"$Root\src\rules_updater.cpp`" " +
    "`"$Root\src\steam_appinfo.cpp`" " +
    "`"$Root\src\steam_detector.cpp`" " +
    "`"$Root\src\state_controller.cpp`" " +
    "`"$Root\src\plugin.cpp`" " +
    "/Fo`"$BuildDir\\`" /LD /Fe`"$DllOut`" " +
    "/link advapi32.lib user32.lib shell32.lib winhttp.lib winmm.lib /IMPLIB:`"$BuildDir\steam_game_status_win64.lib`""

Write-Host "==> 编译 steam_game_status_win64.dll ..."
cmd /c $DllCmd
if ($LASTEXITCODE -ne 0) {
    throw "编译 DLL 失败，退出码：$LASTEXITCODE"
}

Write-Host "==> 校验导出符号 ..."
$ExportsOut = cmd /c "call `"$VcVars`" >nul && dumpbin /exports `"$DllOut`""
if ($LASTEXITCODE -ne 0) {
    throw "dumpbin /exports 执行失败。"
}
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
$ExportsText = $ExportsOut -join "`n"
foreach ($sym in $RequiredExports) {
    if ($ExportsText -notmatch "\b$sym\b") {
        throw "缺少必需的导出符号：$sym"
    }
}
Write-Host "导出符号校验通过（共 $($RequiredExports.Count) 个符号）。"

if (-not $SkipTests) {
    $TestOut = Join-Path $BuildDir "steam_game_status_tests.exe"
    $TestCmd = "call `"$VcVars`" >nul && cl $CommonFlags " +
        "`"$Root\src\nickname_formatter.cpp`" " +
        "`"$Root\src\config.cpp`" " +
        "`"$Root\src\idle_detector.cpp`" " +
        "`"$Root\src\process_detector.cpp`" " +
        "`"$Root\src\rules_updater.cpp`" " +
        "`"$Root\src\steam_appinfo.cpp`" " +
        "`"$Root\src\steam_detector.cpp`" " +
        "`"$Root\src\state_controller.cpp`" " +
        "`"$Root\tests\unit_tests.cpp`" " +
        "/Fo`"$BuildDir\\`" /Fe`"$TestOut`" " +
        "/link advapi32.lib user32.lib winhttp.lib winmm.lib"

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

Write-Host "==> 打包 dist\steam_game_status.ts3_plugin ..."
$PkgOut = Join-Path $DistDir "steam_game_status.ts3_plugin"
if (Test-Path $PkgOut) {
    Remove-Item -Force $PkgOut
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$Archive = [System.IO.Compression.ZipFile]::Open($PkgOut, [System.IO.Compression.ZipArchiveMode]::Create)
try {
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $Archive, (Join-Path $Root "package.ini"), "package.ini", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
        $Archive, $DllOut, "plugins/steam_game_status_win64.dll", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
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

if ($InstallLocal) {
    $TsPluginDir = Join-Path $env:APPDATA "TS3Client\plugins"
    if (-not (Test-Path $TsPluginDir)) {
        New-Item -ItemType Directory -Force -Path $TsPluginDir | Out-Null
    }
    Copy-Item -Force $DllOut (Join-Path $TsPluginDir "steam_game_status_win64.dll")
    Write-Host "已部署到本地 TS3 插件目录：$TsPluginDir\steam_game_status_win64.dll"
}

Write-Host "==> 构建完成！"
