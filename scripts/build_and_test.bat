@echo off
setlocal enabledelayedexpansion

set "SCRIPT_DIR=%~dp0"
for %%I in ("%SCRIPT_DIR%..") do set "ROOT_DIR=%%~fI"
set "BUILD_TYPE=%~1"
if "%BUILD_TYPE%"=="" set "BUILD_TYPE=RelWithDebInfo"
set "BUILD_DIR=%ROOT_DIR%\build\windows-%BUILD_TYPE%"

set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    for /f "usebackq tokens=*" %%I in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
    )
)

if not exist "%VCVARS%" (
    echo [Gravity] ERROR: vcvars64.bat not found.
    exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 (
    echo [Gravity] ERROR: Failed to initialize MSVC environment.
    exit /b 1
)

set "CMAKE_EXE=cmake"
set "CTEST_EXE=ctest"
set "NINJA_DIR=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
set "CMAKE_BIN=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
if exist "%CMAKE_BIN%\cmake.exe" set "PATH=%CMAKE_BIN%;%NINJA_DIR%;%PATH%"

echo [Gravity] Configuring (%BUILD_TYPE%) with Ninja...
if not exist "%BUILD_DIR%\build.ninja" (
    if exist "%BUILD_DIR%" rmdir /s /q "%BUILD_DIR%"
)
"%CMAKE_EXE%" -S "%ROOT_DIR%" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=%BUILD_TYPE% -DGRAVITY_BUILD_TESTS=ON
if errorlevel 1 exit /b 1

echo [Gravity] Building with 28 parallel jobs...
"%CMAKE_EXE%" --build "%BUILD_DIR%" -j 28
if errorlevel 1 exit /b 1

echo [Gravity] Running CTest with 28 parallel jobs...
"%CTEST_EXE%" --test-dir "%BUILD_DIR%" -j 28 --output-on-failure
if errorlevel 1 exit /b 1

echo [Gravity] Build and tests PASSED.
exit /b 0
