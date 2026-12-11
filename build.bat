@echo off
rem Builds tinybrowser.exe: a single statically linked binary, no runtime to ship.
setlocal enabledelayedexpansion
set "ROOT=%~dp0"
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

rem Nothing changed since the last build: the exe is newer than every input, so skip even vcvars,
rem the resource compiler and the link. The check is a JScript so it costs a WSH start, not a
rem PowerShell one; any failure in it falls through to the build.
cscript //nologo //E:JScript "%ROOT%tools\uptodate.js" "%ROOT%" >nul 2>&1
if errorlevel 1 goto :build
echo Nada que compilar ni enlazar.
for %%f in ("%ROOT%tinybrowser.exe") do echo Listo: %%~ff  (%%~zf bytes)
exit /b 0
:build

if not exist "%VCVARS%" (
  set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
  set "VS="
  for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VS=%%i"
  if not defined VS (
    echo No encontre el toolset de C++. Instala Visual Studio Build Tools 2022 con la carga "Desarrollo de escritorio con C++".
    exit /b 1
  )
  set "VCVARS=!VS!\VC\Auxiliary\Build\vcvars64.bat"
)

call "%VCVARS%" >nul
if errorlevel 1 (
  echo No pude inicializar el entorno de Visual Studio.
  exit /b 1
)

if not exist "%ROOT%obj" mkdir "%ROOT%obj"

if not exist "%ROOT%sdk\x64\WebView2LoaderStatic.lib" (
  echo El SDK de WebView2 no esta: lo descargo.
  powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT%tools\fetch-sdk.ps1" "%~dp0."
  if errorlevel 1 (
    echo No pude descargar el SDK de WebView2.
    exit /b 1
  )
)

rc /nologo /fo"%ROOT%obj\tinybrowser.res" "%ROOT%tinybrowser.rc"
if errorlevel 1 (
  echo Fallo la compilacion del recurso del icono.
  exit /b 1
)

rem Only the sources whose object is missing or older than the source or the shared headers are
rem compiled again. The header check is what makes a header edit reach every module.
set "HEADER=%ROOT%src\tiny_internal.h"
set "VERSION=%ROOT%tinyversion.h"
set "CHANGED="
for /f "usebackq delims=" %%f in (`powershell -NoProfile -Command "$stamp=(Get-Item '%HEADER%','%VERSION%' | Measure-Object -Property LastWriteTimeUtc -Maximum).Maximum; Get-ChildItem '%ROOT%src\*.cpp','%ROOT%tinybrowser.cpp' | Where-Object { $o=Join-Path '%ROOT%obj' ($_.BaseName + '.obj'); -not (Test-Path $o) -or (Get-Item $o).LastWriteTimeUtc -lt $_.LastWriteTimeUtc -or (Get-Item $o).LastWriteTimeUtc -lt $stamp } | ForEach-Object { $_.FullName }"`) do set "CHANGED=!CHANGED! "%%f""

if defined CHANGED (
  cl /nologo /c /MP /std:c++17 /O2 /MT /EHsc /W4 /GL /I"%ROOT%." /I"%ROOT%sdk\include" ^
     /I"%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt" ^
     !CHANGED! /Fo:"%ROOT%obj\\"
  if errorlevel 1 (
    echo Fallo la compilacion.
    exit /b 1
  )
) else (
  echo Nada que compilar.
)

rem The link takes the objects of the modules that exist right now, not whatever is left in obj\:
rem a deleted or renamed module would otherwise stay inside the exe.
set "OBJECTS="
for %%f in ("%ROOT%src\*.cpp") do set "OBJECTS=!OBJECTS! "%ROOT%obj\%%~nf.obj""
set "OBJECTS=!OBJECTS! "%ROOT%obj\tinybrowser.obj""

link /nologo /LTCG /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /INCREMENTAL:NO ^
   /OUT:"%ROOT%tinybrowser.exe" !OBJECTS! "%ROOT%obj\tinybrowser.res" ^
   "%ROOT%sdk\x64\WebView2LoaderStatic.lib" ^
   ole32.lib oleaut32.lib user32.lib gdi32.lib shell32.lib shlwapi.lib version.lib advapi32.lib ^
   comdlg32.lib d3d11.lib dcomp.lib d2d1.lib windowsapp.lib CoreMessaging.lib runtimeobject.lib
if errorlevel 1 (
  echo Fallo el enlace.
  exit /b 1
)

for %%f in ("%ROOT%tinybrowser.exe") do echo Listo: %%~ff  (%%~zf bytes)
