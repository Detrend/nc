@echo off
rem don't print the lines that are executed xD

rem setlocal makes sure we don't leak the variables we set here to the caller terminal xD
rem and without giving it the enabledelayedexpansion argument, we wouldn't be able to evaluate variables 
rem  at the time their line is called with !var! (%var% is evaluated when the line is parsed xxD)
setlocal enabledelayedexpansion 

rem Builds the Debug APK, then the Ship one (premake config "Ship" -> NC_Ship + NDEBUG + -O3 + -flto),
rem and signs the Ship APK with the debug keystore so it installs over / alongside the debug build without a key mismatch.
rem Run gen-android.bat (repo root) first.

rem All paths below are relative to the repo root, so move there regardless of where
rem the script was called from - %~dp0 is the script's own dir with a trailing backslash.
rem setlocal restores the caller's directory when the script ends.
pushd "%~dp0..\.."

echo Building Android APKs...

if not defined JAVA_HOME (
    echo JAVA_HOME is not set - Android Studio ships a JDK at its install dir, typically C:\Program Files\Android\Android Studio\jbr.
    exit /b 1
)
if not defined ANDROID_HOME (
    echo ANDROID_HOME is not set - Android Studio installs the SDK to %LOCALAPPDATA%\Android\Sdk by default.
    exit /b 1
)
set "BUILD_TOOLS=%ANDROID_HOME%\build-tools\36.0.0"
set "DEBUG_KEYSTORE=%USERPROFILE%\.android\debug.keystore"

if not exist build\android\gradlew.bat (
    echo build\android is not generated - run gen-android.bat first.
    exit /b 1
)

pushd build\android
call .\gradlew.bat assembleDebug assembleShip
set "BUILD_RETURN_CODE=!ERRORLEVEL!"
popd

if not !BUILD_RETURN_CODE!==0 (
    echo gradlew failed with exit code !BUILD_RETURN_CODE! - see its BUILD FAILED output above.
    exit /b !BUILD_RETURN_CODE!
)

rem Gradle leaves the Ship buildType unsigned (we have no signingConfig in the generated build.gradle).
rem We need to sign it manually using apksigner.
set "OUT=build\android\NuclideanAndroid\build\outputs\apk\ship"
set "UNSIGNED=%OUT%\NuclideanAndroid-ship-unsigned.apk"
set "SIGNED=%OUT%\NuclideanAndroid-ship-signed.apk"

if not exist "%UNSIGNED%" (
    echo Failed to sign the ship apk - expected "%UNSIGNED%" but it is not there - check assembleShip output.
    exit /b 1
)

echo Signing the ship APK...

"%JAVA_HOME%\bin\java.exe" -jar "%BUILD_TOOLS%\lib\apksigner.jar" sign --ks "%DEBUG_KEYSTORE%" --ks-pass pass:android --key-pass pass:android --out "%SIGNED%" "%UNSIGNED%"
set "SIGN_RETURN_CODE=!ERRORLEVEL!"
if not !SIGN_RETURN_CODE!==0 (
    echo apksigner sign failed with exit code !SIGN_RETURN_CODE! - see its error output above.
    exit /b !SIGN_RETURN_CODE!
)

"%JAVA_HOME%\bin\java.exe" -jar "%BUILD_TOOLS%\lib\apksigner.jar" verify --print-certs "%SIGNED%"
set "VERIFY_RETURN_CODE=!ERRORLEVEL!"
if not !VERIFY_RETURN_CODE!==0 (
    echo apksigner verify failed with exit code !VERIFY_RETURN_CODE! - see its error output above.
    exit /b !VERIFY_RETURN_CODE!
)

echo ***
echo Build finished successfully^^!
echo Debug APK:  build\android\NuclideanAndroid\build\outputs\apk\debug\NuclideanAndroid-debug.apk
echo Ship APK:   %SIGNED%
