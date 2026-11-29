@echo off
rem Builds output\mwr.nro from exe\mbwr_pc.exe. Needs Docker Desktop.
cd /d "%~dp0"
docker build -t nx2-mwr-builder . || goto fail
docker run --rm -v "%cd%:/work" nx2-mwr-builder sh /work/tools/build_nro.sh || goto fail
echo.
echo Done: output\mwr.nro
pause
exit /b 0
:fail
echo.
echo The build failed, see the messages above.
pause
exit /b 1
