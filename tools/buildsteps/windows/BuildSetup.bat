@ECHO OFF
REM setup all paths
PUSHD %~dp0\..\..\..
SET base_dir=%CD%
POPD

REM read the version values from version.txt
FOR /f "tokens=1,*" %%i IN (%base_dir%\version.txt) DO SET %%i=%%j

SET APP_VERSION=%VERSION_MAJOR%.%VERSION_MINOR%
IF NOT [%VERSION_TAG%] == [] (
  SET APP_VERSION=%APP_VERSION%-%VERSION_TAG%
)

rem ----Usage----
rem BuildSetup [clean|noclean] [noprompt] [nobinaryaddons] [sh]
rem clean to force a full rebuild
rem noclean to force a build without clean
rem noprompt to avoid all prompts
rem nobinaryaddons to skip building binary addons
rem sh to use sh shell instead rxvt
rem prerelease to use pre-release/insider versions of visual studio to build
CLS
TITLE %APP_NAME% for Windows Build Script
rem ----PURPOSE----
rem - Create a working application build with a single click
rem -------------------------------------------------------------
rem Config
rem If you get an error that Visual studio was not found, SET your path for VSNET main executable.
rem -------------------------------------------------------------
rem  CONFIG START
SET buildmode=ask
SET promptlevel=prompt
SET buildbinaryaddons=true
SET exitcode=0
SET useshell=rxvt
SET MSBUILDDISABLENODEREUSE=1
FOR %%b in (%*) DO (
  IF %%b==clean SET buildmode=clean
  IF %%b==noclean SET buildmode=noclean
  IF %%b==noprompt SET promptlevel=noprompt
  IF %%b==nobinaryaddons SET buildbinaryaddons=false
  IF %%b==sh SET useshell=sh
  IF %%b==prerelease SET prerelease=true
)

IF DEFINED PreferredToolArchitecture (
  echo Build Tool Arch: %PreferredToolArchitecture%
) else (
  echo Setting Default Tool Arch: %PROCESSOR_ARCHITECTURE%
  SET PreferredToolArchitecture=%PROCESSOR_ARCHITECTURE%
)

IF DEFINED buildconfig (
  echo Build Configuration: %buildconfig%
) else (
  echo Setting Default Build Configuration: Release
  SET buildconfig=Release
)

IF DEFINED BUILDDIR (
  echo BuildDir: %BUILDDIR%
) else (
  echo Setting Default BuildDir: %base_dir%\kodi-build.%TARGET_PLATFORM%
  SET BUILDDIR=%base_dir%\kodi-build.%TARGET_PLATFORM%
)

  :: sets the BRANCH env var
  FOR /f %%a IN ('getbranch.bat') DO SET BRANCH=%%a

  rem  CONFIG END
  rem -------------------------------------------------------------
  goto COMPILE_CMAKE_EXE

