@echo off
setlocal
cd /d "%~dp0"
docker info >nul 2>nul
if errorlevel 1 (
    echo Start Docker Desktop in Linux container mode and run this command again. 1>&2
    exit /b 1
)
set /p IMAGE_ID=<image.id
if not defined IMAGE_ID exit /b 1
docker image inspect "%IMAGE_ID%" >nul 2>nul
if errorlevel 1 (
    docker image load --input image.tar.gz
    if errorlevel 1 exit /b 1
)
docker run --rm --init --pull=never --network=none "%IMAGE_ID%"
exit /b %errorlevel%
