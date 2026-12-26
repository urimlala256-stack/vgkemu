@echo off
rem build.bat | WDK 10 + MSVC x64 | builds vgk_emu.sys, vgkemu_client.exe, vgkesp.exe
setlocal enabledelayedexpansion
set "KITS=C:\Program Files (x86)\Windows Kits\10"
set "WDKINC="
set "WDKLIB="
for /f "delims=" %%d in ('dir /b /ad /o-n "%KITS%\Include" 2^>nul') do (
  if not defined WDKINC if exist "%KITS%\Include\%%d\km\ntifs.h" if exist "%KITS%\Lib\%%d\km\x64\ntoskrnl.lib" (
    set "WDKINC=%KITS%\Include\%%d"
    set "WDKLIB=%KITS%\Lib\%%d"
  )
)
if not defined WDKINC (echo WDK 10 km headers/libs not found under "%KITS%" & exit /b 1)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VSDIR=%%i"
if not defined VSDIR (echo MSVC x64 toolset not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

echo [1/2] vgk_emu.sys (WDK %WDKINC%)
cl /nologo /c /W4 /GS- /D_KERNEL_MODE /D_AMD64_ /DUNICODE /D_UNICODE /I"%WDKINC%\km" /I"%WDKINC%\shared" /I. vgk_emu.c /Fo:vgk_emu.obj || exit /b 1
link /nologo /DRIVER /SUBSYSTEM:NATIVE /ENTRY:DriverEntry /NODEFAULTLIB /OUT:vgk_emu.sys ^
  vgk_emu.obj "%WDKLIB%\km\x64\ntoskrnl.lib" "%WDKLIB%\km\x64\hal.lib" "%WDKLIB%\km\x64\BufferOverflowK.lib" || exit /b 1

echo [2/3] vgkemu_client.exe
cl /nologo /EHsc /std:c++17 /W4 /DUNICODE /D_UNICODE vgkemu_client.cpp /Fe:vgkemu_client.exe || exit /b 1

echo [3/3] vgkesp.exe
cl /nologo /EHsc /std:c++17 /W4 /DUNICODE /D_UNICODE vgkesp.cpp /Fe:vgkesp.exe /link user32.lib gdi32.lib || exit /b 1
echo built: vgk_emu.sys + vgkemu_client.exe + vgkesp.exe