:COMPILE_CMAKE_EXE
  ECHO Wait while preparing the build.
  ECHO ------------------------------------------------------------
  ECHO Compiling %APP_NAME% branch %BRANCH%...

  IF %buildmode%==clean (
    RMDIR /S /Q %BUILDDIR%
  )
  MKDIR %BUILDDIR%
  PUSHD %BUILDDIR%

  rem Let ccache (4.4 or later) log this build's results to its own file. The cache and its lifetime
  rem statistics are shared between jobs, so only this log can show what this build alone achieved.
  rem Ignored when ccache is not used or is older.
  SET CCACHE_STATSLOG=%BUILDDIR%\ccache-stats.log
  IF EXIST "%CCACHE_STATSLOG%" DEL /Q "%CCACHE_STATSLOG%"

  rem MSBuild copies the whole environment into every out-of-proc node it spawns, and
  rem .NET refuses to set any single variable whose value exceeds 32767 characters,
  rem throwing "System.ArgumentException: Environment variable name or value is too
  rem long" from OutOfProcNode.HandleNodeConfiguration (see xbmc/infrastructure#84).
  rem Jenkins/ghprb export the pull request text here; on a long or much-edited PR
  rem ghprbPullLongDescription alone exceeds the cap and every node dies with MSB4166
  rem before compiling anything.
  rem
  rem The fix for this belongs in the Jenkins job configuration, which should not
  rem export a pull request body this large into the build environment. This in-repo
  rem clearing is belt-and-braces so the build survives a job-config regression or a
  rem different ghprb-based builder. Nothing in this repository reads these variables
  rem (grep -rn -i ghprb matches only this file), so dropping them cannot affect the
  rem build itself.
  SET ghprbPullTitle=
  SET ghprbPullDescription=
  SET ghprbPullLongDescription=
  SET ghprbCommentBody=
  SET ghprbActualCommitDescription=
  SET ghprbPullLink=

  rem UWP packaging and ARM64 cross-builds need the Visual Studio generator.
  IF DEFINED JENKINS_URL IF "%TARGET_PLATFORM%"=="x64" SET cmakeGenerator=Ninja
  IF DEFINED JENKINS_URL IF "%TARGET_PLATFORM%"=="x86" SET cmakeGenerator=Ninja
  rem Otherwise every Visual Studio project checks whether CMake has to run again, and these checks
  rem can fail with an access error on generate.stamp when they run at the same time.
  SET cmakeRegeneration=
  IF DEFINED JENKINS_URL SET cmakeRegeneration=-DCMAKE_SUPPRESS_REGENERATION=ON
  SET buildParallel=--parallel
  IF "%cmakeGenerator%"=="Ninja" (
    IF DEFINED MAXTHREADS SET buildParallel=--parallel %MAXTHREADS%
    cmake.exe -G Ninja -DCMAKE_BUILD_TYPE=%buildconfig% ^
      "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY:PATH=%BUILDDIR%\%buildconfig%" "%base_dir%"
  ) ELSE (
    cmake.exe -G "%cmakeGenerator%" -A %cmakeArch% -T host=x64 %cmakeProps% %cmakeRegeneration% %base_dir%
  )
  SET configureresult=%errorlevel%
  IF NOT "%configureresult%"=="0" (
    set DIETEXT="%APP_NAME%.EXE failed to configure! (cmake returned %configureresult%)"
    POPD
    goto DIE
  )

  cmake.exe --build . --config "%buildconfig%" %buildParallel%
  SET buildresult=%errorlevel%
  CALL :CCACHE_REPORT
  IF NOT "%buildresult%"=="0" (
    set DIETEXT="%APP_NAME%.EXE failed to build! (cmake --build returned %buildresult%)"
    POPD
    goto DIE
  )

  rem the dependencies are complete, so prepare-env.bat may cache them
  FOR /D %%d IN (%base_dir%\project\BuildDependencies\*) DO IF EXIST "%%d\.build-hash.pending" MOVE /Y "%%d\.build-hash.pending" "%%d\.build-hash" >NUL

  set EXE="%BUILDDIR%\%buildconfig%\%APP_NAME%.exe"
  set PDB="%BUILDDIR%\%buildconfig%\%APP_NAME%.pdb"

  POPD
  ECHO Done!
  ECHO ------------------------------------------------------------
  IF "%cmakeProps%" NEQ "" GOTO MAKE_APPX
  GOTO MAKE_BUILD_EXE


