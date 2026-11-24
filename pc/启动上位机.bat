@echo off
rem BCM COCKPIT launcher: double-click to start the Qt GUI (no console window)
start "" "%~dp0.venv\Scripts\pythonw.exe" "%~dp0src\main_qt.py"
