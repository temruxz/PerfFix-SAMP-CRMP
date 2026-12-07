@echo off
chcp 65001 >nul
rem Сборка PerfFix.asi (32-бит). Нужен Visual Studio / Build Tools с C++ или MinGW i686.
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto mingw
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH goto mingw

call "%VSPATH%\VC\Auxiliary\Build\vcvarsall.bat" x86 >nul
cl /nologo /O2 /MT /LD /EHsc /utf-8 PerfFix.cpp /Fe:PerfFix.asi
goto done

:mingw
where i686-w64-mingw32-g++ >nul 2>nul
if errorlevel 1 goto nocompiler
i686-w64-mingw32-g++ -O2 -shared -static -s -o PerfFix.asi PerfFix.cpp
goto done

:nocompiler
echo Компилятор не найден. Установите "Build Tools for Visual Studio" с компонентом
echo "Разработка классических приложений на C++" и запустите build.bat снова.
pause
exit /b 1

:done
if exist PerfFix.asi (echo Готово: PerfFix.asi) else (echo Сборка не удалась)
pause
