@echo off
setlocal
cd /d "%~dp0"
if not exist "bin\Release\RDR2.FusionFix.asi" exit /b 1
call tools\EmbedPDB\EmbedPDB.exe bin\Release\RDR2.FusionFix.asi
if errorlevel 1 exit /b %errorlevel%

powershell -NoProfile -ExecutionPolicy Bypass -File "sign.ps1" -SearchPaths ".\bin\Release\RDR2.FusionFix.asi"
if errorlevel 1 exit /b %errorlevel%

copy /y "bin\Release\RDR2.FusionFix.asi" "data\plugins\RDR2.FusionFix.asi"
if errorlevel 1 exit /b %errorlevel%

if exist "RDR2.FusionFix.zip" del "RDR2.FusionFix.zip"
7z a "RDR2.FusionFix.zip" ".\data\*" ^
-xr!*\.gitkeep
exit /b %errorlevel%
