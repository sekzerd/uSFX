@echo off
rem Build a self-extracting installer:
rem   pack.bat <payload_dir> <output.exe> <entry>
rem
rem Example:
rem   pack.bat dist setup.exe setup.exe
rem
rem uPack.exe / uSFX.exe are searched in %UFSX_BIN%, release\ and build\release\.
rem Messages stay ASCII on purpose: cmd.exe parses a .bat using the console code
rem page, and switching to 65001 mid-file corrupts the parser.
setlocal

if "%~3"=="" goto :usage

set "INPUT=%~1"
set "OUTPUT=%~2"
set "ENTRY=%~3"

set "BIN=%UFSX_BIN%"
if not defined BIN if exist "%~dp0release\uPack.exe" set "BIN=%~dp0release"
if not defined BIN if exist "%~dp0build\release\uPack.exe" set "BIN=%~dp0build\release"
if not defined BIN goto :nobin
if not exist "%BIN%\uSFX.exe" goto :nobin

"%BIN%\uPack.exe" --sfx "%BIN%\uSFX.exe" --entry "%ENTRY%" "%OUTPUT%" "%INPUT%"
if errorlevel 1 goto :failed
exit /b 0

:usage
echo usage: pack.bat ^<payload_dir^> ^<output.exe^> ^<entry^>
echo.
echo   payload_dir  directory whose contents become the installer payload
echo   output.exe   self-extracting executable to write
echo   entry        program the installer runs, relative to the payload root
exit /b 1

:nobin
echo error: uPack.exe / uSFX.exe not found - build the projects first
echo        (set UFSX_BIN to the directory that contains both binaries)
exit /b 1

:failed
echo error: packing failed
exit /b 1
