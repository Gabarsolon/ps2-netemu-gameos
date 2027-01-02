@echo off
rem Double-click: asks for the version and the rest, then makes the package. See package.py.
chcp 65001 >nul
python "%~dp0package.py" %*
pause
