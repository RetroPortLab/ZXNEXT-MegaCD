@echo off
setlocal enabledelayedexpansion
rem NEXTMegaCD (KS3): builds the core in a fresh Vivado, then copies the
rem bitstream to any Next SD card it finds (TBBLUE.FW or \machines), into
rem \machines\megacd (made if missing, with its core.cfg and core.nxi), and
rem makes \megacd for the BIOS and the discs.
rem This file is named for the version (build_all_0.33.bat now) and is renamed
rem with every one.
rem It also makes a release named after the version in fw\main.c:
rem release\NEXTMegaCD_0.15\ (the files as they go on the SD card) and
rem release\NEXTMegaCD_0.15.zip.
rem Vivado's output goes to vivado\build\vivado.log too.
rem If the build fails, vivado\build\utilization_synth_hier.rpt says how
rem big each part came out (it is written before placing).
rem Made by Claude for Mike's Retro Port Lab builds.
cd /d "%~dp0vivado"

rem ---- find Vivado (PATH first, then the usual install folders)
set VIV=
where vivado.bat >nul 2>&1 && set VIV=vivado
if not defined VIV for /d %%D in (D:\AMDDesignTools\* C:\AMDDesignTools\* E:\AMDDesignTools\* C:\Xilinx\Vivado\* D:\Xilinx\Vivado\* C:\Xilinx\* D:\Xilinx\*) do (
	if exist "%%D\Vivado\bin\vivado.bat" set "VIV=%%D\Vivado\bin\vivado.bat"
	if exist "%%D\bin\vivado.bat" set "VIV=%%D\bin\vivado.bat"
)
if not defined VIV (
	echo Vivado not found. Run this from a Vivado command prompt, or add its bin folder to PATH.
	pause & exit /b 1
)
echo Vivado: !VIV!

rem ---- the release name: VERSION in fw\main.c ("NEXTMegaCD 0.15" -> NEXTMegaCD_0.15)
set REL=
for /f tokens^=2^ delims^=^" %%V in ('findstr /c:"#define VERSION " "..\fw\main.c"') do set "REL=%%V"
if not defined REL set "REL=NEXTMegaCD"
set "REL=!REL: =_!"
echo Release: !REL!
set FAILED=

echo.
echo ===== Mega CD =====
if not exist "build\" mkdir "build"
if exist "build\nextmegacd.bit" del "build\nextmegacd.bit"
call "!VIV!" -mode batch -nojournal -log build\vivado.log -source build.tcl
if not exist "build\nextmegacd.bit" ( echo *** MEGA CD FAILED *** & set "FAILED=!FAILED! MegaCD" )

if exist "build\nextmegacd.bit" (
	echo.
	echo ===== release\!REL! =====
	if not exist "..\release\!REL!\machines\megacd\" mkdir "..\release\!REL!\machines\megacd"
	if not exist "..\release\!REL!\megacd\" mkdir "..\release\!REL!\megacd"
	copy /y "build\nextmegacd.bit" "..\release\!REL!\machines\megacd\core3.bit" >nul
	copy /y "..\sdcard\machines\megacd\core.cfg" "..\release\!REL!\machines\megacd\" >nul
	copy /y "..\sdcard\machines\megacd\core.nxi" "..\release\!REL!\machines\megacd\" >nul
	copy /y "..\sdcard\machines\megacd\mcdpi.gz" "..\release\!REL!\machines\megacd\" >nul
	copy /y "..\sdcard\megacd\readme.txt" "..\release\!REL!\megacd\" >nul
	copy /y "..\README.md" "..\release\!REL!\" >nul
	if exist "..\release\!REL!.zip" del "..\release\!REL!.zip"
	powershell -NoProfile -Command "Compress-Archive -Path '..\release\!REL!\*' -DestinationPath '..\release\!REL!.zip' -Force" && echo   release\!REL!.zip
)

echo.
echo ===== copying to SD cards =====
set FOUND=
rem (a Next card: TBBLUE.FW at its root, or a \machines folder)
for %%L in (D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
 set CARD=
 if exist "%%L:\TBBLUE.FW" set CARD=1
 if exist "%%L:\machines\" set CARD=1
 if "!CARD!"=="1" (
	set FOUND=1
	echo SD card on %%L:
	if exist "build\nextmegacd.bit" (
		if not exist "%%L:\machines\megacd\" mkdir "%%L:\machines\megacd"
		copy /y "build\nextmegacd.bit" "%%L:\machines\megacd\core3.bit" >nul && echo   machines\megacd\core3.bit
		copy /y "..\sdcard\machines\megacd\core.cfg" "%%L:\machines\megacd\" >nul
		if not exist "%%L:\machines\megacd\core.nxi" copy /y "..\sdcard\machines\megacd\core.nxi" "%%L:\machines\megacd\" >nul
		copy /y "..\sdcard\machines\megacd\mcdpi.gz" "%%L:\machines\megacd\" >nul
		if not exist "%%L:\megacd\" mkdir "%%L:\megacd"
		if not exist "%%L:\megacd\readme.txt" copy /y "..\sdcard\megacd\readme.txt" "%%L:\megacd\" >nul
	)
) )
if not defined FOUND echo No Next SD card found: copy vivado\build\nextmegacd.bit to \machines\megacd\core3.bit by hand.
echo.
if defined FAILED ( echo FAILED:!FAILED!  -- tell Claude, and send vivado\build\ reports if asked ) else echo Build OK: !REL!
pause
