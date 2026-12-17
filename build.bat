@echo off
setlocal EnableExtensions
title ReaAnimViewer - Build

rem ============================================================================
rem  ReaAnimViewer build script.
rem
rem  Usage:  build.bat [mode] [options]
rem
rem  Modes (pick one, default = release):
rem    release     Normal build, the one we ship (silent console).
rem    debuglog    Re-enables the [RAV] console logs (RAV_ENABLE_CONSOLE_LOG).
rem    forcefail   Forces the GL init failure path (RAV_FORCE_INIT_FAILURE).
rem
rem  Options:
rem    clean       Delete the build folder first (full rebuild).
rem    noinstall   Do not copy the DLL and the video FX into REAPER.
rem    nopause     Do not wait for a key press at the end (used by release.bat).
rem    notests     Skip the host tests (tests\ folder) run after the build.
rem
rem  Double-click = release build + install into REAPER:
rem    reaper_animviewer.dll  -> %APPDATA%\REAPER\UserPlugins\
rem    rav_video_fx.clap      -> %APPDATA%\REAPER\UserPlugins\FX\   (the video FX)
rem  The DLL reports version "dev": a dev build never updates itself from the
rem  Demute Reaper Toolkit copy. Only release.bat compiles a real version in
rem  (it sets RAV_RELEASE_BUILD=1 and RAV_VERSION for this run only).
rem  Examples:  build.bat debuglog
rem             build.bat release clean
rem ============================================================================

cd /d "%~dp0"

set "MODE=release"
set "CLEAN=0"
set "INSTALL=1"
set "PAUSE_AT_END=1"
set "TESTS=1"
set "TESTS_RESULT=0"

:parse_args
if "%~1"=="" goto args_done
if /I "%~1"=="release"   set "MODE=release"   & shift & goto parse_args
if /I "%~1"=="debuglog"  set "MODE=debuglog"  & shift & goto parse_args
if /I "%~1"=="forcefail" set "MODE=forcefail" & shift & goto parse_args
if /I "%~1"=="clean"     set "CLEAN=1"        & shift & goto parse_args
if /I "%~1"=="noinstall" set "INSTALL=0"      & shift & goto parse_args
if /I "%~1"=="nopause"   set "PAUSE_AT_END=0" & shift & goto parse_args
if /I "%~1"=="notests"   set "TESTS=0"        & shift & goto parse_args
echo [ERROR] Unknown argument: %~1
echo Usage: build.bat [release^|debuglog^|forcefail] [clean] [noinstall] [nopause] [notests]
set "RESULT=1"
goto done
:args_done

if /I "%MODE%"=="release"   set "BUILD_DIR=build"           & set "DEFINE="
if /I "%MODE%"=="debuglog"  set "BUILD_DIR=build-debuglog"  & set "DEFINE=RAV_ENABLE_CONSOLE_LOG"
if /I "%MODE%"=="forcefail" set "BUILD_DIR=build-forcefail" & set "DEFINE=RAV_FORCE_INIT_FAILURE"

set "DLL=%BUILD_DIR%\Release\reaper_animviewer.dll"
set "CLAP=%BUILD_DIR%\Release\rav_video_fx.clap"

rem A stray RAV_VERSION in the user's environment must not turn a dev build into
rem a "release" one (see the note at the top).
set "VERSION_ARG="
if "%RAV_RELEASE_BUILD%"=="1" set "VERSION_ARG=%RAV_VERSION%"
rem A release build never ships the sound library while it is not public, whatever
rem the branch (CMakeLists.txt: otherwise ON on dev only).
set "SOUNDS_ARG="
if "%RAV_RELEASE_BUILD%"=="1" set "SOUNDS_ARG=OFF"
set "USERPLUGINS=%APPDATA%\REAPER\UserPlugins"

echo ============================================================
echo   ReaAnimViewer build  -  mode: %MODE%
if not "%DEFINE%"=="" echo   Test build with %DEFINE%. Do NOT ship this DLL.
echo ============================================================
echo.

where cmake >nul 2>nul
if errorlevel 1 (
    echo [ERROR] CMake was not found in PATH.
    echo Install it from https://cmake.org/download/ and tick
    echo "Add CMake to the system PATH", then run this script again.
    set "RESULT=1"
    goto done
)

if "%CLEAN%"=="1" if exist "%BUILD_DIR%\" (
    echo [clean] Deleting %BUILD_DIR%\ ...
    rmdir /S /Q "%BUILD_DIR%"
)

rem The project folder may have been moved or renamed since the last build:
rem CMake records absolute paths in its cache and then refuses to configure.
rem Such a build folder is deleted and rebuilt from scratch.
call :reset_if_moved "%BUILD_DIR%" "%CD%"
call :reset_if_moved "build\host-tests" "%CD%\tests"

