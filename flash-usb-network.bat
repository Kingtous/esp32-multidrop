@echo off
setlocal EnableExtensions
rem Usage: flash-usb-network.bat [COM7]
call "%~dp0flash.bat" "%~1" esp32-s3-geek-usb-network
exit /b %errorlevel%
