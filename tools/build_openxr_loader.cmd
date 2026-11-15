@echo off
rem ===========================================================================
rem Optional rebuild of the tracked OpenXR loader DLL from an explicit commit.
rem
rem A fresh clone already includes sdk\binaries\openxr_loader.dll. The engine
rem loads it dynamically; no OpenXR import library is needed to compile.
rem This utility never updates the vendored SDK headers. SDK upgrades are a
rem separate reviewed change. Usage: build_openxr_loader.cmd ^<40-hex-commit^>
rem
rem Requires: git, cmake, and VS2022. May be run from any working directory.
rem ===========================================================================
setlocal EnableExtensions DisableDelayedExpansion

set "VR_SDK_COMMIT=%~1"
rem Validate the value through SET's output, without expanding it as a command.
set VR_SDK_COMMIT 2>nul | "%SystemRoot%\System32\findstr.exe" /R /X "VR_SDK_COMMIT=[0-9a-fA-F]*" >nul || goto :usage
if "%VR_SDK_COMMIT:~39,1%"=="" goto :usage
if not "%VR_SDK_COMMIT:~40,1%"=="" goto :usage
if not "%~2"=="" goto :usage

set "ROOT=%~dp0.."
set "BUILD=%TEMP%\xray_openxr_loader_%VR_SDK_COMMIT%"
set "SRC=%BUILD%\OpenXR-SDK"

if not exist "%ROOT%\src\engine-vs2022.sln" (
    echo [!] Cannot find the engine solution beside this utility.
    exit /b 1
)

echo [*] Fetching OpenXR-SDK commit %VR_SDK_COMMIT%...
if not exist "%SRC%\.git" (
    git init "%SRC%" || goto :fail
)
git -C "%SRC%" fetch --depth 1 https://github.com/KhronosGroup/OpenXR-SDK.git "%VR_SDK_COMMIT%" || goto :fail
git -C "%SRC%" checkout --detach "%VR_SDK_COMMIT%" || goto :fail
git -C "%SRC%" diff --quiet HEAD -- || goto :fail

echo [*] Configuring + building the loader (x64 Release)...
cmake -S "%SRC%" -B "%BUILD%\b" -G "Visual Studio 17 2022" -A x64 ^
    -DBUILD_API_LAYERS=OFF -DBUILD_TESTS=OFF -DBUILD_LOADER=ON ^
    -DDYNAMIC_LOADER=ON -DBUILD_CONFORMANCE_TESTS=OFF || goto :fail
cmake --build "%BUILD%\b" --config Release --target openxr_loader || goto :fail

echo [*] Replacing the tracked loader DLL...
if not exist "%ROOT%\sdk\binaries" mkdir "%ROOT%\sdk\binaries"
copy /Y "%BUILD%\b\src\loader\Release\openxr_loader.dll" "%ROOT%\sdk\binaries\" >nul || goto :fail

echo [OK] OpenXR loader rebuilt from %VR_SDK_COMMIT%. Review the DLL diff.
exit /b 0

:usage
echo Usage: tools\build_openxr_loader.cmd ^<40-hex-OpenXR-SDK-commit^>
echo The tracked DLL already supports normal builds; SDK headers are unchanged.
exit /b 2

:fail
echo [!] Failed. Check the SDK commit, local checkout, network, git, cmake and VS2022.
exit /b 1
