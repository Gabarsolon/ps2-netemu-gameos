@echo off
rem Double-click: asks for the version and the rest, then makes the package. See package.py.
python "%~dp0package.py" %*
pause
