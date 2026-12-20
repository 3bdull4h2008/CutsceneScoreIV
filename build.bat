@echo off
setlocal
set "ROOT=%~dp0"
if not exist "%ROOT%build" mkdir "%ROOT%build"
call "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul
cl.exe /nologo /std:c++17 /O2 /MT /EHsc /LD /I"%ROOT%include" "%ROOT%src\dllmain.cpp" /Fe:"%ROOT%build\CutsceneScoreIV.asi" /Fo:"%ROOT%build\dllmain.obj" /link user32.lib ole32.lib
endlocal
