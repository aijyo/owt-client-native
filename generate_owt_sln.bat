@echo off
py -3 "%~dp0scripts\build_windows.py" --ide --generate-only %*
exit /b %errorlevel%
