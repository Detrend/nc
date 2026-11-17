@echo off
rem don't print the lines that are executed xD

rem setlocal makes sure we don't leak the variables we set here to the caller terminal xD
rem and without giving it the enabledelayedexpansion argument, we wouldn't be able to evaluate variables
rem  at the time their line is called with !var! (%var% is evaluated when the line is parsed xxD)
setlocal enabledelayedexpansion

rem Installs the debug (default) or ship APK on the connected phone, starts the game, then
rem streams the game's logcat for as long as its process lives - quit, crash or Ctrl+C end
rem the script here. Run gen-android.bat (repo root) and build-android.bat (next to this script) first - both build these APKs.

rem All paths below are relative to the repo root, so move there regardless of where
rem the script was called from - %~dp0 is the script's own dir with a trailing backslash.
rem setlocal restores the caller's directory when the script ends.
pushd "%~dp0..\.."
rem Optional first argument: build variant to install - debug or ship (debug is the default).
rem Optional second argument: game command-line arguments passed via the nc_args intent extra,
rem e.g. tools/android/run-android.bat ship "-gles -res_scale 0.2". They REPLACE the launcher defaults
rem (-gles -res_scale 0.5 in MainActivity.getArguments), and empty means the defaults apply.
rem Only applied on a cold start - the activity is singleInstance, args on a running
rem instance are ignored, and this script force-stops it before launching anyway.
rem Optional third argument: adb device serial (e.g. ad63e65a) - only needed when more than
rem one device/emulator is connected, otherwise adb picks the single connected one.

if not defined ANDROID_HOME (
    echo ANDROID_HOME is not set - Android Studio installs the SDK to %LOCALAPPDATA%\Android\Sdk by default.
    exit /b 1
)
set "ADB=%ANDROID_HOME%\platform-tools\adb.exe"
set "PACKAGE=com.ndtgames.nuclidean"

rem Build variant: debug unless stated otherwise. build-android.bat builds both APKs; ship is
rem the one it signs with the debug keystore (a plain gradle buildType would be unsigned).
set "BUILD=debug"
if not "%~1"=="" set "BUILD=%~1"
if /i not "!BUILD!"=="debug" if /i not "!BUILD!"=="ship" (
    echo Unknown build variant "!BUILD!" - expected debug or ship.
    echo Usage: run-android.bat [debug^|ship] [game-args] [device-serial]
    exit /b 1
)
if /i "!BUILD!"=="debug" (
    set "APK=build\android\NuclideanAndroid\build\outputs\apk\debug\NuclideanAndroid-debug.apk"
) else (
    set "APK=build\android\NuclideanAndroid\build\outputs\apk\ship\NuclideanAndroid-ship-signed.apk"
)
rem nc_log/nc_warn/nc_crit reach logcat under tag Nuclidean, SDL has its own tag,
rem DEBUG carries native crash lines and AndroidRuntime catches Java-side exceptions.
set "LOG_TAGS=-v threadtime -s Nuclidean:V SDL:V DEBUG:F AndroidRuntime:E"

rem %~2 strips the surrounding quotes, so a quoted arg string with spaces lands as-is.
set "NC_ARGS=%~2"

set "ADB_OPT="
if not "%~3"=="" set "ADB_OPT=-s %~3"

if not exist "!ADB!" (
    echo adb not found at "!ADB!" - platform-tools is not installed in this SDK.
    exit /b 1
)
if not exist "!APK!" (
    echo "!APK!" is not there - run gen-android.bat and build-android.bat first.
    exit /b 1
)

echo Checking the device...
"!ADB!" !ADB_OPT! get-state
set "RUN_RETURN_CODE=!ERRORLEVEL!"
if not !RUN_RETURN_CODE!==0 (
    echo No device reachable via adb - see the error above. Connect the phone with USB
    echo debugging enabled, and accept the authorization prompt on it if it appears.
    exit /b !RUN_RETURN_CODE!
)

echo Installing the !BUILD! APK...
"!ADB!" !ADB_OPT! install -r "!APK!"
set "RUN_RETURN_CODE=!ERRORLEVEL!"
if not !RUN_RETURN_CODE!==0 (
    echo adb install failed with exit code !RUN_RETURN_CODE! - see its output above.
    echo If it says INSTALL_FAILED_UPDATE_INCOMPATIBLE, an apk signed with another key is
    echo installed on the phone: run "!ADB!" !ADB_OPT! uninstall !PACKAGE! then rerun this script.
    exit /b !RUN_RETURN_CODE!
)

rem The activity is singleInstance, so am start on a running instance only delivers the
rem intent and ignores nc_args - force-stop first so the launch is a cold start with args.
"!ADB!" !ADB_OPT! shell am force-stop !PACKAGE!
"!ADB!" !ADB_OPT! logcat -c

echo Starting the game...
rem no nc_args extra means MainActivity.getArguments() returns its built-in defaults.
if not "!NC_ARGS!"=="" (
    "!ADB!" !ADB_OPT! shell "am start -n !PACKAGE!/.MainActivity --es nc_args '!NC_ARGS!'"
) else (
    "!ADB!" !ADB_OPT! shell "am start -n !PACKAGE!/.MainActivity"
)
set "RUN_RETURN_CODE=!ERRORLEVEL!"
if not !RUN_RETURN_CODE!==0 (
    echo am start failed with exit code !RUN_RETURN_CODE! - see its output above.
    exit /b !RUN_RETURN_CODE!
)

rem pidof only answers once the process actually exists, so retry a few times while it starts up.
echo Waiting for the game process...
set "GAME_PID="
for /l %%i in (1,1,10) do (
    if not defined GAME_PID (
        for /f "tokens=1" %%p in ('"!ADB!" !ADB_OPT! shell pidof !PACKAGE!') do set "GAME_PID=%%p"
    )
    if not defined GAME_PID ping -n 2 127.0.0.1 >nul
)
if not defined GAME_PID (
    echo The game process never showed up - dumping the log, then giving up:
    "!ADB!" !ADB_OPT! logcat -d !LOG_TAGS!
    exit /b 1
)

echo Streaming the game log while it runs - Ctrl+C here stops streaming.
rem --pid makes adb logcat exit on its own the moment the game's process dies,
rem so this line ends exactly when the game quits or crashes.
"!ADB!" !ADB_OPT! logcat --pid=!GAME_PID! !LOG_TAGS!
set "RUN_RETURN_CODE=!ERRORLEVEL!"
if not !RUN_RETURN_CODE!==0 (
    echo logcat stopped with exit code !RUN_RETURN_CODE! - adb lost the device, or Ctrl+C was pressed.
    exit /b !RUN_RETURN_CODE!
)

echo ***
echo The game process ended^^! Log stream finished.
