@ECHO OFF

SET EXITCODE=0

SET install=false
SET clean=false
SET package=false
SET addon=
SET store=

SETLOCAL DisableDelayedExpansion
rem SHIFT passes add-on patterns such as pvr.* through as typed, for ADDONS_TO_BUILD
:parseArgs
IF "%~1" == "" GOTO argsParsed
IF "%~1" == "install" (
  SET install=true
) ELSE IF "%~1" == "clean" (
  SET clean=true
) ELSE IF "%~1" == "package" (
  SET package=true
) ELSE IF "%~1" == "win10" (
  SET store=store
) ELSE (
  SET "addon=%addon% %~1"
)
SHIFT /1
GOTO parseArgs
:argsParsed

PUSHD %~dp0\..\..\..
SET WORKDIR=%CD%
POPD

rem setup some paths that we need later
SET CUR_PATH=%CD%
SET BASE_PATH=%WORKDIR%\cmake
SET SCRIPTS_PATH=%BASE_PATH%\scripts\windows%store%
SET ADDONS_PATH=%BASE_PATH%\addons
SET ADDON_DEPENDS_PATH=%ADDONS_PATH%\output
SET ADDONS_BUILD_PATH=%ADDONS_PATH%\build

SET ADDONS_SUCCESS_FILE=%ADDONS_PATH%\.success
SET ADDONS_FAILURE_FILE=%ADDONS_PATH%\.failure

SET ERRORFILE=%ADDONS_PATH%\make-addons.error

rem remove the success and failure files from a previous build
DEL /F %ADDONS_SUCCESS_FILE% > NUL 2>&1
DEL /F %ADDONS_FAILURE_FILE% > NUL 2>&1

IF %clean% == true (
  rem remove the build directory if it exists
  IF EXIST "%ADDONS_BUILD_PATH%" (
    ECHO Cleaning build directory...
    RMDIR "%ADDONS_BUILD_PATH%" /S /Q > NUL
  )

  rem remove the build directory if it exists
  IF EXIST "%ADDON_DEPENDS_PATH%" (
    ECHO Cleaning dependencies...
    RMDIR "%ADDON_DEPENDS_PATH%" /S /Q > NUL
  )

  GOTO END
)

rem Only cache a fresh prefix. An incremental build can contain unrelated libraries.
IF "%BUILD_CACHE_ENTRIES%" == "" SET BUILD_CACHE_ENTRIES=2
SET ADDON_DEPENDS_CACHE=
IF EXIST "%ADDON_DEPENDS_PATH%" (
  DEL /Q "%ADDON_DEPENDS_PATH%\.build-hash" "%ADDON_DEPENDS_PATH%\.build-hash.pending" > NUL 2>&1
) ELSE (
  IF DEFINED WORKSPACE IF NOT "%BUILD_CACHE_ENTRIES%" == "0" SET "ADDON_DEPENDS_CACHE=%WORKDIR%\.build-cache"
)

rem create the depends directory
IF NOT EXIST "%ADDON_DEPENDS_PATH%" MKDIR "%ADDON_DEPENDS_PATH%"

rem create the build directory
IF NOT EXIST "%ADDONS_BUILD_PATH%" MKDIR "%ADDONS_BUILD_PATH%"

rem go into the build directory
CD "%ADDONS_BUILD_PATH%"

rem determine the proper install path for the built addons
IF %install% == true (
  SET ADDONS_INSTALL_PATH=%WORKSPACE%\addons
) ELSE (
  SET ADDONS_INSTALL_PATH=%WORKDIR%\project\Win32BuildSetup\BUILD_WIN32\addons
)

ECHO --------------------------------------------------
ECHO Building addons
ECHO --------------------------------------------------

IF "%addon%" NEQ "" (
  SET CMAKE_EXTRA=%CMAKE_EXTRA% -DADDONS_TO_BUILD="%addon%"
)

IF "%ADDON_SRC_PREFIX%" NEQ "" (
  SET CMAKE_EXTRA=%CMAKE_EXTRA% -DADDON_SRC_PREFIX=%ADDON_SRC_PREFIX%
)

IF "%ADDONS_DEFINITION_DIR" NEQ "" (
  SET CMAKE_EXTRA=%CMAKE_EXTRA% -DADDONS_DEFINITION_DIR=%ADDONS_DEFINITION_DIR%
)

