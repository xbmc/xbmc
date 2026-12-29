@ECHO OFF
SETLOCAL ENABLEDELAYEDEXPANSION

REM setup all paths
PUSHD %~dp0\..\..\..
SET WORKSPACE=%CD%
POPD

IF DEFINED BUILDDIR (
  echo Test BuildDir: %BUILDDIR%
) else (
  echo Setting Default BUILDDIR: %WORKSPACE%\kodi-build.%TARGET_PLATFORM%
  SET BUILDDIR=%WORKSPACE%\kodi-build.%TARGET_PLATFORM%
)

cd %BUILDDIR%

REM read the version values from version.txt
FOR /f "tokens=1,2" %%i IN (%WORKSPACE%\version.txt) DO IF "%%i" == "APP_NAME" SET APP_NAME=%%j

CLS
TITLE %APP_NAME% testsuite Build-/Runscript

rem -------------------------------------------------------------
rem  CONFIG START
SET exitcode=0
SET useshell=sh
IF NOT DEFINED buildconfig SET buildconfig=Release
SET PreferredToolArchitecture=x64


  rem  CONFIG END
  rem -------------------------------------------------------------

echo Building %buildconfig%
IF EXIST buildlog.html del buildlog.html /q

ECHO Compiling testsuite...
IF EXIST build.ninja (
  rem Ninja target names are case-sensitive.
  FOR /F %%i IN ('powershell.exe -NoProfile -Command "$env:APP_NAME.ToLowerInvariant()"') DO SET APP_NAME=%%i
  IF DEFINED MAXTHREADS SET CMAKE_BUILD_PARALLEL_LEVEL=%MAXTHREADS%
)
cmake.exe --build . --config "%buildconfig%" --target %APP_NAME%-test
SET buildresult=%errorlevel%

rem Compare against "0" rather than using `IF %errorlevel%==1` or `IF ERRORLEVEL 1`:
rem the first misses every code but 1, the second misses negative codes. Either way
rem RUNTESTSUITE would then run a stale %APP_NAME%-test.exe left over from a previous
rem build and publish its results as if this build had produced them.
IF NOT "%buildresult%"=="0" (
  set DIETEXT="%APP_NAME%-test.exe failed to build! (cmake --build returned %buildresult%)  See %CD%\..\vs2010express\XBMC\%buildconfig%\objs\XBMC.log"
  type "%CD%\..\vs2010express\XBMC\%buildconfig%\objs\XBMC.log"
  goto DIE
)
ECHO Done building!
ECHO ------------------------------------------------------------

:RUNTESTSUITE
ECHO Running testsuite...
  rem Remove any result file from a previous run first: the existence check below
  rem would otherwise accept a stale file and publish the previous run's results.
  IF EXIST "%BUILDDIR%\gtestresults.xml" del "%BUILDDIR%\gtestresults.xml" > NUL
  "%buildconfig%\%APP_NAME%-test.exe" --gtest_output=xml:%BUILDDIR%\gtestresults.xml
  SET testexitcode=%errorlevel%

  IF NOT EXIST %BUILDDIR%\gtestresults.xml (
    set DIETEXT="%APP_NAME%-test.exe failed to execute or output test results!"
    goto DIE
  )

  rem Adapt gtest xml output to be conform with junit xml
  rem this basically looks for lines which have "notrun" in the <testcase /> tag
  rem and adds a <skipped/> subtag into it. For example:
  rem <testcase name="IsStarted" status="notrun" time="0" classname="TestWebServer"/>
  rem becomes
  rem <testcase name="IsStarted" status="notrun" time="0" classname="TestWebServer"><skipped/></testcase>
  @PowerShell "(GC %BUILDDIR%\gtestresults.xml)|%%{$_ -Replace '(<testcase.+)("notrun")(.+)(/>)','$1$2$3><skipped/></testcase>'}|SC %BUILDDIR%\gtestresults-skipped.xml"
  del %BUILDDIR%\gtestresults.xml
  move %BUILDDIR%\gtestresults-skipped.xml %BUILDDIR%\gtestresults.xml

  IF NOT "%testexitcode%"=="0" (
    set DIETEXT="%APP_NAME%-test.exe reported failing tests (exit code %testexitcode%), see %BUILDDIR%\gtestresults.xml"
    goto DIE
  )
ECHO Done running testsuite!
ECHO ------------------------------------------------------------
GOTO END

:DIE
  ECHO ------------------------------------------------------------
  ECHO !-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-
  ECHO    ERROR ERROR ERROR ERROR ERROR ERROR ERROR ERROR ERROR
  ECHO !-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-!-
  set DIETEXT=ERROR: %DIETEXT%
  echo %DIETEXT%
  SET exitcode=1
  ECHO ------------------------------------------------------------

:END
  EXIT /B %exitcode%
