@echo off
rem Online co-op: you are player 2. Opens the Join dialog, which lists the games it finds
rem (same as Multiplayer > Join a game in the game window).
start "" "%~dp0umk3.exe" --mp join
