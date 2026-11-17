@echo off
rem don't print the lines that are executed xD

tools\premake5.exe --file=premake5.android.lua android-studio

copy tools\android\gradlew                                      build\android\
copy tools\android\gradlew.bat                                  build\android\
copy tools\android\gradle\wrapper\gradle-wrapper.jar            build\android\gradle\wrapper\
copy tools\android\gradle\wrapper\gradle-wrapper.properties     build\android\gradle\wrapper\

echo ***
echo Android project files were successfully generated.
echo - To build, run tools/android/build-android.bat
echo - Once built, run tools/android/run-android.bat to install and start the game on a connected ADB device.