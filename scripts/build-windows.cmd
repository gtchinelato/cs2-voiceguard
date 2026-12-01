@echo off
rem Builds build\package\addons\ with MSVC. Requirements:
rem   - Visual Studio Build Tools (Desktop development with C++)
rem   - Python 3 with AMBuild:  pip install git+https://github.com/alliedmodders/ambuild
rem   - Dependencies in %VG_DEPS% (default: ..\deps next to this repository):
rem       mmsource\      git clone --recurse-submodules https://github.com/alliedmodders/metamod-source mmsource
rem       hl2sdk-cs2\    git clone -b cs2 https://github.com/alliedmodders/s2sdk hl2sdk-cs2
setlocal

set "ROOT=%~dp0.."
if not defined VG_DEPS set "VG_DEPS=%ROOT%\..\deps"
if not defined VG_PYTHON set "VG_PYTHON=python"

if defined VCINSTALLDIR goto :build
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo Visual Studio Build Tools with the C++ workload were not found.
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

:build
if not exist "%ROOT%\build" mkdir "%ROOT%\build"
cd /d "%ROOT%\build" || exit /b 1

"%VG_PYTHON%" ..\configure.py --enable-optimize --sdks cs2 --targets x86_64 ^
  --mms_path "%VG_DEPS%\mmsource" ^
  --hl2sdk-root "%VG_DEPS%" ^
  --hl2sdk-manifests "%VG_DEPS%\mmsource\hl2sdk-manifests" || exit /b 1

"%VG_PYTHON%" -c "from ambuild2 import run; run.cli_run()" || exit /b 1

echo Output: %ROOT%\build\package\addons
