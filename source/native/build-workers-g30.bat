@echo off
rem G30: builds the three gauge workers (build.sh's worker() commands) with QNX SDP 6.5 on Windows.
call C:\QNX650\qnx650-env.bat >nul 2>&1
cd /d %~dp0
if not exist out mkdir out
set C=qcc -V4.4.2,gcc_ntoarmv7le -Wc,-std=c99 -Wall -Wextra -Werror
set L=src/common/diag_link.c src/common/most/most_link.c src/common/most/dsi_client.c src/common/most/most_proto.c src/common/most/dsi_bind.c -lm -lsocket
set W=%C% -Isrc/common -Isrc/ipc -Isrc/workers -O2
%C% -Isrc/common -O2 -fPIC -c src/common/gauge_core.c -o out/core.o || goto fail
%W% src/workers/boost_deck_worker.c src/workers/boost_tone.c out/core.o %L% -o out/boostdeck-collector-qnx || goto fail
%W% src/workers/shift_deck_worker.c out/core.o %L% -o out/shift-deck-qnx || goto fail
%W% src/workers/warm_deck_worker.c out/core.o %L% -o out/warmdeck-collector-qnx || goto fail
echo BUILD-OK
goto :eof
:fail
echo BUILD-FAILED
