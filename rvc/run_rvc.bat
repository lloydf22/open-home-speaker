@echo off
rem Starts the RVC service and restarts it if it ever crashes. Close the window (or Ctrl+C twice) to stop.
cd /d "%~dp0.."
call rvc\.venv\Scripts\activate
:loop
python rvc\rvc_service.py
echo.
echo [run_rvc] service exited (code %errorlevel%), restarting in 3 s...
timeout /t 3 /nobreak >nul
goto loop
