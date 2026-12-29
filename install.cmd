@echo off
"%SystemRoot%\System32\chcp.com" 65001 >nul
set "DIR=%LOCALAPPDATA%\TaskDeck"
if not exist "%~dp0TaskDeck.exe" (echo 압축을 모두 푼 다음 다시 실행해 주세요. & pause & exit /b 1)
start "" /wait "%~dp0TaskDeck.exe" --stop || exit /b 1
if not exist "%DIR%" mkdir "%DIR%"
copy /y "%~dp0TaskDeck.exe" "%DIR%" >nul || (echo 설치하지 못했습니다. & pause & exit /b 1)
start "" "%DIR%\TaskDeck.exe"
