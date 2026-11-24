@echo off
rem Double-click entry: run flash.ps1 with ExecutionPolicy bypass, pass args through.
rem   flash.bat                 - build + flash Bootloader + App
rem   flash.bat -Target app     - update App only
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0flash.ps1" %*
echo.
pause
