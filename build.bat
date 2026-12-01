@echo off
rem ===========================================================================
rem  build.bat — 编译 ESP_program_end
rem  需要 arduino-cli + esp32 core 3.x（本机路径如下）
rem ===========================================================================
set CLI=C:\tools\arduino-cli\arduino-cli.exe
if not exist "%CLI%" set CLI=arduino-cli

"%CLI%" compile ^
  --fqbn "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,PartitionScheme=custom,CDCOnBoot=default" ^
  --export-binaries ^
  --build-path "%~dp0build" ^
  "%~dp0ESP_program_end"

echo.
if exist "%~dp0build\ESP_program_end.ino.merged.bin" (
    del /q "%~dp0build\ESP_program_end.ino.merged.bin"
    echo 已删除 merged.bin（自定义分区表下地址不对，烧录请用 flash.bat）
)
echo 编译完成。固件在 build\ESP_program_end.ino.bin
pause
