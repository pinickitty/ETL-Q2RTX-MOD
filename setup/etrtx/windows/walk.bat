@echo off
rem walk.bat [map]: no bots, no time limit - look around a map in peace (play.bat with WALK=1)
setlocal
set "WALK=1"
call "%~dp0play.bat" %*
endlocal
