@echo off
rem Jadeer self-host bootstrap driver (PowerShell script wrapper).
rem Usage: scripts\selfhost-bootstrap.cmd [-OutDir <dir>] [-StopAfter Stage1^|Stage2^|Stage3^|Compare]
rem        [-Stage1Jbc <path>] [-Stage0Jbc <path>] [-SkipCompare] [-Vm <jadeer-vm.exe>] [-Jadeer <jadeer.exe>]
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0selfhost-bootstrap.ps1" %*
exit /b %ERRORLEVEL%