IF "%store%" NEQ "" (
  SET CMAKE_EXTRA=%CMAKE_EXTRA% -DCMAKE_SYSTEM_NAME=WindowsStore -DCMAKE_SYSTEM_VERSION=%UCRTVersion%
)

IF NOT DEFINED MAXTHREADS SET "MAXTHREADS=%CMAKE_BUILD_PARALLEL_LEVEL%"
IF NOT DEFINED MAXTHREADS SET "MAXTHREADS=%BUILDTHREADS%"
IF NOT DEFINED MAXTHREADS SET "MAXTHREADS=1"
SET "CMAKE_BUILD_PARALLEL_LEVEL=%MAXTHREADS%"
cmake "%ADDONS_PATH%" -G Ninja ^
      -DCMAKE_BUILD_TYPE=Release ^
      -DCMAKE_USER_MAKE_RULES_OVERRIDE="%SCRIPTS_PATH%/CFlagOverrides.cmake" ^
      -DCMAKE_USER_MAKE_RULES_OVERRIDE_CXX="%SCRIPTS_PATH%/CXXFlagOverrides.cmake" ^
      -DCMAKE_INSTALL_PREFIX=%ADDONS_INSTALL_PATH% ^
      -DCMAKE_SOURCE_DIR=%WORKDIR% ^
      -DBUILD_DIR=%ADDONS_BUILD_PATH% ^
      -DADDON_DEPENDS_PATH=%ADDON_DEPENDS_PATH% ^
      -DADDON_DEPENDS_CACHE:PATH="%ADDON_DEPENDS_CACHE%" ^
      -DPACKAGE_ZIP=ON ^
      %CMAKE_EXTRA%

IF ERRORLEVEL 1 (
  ECHO cmake error level: %ERRORLEVEL% > %ERRORFILE%
  GOTO ERROR
)

rem CMake has now copied any matching add-on dependencies out of the cache.
IF DEFINED ADDON_DEPENDS_CACHE IF EXIST "%ADDON_DEPENDS_CACHE%" PowerShell -NoProfile -Command ^
  "Get-ChildItem -LiteralPath $env:ADDON_DEPENDS_CACHE -Directory |" ^
  "Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'output') } |" ^
  "Sort-Object CreationTime -Descending | Select-Object -Skip $env:BUILD_CACHE_ENTRIES |" ^
  "ForEach-Object { cmd /c rmdir /S /Q $_.FullName }"

rem get the list of addons that can actually be built
SET ADDONS_TO_MAKE=
FOR /f "tokens=1,*" %%i IN ('cmake --build . --target supported_addons') DO (
  IF "%%i" == "ALL_ADDONS_BUILDING:" SET "ADDONS_TO_MAKE=%%j"
)

SET TARGET_PREFIX=
IF %package% == true SET TARGET_PREFIX=package-

rem loop over all addons to build
FOR %%a IN (%ADDONS_TO_MAKE%) DO (
  ECHO Building %%a...
  rem Each external project runs its own parallel build in the shared dependency prefix.
  cmake --build . --parallel 1 --target %TARGET_PREFIX%%%a
  IF ERRORLEVEL 1 (
    ECHO Failed to build %TARGET_PREFIX%%%a > %ERRORFILE%
    ECHO %%a >> %ADDONS_FAILURE_FILE%
  ) ELSE (
    ECHO %%a >> %ADDONS_SUCCESS_FILE%
  )
)

IF EXIST "%ADDONS_SUCCESS_FILE%" IF NOT EXIST "%ADDONS_FAILURE_FILE%" IF EXIST "%ADDON_DEPENDS_PATH%\.build-hash.pending" (
  MOVE /Y "%ADDON_DEPENDS_PATH%\.build-hash.pending" "%ADDON_DEPENDS_PATH%\.build-hash" > NUL
)

rem everything was fine
GOTO END

:ERROR
rem something went wrong
FOR %%a IN (%ADDONS_TO_BUILD%) DO (
  ECHO %%a >> %ADDONS_FAILURE_FILE%
)
ECHO Failed to build addons
ECHO See %ERRORFILE% for more details
SET EXITCODE=1

:END
rem go back to the original directory
cd %CUR_PATH%

rem exit the script with the defined exitcode
EXIT /B %EXITCODE%
