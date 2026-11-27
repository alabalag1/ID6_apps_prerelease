@echo off
rem G30: builds M Vitals (build.sh's mvitals lines) with QNX SDP 6.5 on Windows. Frameworks in .\frameworks (not committed).
call C:\QNX650\qnx650-env.bat >nul 2>&1
cd /d %~dp0
if not exist out mkdir out
set C=qcc -V4.4.2,gcc_ntoarmv7le -Wc,-std=c99 -Wall -Wextra -Werror
set X=qcc -V4.4.2,gcc_ntoarmv7le_gpp -lang-c++ -Wc,-std=gnu++98 -Wall -Wextra -Werror
set L=src/common/diag_link.c src/common/most/most_link.c src/common/most/dsi_client.c src/common/most/most_proto.c src/common/most/dsi_bind.c -lm -lsocket
%C% -Isrc/common -O2 -fPIC -c src/common/gauge_core.c -o out/core.o || goto fail
%C% -Isrc/common -O2 -fPIC -c src/common/mvitals_decode.c -o out/mvitals_decode.o || goto fail
%C% -Isrc/common -Isrc/ipc -Isrc/workers -O2 src/workers/mvitals_worker.c out/core.o out/mvitals_decode.o %L% -o out/mvitals-qnx || goto fail
%X% -Isrc/common -Isrc/ipc -Isdk -O2 -fno-exceptions -fPIC -shared src/plugins/mvitals.cpp out/core.o out/mvitals_decode.o frameworks\libAppFramework.A.so frameworks\libCoreFramework.A.so -lm -lsocket -Wl,--allow-shlib-undefined -Wl,-soname,libMVitals.so -o out/libMVitals.so || goto fail
echo BUILD-OK
goto :eof
:fail
echo BUILD-FAILED
