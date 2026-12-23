@echo off
title Face Scanner setup
if not exist "%~dp0setup.ps1" (
  echo Right-click the zip file and choose Extract All first, then open this file again.
  pause
  exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup.ps1" %*
if errorlevel 1 echo Something went wrong. Send a screenshot of this window.
if "%~1"=="" pause
