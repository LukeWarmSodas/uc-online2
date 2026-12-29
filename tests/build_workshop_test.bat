@echo off
REM Builds and runs the standalone check for the [Workshop] store (UcoWorkshop).
REM Not part of the normal build -- run it by hand after touching workshop_store.h.
setlocal
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
pushd "%~dp0"
cl /nologo /EHsc /std:c++17 /W3 /Fe:workshop_test.exe workshop_test.cpp /I"%~dp0..\include" || goto :fail
.\workshop_test.exe
popd
exit /b %ERRORLEVEL%
:fail
popd
echo BUILD FAILED
exit /b 1