rem Report which ccache the configured build selected and its effective settings.
rem Informational only: never changes the build result and never resets statistics. Shows this
rem build's own results from CCACHE_STATSLOG (see COMPILE_CMAKE_EXE) before the lifetime totals.
rem Runs in the build directory, where CMakeCache.txt records the selected CCACHE_PROGRAM.
:CCACHE_REPORT
  SET ccache_program=
  IF NOT EXIST CMakeCache.txt EXIT /B 0
  FOR /F "tokens=1,* delims==" %%a IN ('findstr /B /C:"CCACHE_PROGRAM:" CMakeCache.txt 2^>NUL') DO SET ccache_program=%%b
  IF NOT DEFINED ccache_program EXIT /B 0
  IF "%ccache_program:~-9%"=="-NOTFOUND" (
    ECHO ccache: not used ^(no ccache executable found^)
    EXIT /B 0
  )
  ECHO ------------------------------------------------------------
  ECHO ccache: %ccache_program%
  "%ccache_program%" --version 2>&1 | findstr /B /C:"ccache version"
  "%ccache_program%" --show-config 2>&1 | findstr /R /C:" cache_dir = " /C:" max_size = "
  IF EXIST "%CCACHE_STATSLOG%" (
    ECHO ccache statistics for this build only:
    "%ccache_program%" --show-log-stats 2>&1
    ECHO ccache lifetime statistics ^(the cache is shared with other jobs^):
  )
  "%ccache_program%" --show-stats 2>&1
  ECHO ------------------------------------------------------------
  EXIT /B 0

:MAKE_BUILD_EXE
  ECHO Copying files...
  PUSHD %base_dir%\project\Win32BuildSetup
  IF EXIST BUILD_WIN32\application rmdir BUILD_WIN32\application /S /Q
  rem Add files to exclude.txt that should not be included in the installer

  Echo Thumbs.db>>exclude.txt
  Echo Desktop.ini>>exclude.txt
  Echo dsstdfx.bin>>exclude.txt
  Echo exclude.txt>>exclude.txt
  Echo xbmc.log>>exclude.txt
  Echo xbmc.old.log>>exclude.txt
  Echo kodi.log>>exclude.txt
  Echo kodi.old.log>>exclude.txt
  Echo .so\>>exclude.txt
  Echo .h\>>exclude.txt
  Echo .cpp\>>exclude.txt
  Echo .exp\>>exclude.txt
  Echo .lib\>>exclude.txt
  rem Exclude userdata files
  Echo userdata\advancedsettings.xml>>exclude.txt
  Echo userdata\guisettings.xml>>exclude.txt
  Echo userdata\mediasources.xml>>exclude.txt
  Echo userdata\ModeLines_template.xml>>exclude.txt
  Echo userdata\passwords.xml>>exclude.txt
  Echo userdata\profiles.xml>>exclude.txt
  Echo userdata\sources.xml>>exclude.txt
  Echo userdata\upnpserver.xml>>exclude.txt
  rem Exclude userdata folders
  Echo userdata\addon_data\>>exclude.txt
  Echo userdata\cache\>>exclude.txt
  Echo userdata\database\>>exclude.txt
  Echo userdata\playlists\>>exclude.txt
  Echo userdata\thumbnails\>>exclude.txt

  rem Exclude dlls from system to avoid duplicates
  Echo .dll>>exclude_dll.txt

  rem A failed or aborted compiler run can leave the build directory without a binary
  rem even when the exit code looked fine (e.g. MSBuild aborting its out-of-proc nodes
  rem with an internal error), so never package from an empty build tree.
  IF NOT EXIST %EXE% (
    set DIETEXT="%APP_NAME%.EXE was not produced by the build, check the build log for compiler or MSBuild errors"
    POPD
    goto DIE
  )

  md BUILD_WIN32\application

  xcopy %EXE% BUILD_WIN32\application > NUL
  xcopy %base_dir%\userdata BUILD_WIN32\application\userdata /E /Q /I /Y /EXCLUDE:exclude.txt > NUL
  copy %base_dir%\LICENSE.md BUILD_WIN32\application > NUL
  copy %base_dir%\privacy-policy.txt BUILD_WIN32\application > NUL
  copy %base_dir%\known_issues.txt BUILD_WIN32\application > NUL

  xcopy %BUILDDIR%\%buildconfig%\addons BUILD_WIN32\application\addons /E /Q /I /Y /EXCLUDE:exclude.txt > NUL
  xcopy %BUILDDIR%\%buildconfig%\*.dll BUILD_WIN32\application /Q /I /Y > NUL
  xcopy %BUILDDIR%\%buildconfig%\libbluray-*.jar BUILD_WIN32\application /Q /I /Y > NUL
  xcopy %BUILDDIR%\%buildconfig%\system BUILD_WIN32\application\system /E /Q /I /Y /EXCLUDE:exclude.txt+exclude_dll.txt  > NUL
  xcopy %BUILDDIR%\%buildconfig%\media BUILD_WIN32\application\media /E /Q /I /Y /EXCLUDE:exclude.txt  > NUL

  REM create AppxManifest.xml
  @PowerShell "(GC .\AppxManifest.xml.in)|%%{$_" ^
    " -Replace '@APP_NAME@', '%APP_NAME%'" ^
    " -Replace '@COMPANY_NAME@', '%COMPANY_NAME%'" ^
    " -Replace '@TARGET_ARCHITECTURE@', '%TARGET_ARCHITECTURE%'" ^
    " -Replace '@VERSION_CODE@', '%VERSION_CODE%'" ^
    " -Replace '@PACKAGE_IDENTITY@', '%PACKAGE_IDENTITY%'" ^
    " -Replace '@PACKAGE_PUBLISHER@', '%PACKAGE_PUBLISHER%'" ^
    " -Replace '@PACKAGE_DESCRIPTION@', '%PACKAGE_DESCRIPTION%'" ^
    "}|SC .\BUILD_WIN32\application\AppxManifest.xml"

  SET build_path=%CD%
  IF %buildbinaryaddons%==true (
    ECHO ------------------------------------------------------------
    ECHO Building addons...
    cd %base_dir%\tools\buildsteps\windows
    IF %buildmode%==clean (
      call make-addons.bat clean
    )
    call make-addons.bat
    IF %errorlevel%==1 (
      set DIETEXT="failed to build addons"
      cd %build_path%
      POPD
      goto DIE
    )

    cd %build_path%
    IF EXIST error.log del error.log > NUL
  )

  rem restore title, some scripts mess these up
  TITLE %APP_NAME% for Windows Build Script

  IF EXIST exclude.txt del exclude.txt > NUL
  IF EXIST exclude_dll.txt del exclude_dll.txt > NUL
  POPD

  ECHO ------------------------------------------------------------
  ECHO Build Succeeded!
  GOTO NSIS_EXE

