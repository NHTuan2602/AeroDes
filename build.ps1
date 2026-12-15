# build.ps1 — Build AeroDesHost.exe and AeroDesClient.exe (Windows x64, C++20)
param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$OutDir = Join-Path $Root "build\$Config"

function Find-VsDevCmd {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($path) {
            $vcvars = Join-Path $path "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vcvars) { return $vcvars }
        }
    }
    $candidates = @(
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    )
    foreach ($c in $candidates) {
        if (Test-Path $c) { return $c }
    }
    return $null
}

$vcvars = Find-VsDevCmd
if (-not $vcvars) {
    Write-Host "[ERROR] Chua tim thay trinh bien dich MSVC C++ (vcvars64.bat)." -ForegroundColor Red
    Write-Host "Hay mo Visual Studio Installer -> Modify VS 2022 -> tich chon 'Desktop development with C++' (MSVC v143 + Windows 10/11 SDK)." -ForegroundColor Yellow
    Write-Host "Hoac chay PowerShell (Run as Administrator) voi lenh:" -ForegroundColor Cyan
    Write-Host '  & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vs_installer.exe" modify --installPath "C:\Program Files\Microsoft Visual Studio\2022\Community" --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.Windows11SDK.22621 --quiet --norestart'
    exit 1
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$optFlags = if ($Config -eq "Release") { "/O2 /DNDEBUG /MT" } else { "/Od /Zi /D_DEBUG /MTd" }
$commonFlags = "/nologo /std:c++20 /EHsc /W4 /utf-8 /MP $optFlags /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /I`"$Root\src`""

$commonSrc = @(
    "src\common\guids.cpp",
    "src\common\crypto.cpp",
    "src\common\net.cpp",
    "src\common\d3d_utils.cpp"
) | ForEach-Object { "`"$Root\$_`"" }

$hostSrc = $commonSrc + @(
    "src\host\capture.cpp",
    "src\host\encoder.cpp",
    "src\host\input_injector.cpp",
    "src\host\main.cpp"
) | ForEach-Object { if ($_ -like "`"*") { $_ } else { "`"$Root\$_`"" } }

$clientSrc = $commonSrc + @(
    "src\client\decoder.cpp",
    "src\client\renderer.cpp",
    "src\client\main.cpp"
) | ForEach-Object { if ($_ -like "`"*") { $_ } else { "`"$Root\$_`"" } }

$hostLibs = "ws2_32.lib bcrypt.lib d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mf.lib wmcodecdspuuid.lib winmm.lib user32.lib ole32.lib"
$clientLibs = "$hostLibs gdi32.lib shell32.lib comctl32.lib dwmapi.lib"

$hostObjDir = ($OutDir -replace '\\','/') + "/host_obj/"
$clientObjDir = ($OutDir -replace '\\','/') + "/client_obj/"

$batchPath = Join-Path $OutDir "do_build.cmd"
$batch = @"
@echo off
call "$vcvars" >nul
if errorlevel 1 exit /b 1

echo [1/2] Building AeroDesHost.exe ($Config)...
cl $commonFlags $($hostSrc -join ' ') /Fo"$hostObjDir" /Fe:"$OutDir\AeroDesHost.exe" /link $hostLibs /SUBSYSTEM:CONSOLE
if errorlevel 1 exit /b 1

echo [2/2] Building AeroDesClient.exe ($Config)...
cl $commonFlags $($clientSrc -join ' ') /Fo"$clientObjDir" /Fe:"$OutDir\AeroDesClient.exe" /link $clientLibs /SUBSYSTEM:WINDOWS
if errorlevel 1 exit /b 1

echo [OK] Build succeeded:
echo   $OutDir\AeroDesHost.exe
echo   $OutDir\AeroDesClient.exe
"@

New-Item -ItemType Directory -Force -Path "$OutDir\host_obj", "$OutDir\client_obj" | Out-Null
Set-Content -Path $batchPath -Value $batch -Encoding Ascii

& cmd.exe /c "`"$batchPath`""
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (Get-Command go -ErrorAction SilentlyContinue) {
    Write-Host "[3/3] Building AeroDesWeb.exe (Mobile PWA Gateway - Android & iOS)..."
    Push-Location (Join-Path $Root "web")
    try {
        & go build -ldflags="-s -w" -o (Join-Path $OutDir "AeroDesWeb.exe") .
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "  $(Join-Path $OutDir 'AeroDesWeb.exe')"
    } finally {
        Pop-Location
    }
}
exit 0
