@echo off
setlocal
set "CMAKE=D:\Espressif\tools\cmake\4.0.3\bin\cmake.exe"
set "VCVARS=D:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if "%SDL2_DIR%"=="" set "SDL2_DIR=D:/SDL2-2.32.2/cmake"
set "SRC=%~dp0."
set "BUILD=%~dp0build"

call "%VCVARS%"
if errorlevel 1 ( echo [ERROR] vcvars64.bat failed & exit /b 1 )

if /I "%~1"=="buildonly" goto buildonly
if /I "%~1"=="configure" goto configure

"%CMAKE%" -S "%SRC%" -B "%BUILD%" -G Ninja -DSDL2_DIR=%SDL2_DIR% -DCMAKE_POLICY_VERSION_MINIMUM=3.5
if errorlevel 1 ( echo [ERROR] cmake configure failed & exit /b 1 )
goto buildonly

:configure
"%CMAKE%" -S "%SRC%" -B "%BUILD%" -G Ninja -DSDL2_DIR=%SDL2_DIR% -DCMAKE_POLICY_VERSION_MINIMUM=3.5
exit /b %errorlevel%

:buildonly
"%CMAKE%" --build "%BUILD%"
if errorlevel 1 ( echo [ERROR] build failed & exit /b 1 )
echo [OK] %BUILD%\xiaozhi_sim.exe
