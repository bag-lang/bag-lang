@echo off
rem `bagc lsp` needs no PowerShell, and an editor should not wait for one to start.
if /i not "%~1"=="lsp" goto compiler
if not "%~2"=="" goto compiler
"%~dp0bag-lsp.exe"
exit /b %ERRORLEVEL%
:compiler
rem Starts bagc.ps1 next to this file. -ExecutionPolicy Bypass applies to this one process only.
powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0bagc.ps1" %*
exit /b %ERRORLEVEL%
