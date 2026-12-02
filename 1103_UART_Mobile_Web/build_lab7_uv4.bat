@echo off
REM 实验七 Keil MDK 命令行构建（双击即可，或在 CMD 里运行）
REM 需要 Keil MDK 5.x；工程已切到 ARM Compiler 6（AC6）。

set "UV4=D:\keil\UV4\UV4.exe"
set "PROJ=%~dp0MDK-ARM\Lab7_Serial_Web.uvprojx"
set "LOG=%~dp0build.log"

if not exist "%UV4%" (
  echo 找不到 Keil：%UV4%
  echo 请按本机实际安装位置修改本脚本里的 UV4 变量。
  pause
  exit /b 1
)

"%UV4%" -j0 -b "%PROJ%" -o "%LOG%"
set "CODE=%ERRORLEVEL%"

echo.
echo UV4 退出码: %CODE%  ^(0 = 无错误无警告^)
echo 日志: %LOG%
findstr /C:"Error(s)" "%LOG%"
pause
exit /b %CODE%
