@echo off
setlocal EnableExtensions
rem Usage: flash-wifi-only.bat [COM7]
call "%~dp0flash.bat" "%~1" esp32-s3-geek-wifi-only
exit /b %errorlevel%