:NSIS_EXE
  ECHO ------------------------------------------------------------
  ECHO Generating installer includes...
  PUSHD %base_dir%\project\Win32BuildSetup
  call genNsisIncludes.bat
  ECHO ------------------------------------------------------------
  call getdeploydependencies.bat
  CALL extract_git_rev.bat > NUL
  SET APP_SETUPFILE=%APP_NAME%Setup-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.exe
  SET APP_PDBFILE=%APP_NAME%Setup-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.pdb
  ECHO Creating installer %APP_SETUPFILE%...
  IF EXIST %APP_SETUPFILE% del %APP_SETUPFILE% > NUL

  rem determine if current system is 32 or 64 bits
  SET HOST_BITS=32
  IF %PROCESSOR_ARCHITECTURE% == AMD64 SET HOST_BITS=64
  IF %PROCESSOR_ARCHITECTURE% == ARM64 SET HOST_BITS=64

  IF %HOST_BITS% == 64 (
    SET NSIS_REG_KEY=HKLM\Software\Wow6432Node\NSIS
  ) ELSE (
    SET NSIS_REG_KEY=HKLM\Software\NSIS
  )

  rem get path to makensis.exe from registry, first try tab delim
  FOR /F "tokens=2* delims=  " %%A IN ('REG QUERY "%NSIS_REG_KEY%" /ve') DO SET NSISExePath=%%B

  IF NOT EXIST "%NSISExePath%" (
    rem try with space delim instead of tab
    FOR /F "tokens=2* delims= " %%A IN ('REG QUERY "%NSIS_REG_KEY%" /ve') DO SET NSISExePath=%%B
  )

  IF NOT EXIST "%NSISExePath%" (
    rem fails on localized windows (Default) becomes (Par D faut)
    FOR /F "tokens=3* delims=  " %%A IN ('REG QUERY "%NSIS_REG_KEY%" /ve') DO SET NSISExePath=%%B
  )

  IF NOT EXIST "%NSISExePath%" (
    FOR /F "tokens=3* delims= " %%A IN ('REG QUERY "%NSIS_REG_KEY%" /ve') DO SET NSISExePath=%%B
  )

  SET NSISExe=%NSISExePath%\makensis.exe
  "%NSISExe%" /V1 /X"SetCompressor /FINAL lzma" /Dapp_root="%CD%\BUILD_WIN32" /DAPP_NAME="%APP_NAME%" /DTARGET_ARCHITECTURE="%TARGET_ARCHITECTURE%" /DVERSION_NUMBER="%VERSION_CODE%.0" /DCOMPANY_NAME="%COMPANY_NAME%" /DWEBSITE="%WEBSITE%" /Dapp_revision="%GIT_REV%" /Dapp_branch="%BRANCH%" /D%TARGET_ARCHITECTURE% "genNsisInstaller.nsi"
  IF NOT EXIST "%APP_SETUPFILE%" (
    POPD
    set DIETEXT=Failed to create %APP_SETUPFILE%. NSIS installed?
    goto DIE
  )
  copy %PDB% %APP_PDBFILE% > nul
  ECHO ------------------------------------------------------------
  ECHO Done!
  ECHO Setup is located at %CD%\%APP_SETUPFILE%
  ECHO ------------------------------------------------------------
  POPD
  GOTO END

