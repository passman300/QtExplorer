@echo off
rem Double-click me. Options go after the name, for example: run-compare.cmd --runs 3 --delete
cd /d "%~dp0"
qtx_compare.exe %*
echo.
pause
