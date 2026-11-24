@echo off
rem BCM COCKPIT launcher (PCAN hardware bus): double-click to start the Qt GUI with --pcan (no console window)
rem Requires: USB-CAN adapter plugged in, PEAK driver installed, system at 1Mbps, ECU powered via DC jack
start "" "%~dp0.venv\Scripts\pythonw.exe" "%~dp0src\main_qt.py" --pcan
