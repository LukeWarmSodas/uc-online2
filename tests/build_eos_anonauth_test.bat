@echo off
REM Checks [EOS] AnonAuth in the built EOS_custom.dll against a mock EOS SDK.
REM Build plugins\EOS_custom (Release x64) first. Not part of the normal build.
setlocal
set VS=C:\Program Files\Microsoft Visual Studio\18\Community
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
pushd "%~dp0"
if not exist eos_test mkdir eos_test
copy /y ..\plugins\EOS_custom\relbuild\x64\EOS_custom.dll eos_test >nul || goto :fail
cl /nologo /LD /EHsc /std:c++17 /Foeos_test\ /Fe:eos_test\EOSSDK-Win64-Shipping.dll eos_mock_sdk.cpp || goto :fail
cl /nologo /EHsc /std:c++17 /Foeos_test\ /Fe:eos_test\eos_anonauth_test.exe eos_anonauth_test.cpp || goto :fail
set TEMP=%~dp0eos_test
set TMP=%~dp0eos_test
.\eos_test\eos_anonauth_test.exe
popd
exit /b %ERRORLEVEL%
:fail
popd
echo BUILD FAILED
exit /b 1