:MAKE_APPX
  set app_ext=msix
  set app_path=%base_dir%\project\UWPBuildSetup
  if not exist "%app_path%" mkdir %app_path%
  call %base_dir%\project\Win32BuildSetup\extract_git_rev.bat > NUL
  for /F %%a IN ('dir /B /S %BUILDDIR%\AppPackages ^| findstr /I /R "%APP_NAME%_.*_%TARGET_ARCHITECTURE%_%buildconfig%\.%app_ext%$"') DO (
    copy /Y %%a %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.%app_ext%
    copy /Y %%~dpna.cer %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.cer
    copy /Y %%~dpna.appxsym %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.appxsym
    goto END_APPX
  )
  rem Release builds don't have Release in it's name
  for /F %%a IN ('dir /B /S %BUILDDIR%\AppPackages ^| findstr /I /R "%APP_NAME%_.*_%TARGET_ARCHITECTURE%\.%app_ext%$"') DO (
    copy /Y %%a %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.%app_ext%
    copy /Y %%~dpna.cer %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.cer
    copy /Y %%~dpna.appxsym %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.appxsym
    goto END_APPX
  )

  rem apxx file has win32 instead of x86 in it's name
  if %TARGET_ARCHITECTURE%==x86 (
    for /F %%a IN ('dir /B /S %BUILDDIR%\AppPackages ^| findstr /I /R "%APP_NAME%_.*_win32_%buildconfig%\.%app_ext%$"') DO (
      copy /Y %%a %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.%app_ext%
      copy /Y %%~dpna.cer %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.cer
      copy /Y %%~dpna.appxsym %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.appxsym
      goto END_APPX
    )

    rem Release builds don't have Release in it's name
    for /F %%a IN ('dir /B /S %BUILDDIR%\AppPackages ^| findstr /I /R "%APP_NAME%_.*_win32\.%app_ext%$"') DO (
      copy /Y %%a %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.%app_ext%
      copy /Y %%~dpna.cer %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.cer
      copy /Y %%~dpna.appxsym %app_path%\%APP_NAME%-%GIT_REV%-%BRANCH%-%TARGET_ARCHITECTURE%.appxsym
      goto END_APPX
    )
  )

:END_APPX
  ECHO ------------------------------------------------------------
  ECHO Done!
  ECHO Setup is located at %app_path%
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
  GOTO END

:END
  IF %promptlevel% NEQ noprompt (
    ECHO Press any key to exit...
    pause > NUL
  )
  EXIT /B %exitcode%