echo [1/3] Configuring...
if "%DEFINE%"=="" (
    cmake -B "%BUILD_DIR%" -G "Visual Studio 17 2022" -A x64 "-DRAV_VERSION=%VERSION_ARG%" "-DRAV_WITH_SOUNDS=%SOUNDS_ARG%"
) else (
    cmake -B "%BUILD_DIR%" -G "Visual Studio 17 2022" -A x64 "-DRAV_VERSION=%VERSION_ARG%" "-DRAV_WITH_SOUNDS=%SOUNDS_ARG%" -DCMAKE_CXX_FLAGS="/D %DEFINE%"
)
if errorlevel 1 (
    echo.
    echo [FAILED] CMake configuration failed. See the messages above.
    set "RESULT=1"
    goto done
)

echo.
echo [2/3] Compiling (a few minutes on the first build)...
cmake --build "%BUILD_DIR%" --config Release
if errorlevel 1 (
    echo.
    echo [FAILED] Compilation failed. Look for the first line containing "error" above.
    set "RESULT=1"
    goto done
)

if not exist "%DLL%" (
    echo [FAILED] Build finished but %DLL% is missing.
    set "RESULT=1"
    goto done
)
if not exist "%CLAP%" (
    echo [FAILED] Build finished but %CLAP% is missing.
    set "RESULT=1"
    goto done
)

echo.
if "%TESTS%"=="0" goto tests_done
rem Host tests (tests\ folder): they never block the install, a failure is only reported.
echo [tests] Building and running the host tests...
cmake -S tests -B build\host-tests -G "Visual Studio 17 2022" -A x64 >nul
if errorlevel 1 goto tests_failed
rem The build log stays in build\host-tests\build.log (and the test run in tests.log) for Claude to read.
cmake --build build\host-tests --config Release > build\host-tests\build.log 2>&1
if errorlevel 1 goto tests_failed
ctest --test-dir build\host-tests -C Release --output-on-failure > build\host-tests\tests.log 2>&1
if errorlevel 1 goto tests_failed
echo [tests] All host tests passed.
goto tests_done
:tests_failed
set "TESTS_RESULT=1"
echo [tests] WARNING: host tests failed. Not blocking: the install goes ahead. Tell Claude ^(logs in build\host-tests^).
:tests_done

echo.
if "%INSTALL%"=="0" (
    echo [3/3] Install skipped ^(noinstall^).
    goto success
)

echo [3/3] Installing into REAPER...
tasklist /FI "IMAGENAME eq reaper.exe" 2>nul | find /I "reaper.exe" >nul
if not errorlevel 1 (
    echo [WARNING] REAPER is running: the DLL is locked and cannot be replaced.
    echo Close REAPER, then press a key to retry the copy.
    pause >nul
)
if not exist "%USERPLUGINS%\" mkdir "%USERPLUGINS%"
copy /Y "%DLL%" "%USERPLUGINS%\" >nul
if errorlevel 1 (
    echo [FAILED] Could not copy the DLL. Make sure REAPER is closed and run again.
    set "RESULT=1"
    goto done
)
if not exist "%USERPLUGINS%\FX\" mkdir "%USERPLUGINS%\FX"
copy /Y "%CLAP%" "%USERPLUGINS%\FX\" >nul
if errorlevel 1 (
    echo [FAILED] Could not copy the video FX. Make sure REAPER is closed and run again.
    set "RESULT=1"
    goto done
)
echo Installed to %USERPLUGINS% ^(video FX in %USERPLUGINS%\FX^)

:success
echo.
echo ============================================================
echo   OK  -  %DLL%
echo          %CLAP%
if "%INSTALL%"=="1" echo   Start REAPER and run the action "RAV: Open Viewer".
if /I "%MODE%"=="debuglog"  echo   Open the REAPER console: [RAV] log lines should appear.
if /I "%MODE%"=="forcefail" echo   Opening the viewer should show the GL init error message.
if not "%DEFINE%"=="" echo   When done testing, run build.bat again to reinstall the normal build.
if "%TESTS_RESULT%"=="1" echo   WARNING: host tests failed ^(see [tests] above^), tell Claude.
echo ============================================================
set "RESULT=0"

:done
echo.
if "%PAUSE_AT_END%"=="1" pause
exit /b %RESULT%

rem ----------------------------------------------------------------------------
rem  :reset_if_moved <build folder> <source folder>
rem  Deletes the build folder when its CMakeCache.txt was made from another
rem  source folder (the project was moved). CMake writes paths with "/".
rem ----------------------------------------------------------------------------
:reset_if_moved
set "RIM_DIR=%~1"
set "RIM_SRC=%~2"
set "RIM_OLD="
if "%RIM_DIR%"=="" goto :eof
if not exist "%RIM_DIR%\CMakeCache.txt" goto :eof
for /f "usebackq tokens=1,* delims==" %%A in (`findstr /B /C:"CMAKE_HOME_DIRECTORY:INTERNAL=" "%RIM_DIR%\CMakeCache.txt"`) do set "RIM_OLD=%%B"
set "RIM_SRC=%RIM_SRC:\=/%"
if /I "%RIM_OLD%"=="%RIM_SRC%" goto :eof
echo [moved] %RIM_DIR%\ was built from another folder:
echo         "%RIM_OLD%"
echo         Deleting it for a full rebuild (a few minutes)...
rmdir /S /Q "%RIM_DIR%"
echo.
goto :eof
