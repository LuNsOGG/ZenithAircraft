@echo off
cd /d "%~dp0"
python -B "%~dp0monitor.py" --auto-connect
