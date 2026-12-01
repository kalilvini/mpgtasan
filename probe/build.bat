@echo off
setlocal enabledelayedexpansion
:: Builds probe\bin\SACoopProbe.asi (x64, MSVC + MinHook from ..\..\SkyGfxDE\minhook). Usage: build.bat [nopause]
cd /d "%~dp0"
set MH=..\..\SkyGfxDE\minhook

if not defined DevEnvDir (
    set "VCVARS="
    for %%P in (
        "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
        "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
        "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
    ) do if not defined VCVARS if exist %%P set "VCVARS=%%~P"
    if not defined VCVARS (
        echo [ERROR] Visual Studio x64 build tools not found.
        exit /b 1
    )
    call "!VCVARS!" >nul
)

if not exist bin mkdir bin
if not exist obj mkdir obj
cl.exe /nologo /O2 /W3 /MD /EHsc /std:c++20 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /I%MH% /Fo:obj\ ^
    SACoopProbe.cpp %MH%\buffer.c %MH%\hook.c %MH%\trampoline.c %MH%\hde\hde64.c ^
    /link /DLL /OUT:bin\SACoopProbe.asi bcrypt.lib
if errorlevel 1 (
    echo [ERROR] build failed
    exit /b 1
)
echo Built bin\SACoopProbe.asi
