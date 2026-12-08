@echo off
rem scripts\test-ui.bat - reset sandbox, then run the registered UI_* CTest entries.
rem Debug-only: after this gate passes, the Release build must not re-run UI tests
rem (docs/DEV-PROCESS.md rule 7).
setlocal
cd /d "%~dp0.."
call scripts\prepare-ui-sandbox.bat || exit /b 1
ctest --test-dir build-msvcrt-win32-debug --output-on-failure -R "^UI_"
exit /b %ERRORLEVEL%
