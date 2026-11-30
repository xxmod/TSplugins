param(
    [switch]$InstallLocal,
    [switch]$SkipTests,
    [switch]$SkipRust,
    [string]$Proxy = "http://localhost:42251"
)

$ErrorActionPreference = "Stop"

$Root = $PSScriptRoot
$SdkInclude = Join-Path $Root "third_party\ts3client-pluginsdk\include"
$SdkSrc = Join-Path $Root "third_party\ts3client-pluginsdk\src"
$RustManifest = Join-Path $Root "rust_df\Cargo.toml"
$RustLib = Join-Path $Root "rust_df\target\release\user_denoiser_df.lib"
$BuildDir = Join-Path $Root "build"
$DistDir = Join-Path $Root "dist"

if (-not (Test-Path (Join-Path $SdkInclude "ts3_functions.h"))) {
    throw "未找到 TS3 Plugin SDK 头文件：$SdkInclude"
}

if (-not $SkipRust) {
    Write-Host "==> 编译 Rust DeepFilterNet3 静态库 (user_denoiser_df.lib) ..."
    $prevHttp = $env:HTTP_PROXY
    $prevHttps = $env:HTTPS_PROXY
    $prevCargoHttp = $env:CARGO_HTTP_PROXY
    if (-not [string]::IsNullOrWhiteSpace($Proxy)) {
        $env:HTTP_PROXY = $Proxy
        $env:HTTPS_PROXY = $Proxy
        $env:CARGO_HTTP_PROXY = $Proxy
    }
    try {
        cargo build --release --manifest-path $RustManifest
        if ($LASTEXITCODE -ne 0) {
            throw "Cargo 编译失败，退出码：$LASTEXITCODE"
        }
    } finally {
        $env:HTTP_PROXY = $prevHttp
        $env:HTTPS_PROXY = $prevHttps
        $env:CARGO_HTTP_PROXY = $prevCargoHttp
    }
}

if (-not (Test-Path $RustLib)) {
    throw "未找到 Rust 静态库：$RustLib"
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

$CommonFlags = "/nologo /std:c++17 /O2 /MT /W4 /WX /utf-8 /EHsc /DUNICODE /D_UNICODE /DNOMINMAX /I`"$Root\include`" /I`"$Root\src`""
$RustLinkLibs = "`"$RustLib`" ws2_32.lib userenv.lib bcrypt.lib ntdll.lib"
$WinLinkLibs = "advapi32.lib user32.lib shell32.lib"

$DllOut = Join-Path $DistDir "user_denoiser_win64.dll"
$DllCmd = "call `"$VcVars`" >nul && cl $CommonFlags /I`"$SdkInclude`" /I`"$SdkSrc`" " +
    "`"$Root\src\config.cpp`" " +
    "`"$Root\src\dsp_utils.cpp`" " +
    "`"$Root\src\denoiser_engine.cpp`" " +
    "`"$Root\src\audio_session.cpp`" " +
    "`"$Root\src\denoiser_manager.cpp`" " +
    "`"$Root\src\plugin.cpp`" " +
    "/Fo`"$BuildDir\\`" /LD /Fe`"$DllOut`" " +
    "/link $RustLinkLibs $WinLinkLibs /IMPLIB:`"$BuildDir\user_denoiser_win64.lib`""

Write-Host "==> 编译 user_denoiser_win64.dll ..."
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
    "ts3plugin_requestAutoload",
    "ts3plugin_infoTitle",
    "ts3plugin_infoData",
    "ts3plugin_initMenus",
    "ts3plugin_onMenuItemEvent",
    "ts3plugin_onConnectStatusChangeEvent",
    "ts3plugin_onClientMoveEvent",
    "ts3plugin_onClientMoveSubscriptionEvent",
    "ts3plugin_onClientMoveTimeoutEvent",
    "ts3plugin_onClientMoveMovedEvent",
    "ts3plugin_onClientKickFromServerEvent",
    "ts3plugin_onClientBanFromServerEvent",
    "ts3plugin_onTalkStatusChangeEvent",
    "ts3plugin_onEditPlaybackVoiceDataEvent",
    "ts3plugin_onEditCapturedVoiceDataEvent"
)
$ExportsText = $ExportsOut -join "`n"
foreach ($sym in $RequiredExports) {
    if ($ExportsText -notmatch "\b$sym\b") {
        throw "缺少必需的导出符号：$sym"
    }
}
Write-Host "导出符号校验通过（共 $($RequiredExports.Count) 个符号）。"

Write-Host "==> 校验动态库依赖（自包含检查）..."
$DepsOut = cmd /c "call `"$VcVars`" >nul && dumpbin /dependents `"$DllOut`""
if ($LASTEXITCODE -ne 0) {
    throw "dumpbin /dependents 执行失败。"
}
$AllowedSystemDlls = @(
    "kernel32.dll", "user32.dll", "advapi32.dll", "shell32.dll",
    "ws2_32.dll", "userenv.dll", "bcrypt.dll", "ntdll.dll", "bcryptprimitives.dll"
)
$FoundDeps = @()
foreach ($line in $DepsOut) {
    if ($line -match '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$') {
        $dllName = $matches[1].ToLowerInvariant()
        $FoundDeps += $dllName
        if ($dllName -notlike "api-ms-win-*" -and ($AllowedSystemDlls -notcontains $dllName)) {
            throw "检测到非预期外部依赖 DLL：$dllName"
        }
    }
}
Write-Host "依赖检查通过（仅系统 DLL）：$($FoundDeps -join ', ')"

if (-not $SkipTests) {
    $TestOut = Join-Path $BuildDir "user_denoiser_tests.exe"
    $TestCmd = "call `"$VcVars`" >nul && cl $CommonFlags " +
        "`"$Root\src\config.cpp`" " +
        "`"$Root\src\dsp_utils.cpp`" " +
        "`"$Root\src\denoiser_engine.cpp`" " +
        "`"$Root\src\audio_session.cpp`" " +
        "`"$Root\src\denoiser_manager.cpp`" " +
        "`"$Root\tests\unit_tests.cpp`" " +
        "/Fo`"$BuildDir\\`" /Fe`"$TestOut`" " +
        "/link $RustLinkLibs $WinLinkLibs"

    Write-Host "==> 编译单元测试 ..."
    cmd /c $TestCmd
    if ($LASTEXITCODE -ne 0) {
        throw "编译单元测试失败，退出码：$LASTEXITCODE"
    }

    Write-Host "==> 运行单元测试（含真实 DeepFilterNet 3 音频推理测试）..."
    & $TestOut
    if ($LASTEXITCODE -ne 0) {
        throw "单元测试未通过，退出码：$LASTEXITCODE"
    }
}

Write-Host "==> 打包 dist\user_denoiser.ts3_plugin ..."
$PkgOut = Join-Path $DistDir "user_denoiser.ts3_plugin"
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
        $Archive, $DllOut, "plugins/user_denoiser_win64.dll", [System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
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
    Copy-Item -Force $DllOut (Join-Path $TsPluginDir "user_denoiser_win64.dll")
    Write-Host "已部署到本地 TS3 插件目录：$TsPluginDir\user_denoiser_win64.dll"
}

Write-Host "==> 构建完成！"
