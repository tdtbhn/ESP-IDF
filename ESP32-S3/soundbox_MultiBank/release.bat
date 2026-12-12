@echo off
REM Wrapper to package a firmware release for this example (soundbox) - Windows version
setlocal enabledelayedexpansion

REM Set error handling similar to Bash's 'set -euo pipefail'
set EXIT_CODE=0
call :main || set EXIT_CODE=1
exit /b %EXIT_CODE%

:main
REM Get the script directory
set "SCRIPT_DIR=%~dp0"
set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"

REM Set project directory
set "PROJECT_DIR=%SCRIPT_DIR%"

REM Set build directory (default to PROJECT_DIR\build)
set "BUILD_DIR=%PROJECT_DIR%\build"
if "x%BUILD_DIR%"=="x" set "BUILD_DIR=%PROJECT_DIR%\build"

REM Set output directory (default to PROJECT_DIR\release)
set "OUT_DIR=%PROJECT_DIR%\release"
if "x%OUT_DIR%"=="x" set "OUT_DIR=%PROJECT_DIR%\release"

REM Set ZIP_FLAG (default to empty)
set "ZIP_FLAG="
if not "x%ZIP_FLAG%"=="x" set "ZIP_FLAG=%ZIP_FLAG%"

REM Export variables (not needed in Windows but set for clarity)
set PROJECT_DIR
set BUILD_DIR
set OUT_DIR
set ZIP_FLAG

REM Path to the release script
set "RELEASE_SH=%SCRIPT_DIR%\..\..\tools\release\package_release.bat"

REM Check if the release script exists
if not exist "%RELEASE_SH%" (
    echo Release script not found: %RELEASE_SH%
    exit /b 1
)

REM Execute the release script with the same parameters
call "%RELEASE_SH%" %*

exit /b 0
