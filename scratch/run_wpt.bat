@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
set "CMAKE_EXE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA_DIR=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
set "PATH=%NINJA_DIR%;%PATH%"
"%CMAKE_EXE%" --build build\windows-RelWithDebInfo --target gravity_test_wpt_webplatform_conformance -j 28
if errorlevel 1 exit /b 1
build\windows-RelWithDebInfo\gravity_test_wpt_webplatform_conformance.exe %*
