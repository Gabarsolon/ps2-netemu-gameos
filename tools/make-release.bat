@echo off
rem Double-click: asks for everything, then makes a release on GitHub. See release.py.
chcp 65001 >nul
python "%~dp0release.py" %*
pause
