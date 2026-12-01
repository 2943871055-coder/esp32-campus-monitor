@echo off
rem ===========================================================================
rem  flash.bat — 烧录 ESP_program_end（ESP32-S3-N16R8）
rem
rem  ★ 必须用 esptool 分地址烧，不能用 arduino-cli upload：
rem    本工程 partitions.csv 把 app0 放在 0x50000、otadata 放在 0x49000，
rem    而 arduino-cli upload 仍按旧地址写（app@0x10000），会直接把设备写砖。
rem
rem  分区表：nvs 256KB / otadata@0x49000 / app0@0x50000 / app1 / coredump / ffat
rem  波特率必须 115200（实测更高会写坏 Flash）。
rem ===========================================================================
set ESPTOOL=%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\5.3.1\esptool.exe
set BUILD=%~dp0build
set PORT=COM5

if not exist "%BUILD%\ESP_program_end.ino.bin" (
    echo [错误] 找不到 build\ESP_program_end.ino.bin，请先运行 build.bat
    pause
    exit /b 1
)

echo 烧录端口：%PORT%   波特率：115200
echo 地址：bootloader@0x0  partitions@0x8000  otadata@0x49000  app@0x50000
echo.

"%ESPTOOL%" --port %PORT% --chip esp32s3 -b 115200 write-flash ^
  0x0      "%BUILD%\ESP_program_end.ino.bootloader.bin" ^
  0x8000   "%BUILD%\ESP_program_end.ino.partitions.bin" ^
  0x49000  "%BUILD%\boot_app0.bin" ^
  0x50000  "%BUILD%\ESP_program_end.ino.bin"

echo.
echo 烧录完成。按复位键启动（首次上电默认 WAKE 模式）。
pause
