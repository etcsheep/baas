param(
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

$root   = Split-Path -Parent $MyInvocation.MyCommand.Path
$objDir = Join-Path $root 'build\obj'
$outDir = Join-Path $root 'build\Release'
$mhDir  = Join-Path $root 'third_party\minhook'
$srcDir = Join-Path $root 'src'

# Pinned MinHook revision (BSD-2-Clause, https://github.com/TsudaKageyu/minhook)
$minHookRepo   = 'https://github.com/TsudaKageyu/minhook.git'
$minHookCommit = '6c159f4e551edaff1bc00b4dd267fa53bfabca74'

if ($Clean -and (Test-Path (Join-Path $root 'build'))) {
    Remove-Item -Recurse -Force (Join-Path $root 'build')
}

# Fetch MinHook if not present
if (-not (Test-Path (Join-Path $mhDir 'include\MinHook.h'))) {
    Write-Host "Fetching MinHook ($minHookCommit)..."
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $mhDir) | Out-Null
    & git clone --no-checkout $minHookRepo $mhDir
    if ($LASTEXITCODE -ne 0) { throw 'Failed to clone MinHook.' }
    & git -C $mhDir checkout $minHookCommit
    if ($LASTEXITCODE -ne 0) { throw "Failed to checkout MinHook commit $minHookCommit." }
}

New-Item -ItemType Directory -Force -Path $objDir, $outDir | Out-Null

# Locate Visual Studio x64 C++ toolset via vswhere
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found at $vswhere"
}
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw 'Could not locate Visual Studio with C++ x64 Desktop build tools.'
}
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) {
    throw "vcvars64.bat not found at $vcvars"
}

Write-Host "Using Visual Studio at: $vsPath"

$buildBat = Join-Path $objDir '_run_build.bat'
@"
@echo off
call "$vcvars" >nul
if errorlevel 1 exit /b 1

echo [1/4] Assembling version_exports.asm...
ml64 /nologo /c /Fo"$objDir\version_exports.obj" "$srcDir\version_exports.asm"
if errorlevel 1 exit /b 1

echo [2/4] Compiling MinHook (x64)...
cl /nologo /c /O2 /MT /W3 /I"$mhDir\include" /Fo"$objDir\\" ^
    "$mhDir\src\buffer.c" ^
    "$mhDir\src\hook.c" ^
    "$mhDir\src\trampoline.c" ^
    "$mhDir\src\hde\hde64.c"
if errorlevel 1 exit /b 1

echo [3/4] Compiling ETCSheep BaaS (x64)...
cl /nologo /c /O2 /MT /EHsc /std:c++17 /utf-8 /W4 /WX /DNOMINMAX ^
    /I"$mhDir\include" /I"$srcDir" /Fo"$objDir\\" ^
    "$srcDir\dllmain.cpp" ^
    "$srcDir\version_proxy.cpp" ^
    "$srcDir\config.cpp" ^
    "$srcDir\mqtt_hook.cpp" ^
    "$srcDir\ws_bridge.cpp"
if errorlevel 1 exit /b 1

echo [4/4] Linking version.dll...
link /nologo /DLL /MACHINE:X64 /OPT:REF /OPT:ICF ^
    /DEF:"$srcDir\version.def" ^
    /OUT:"$outDir\version.dll" ^
    /IMPLIB:"$objDir\version.lib" ^
    "$objDir\version_exports.obj" ^
    "$objDir\buffer.obj" ^
    "$objDir\hook.obj" ^
    "$objDir\trampoline.obj" ^
    "$objDir\hde64.obj" ^
    "$objDir\dllmain.obj" ^
    "$objDir\version_proxy.obj" ^
    "$objDir\config.obj" ^
    "$objDir\mqtt_hook.obj" ^
    "$objDir\ws_bridge.obj" ^
    kernel32.lib ws2_32.lib bcrypt.lib
if errorlevel 1 exit /b 1
"@ | Set-Content -Encoding ASCII $buildBat

try {
    & cmd.exe /c "`"$buildBat`""
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed with exit code $LASTEXITCODE"
    }
} finally {
    if (Test-Path $buildBat) {
        Remove-Item -Force $buildBat
    }
}

Copy-Item -Force (Join-Path $root 'baas.ini') (Join-Path $outDir 'baas.ini')
Write-Host "Build succeeded: $outDir\version.dll"
