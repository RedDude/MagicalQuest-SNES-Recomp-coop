@echo off
rem Turbo boot, Start, 2P GAME. Script: tools\dev\boot_2p.txt
cd /d "%~dp0build"
start "" MagicalQuestStarringMickeyMouseTheSNESRecomp.exe --no-launcher --rom "%~dp0Magical Quest Starring Mickey Mouse, The (USA) (Rev 1)\Magical Quest Starring Mickey Mouse, The (USA) (Rev 1).sfc" --script "%~dp0tools\dev\boot_2p.txt"
