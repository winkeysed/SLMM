@echo off
rem Build the player. Sources live in src\, assets are read at run time from assets\.
setlocal
set CXX=g++
set WINDRES=windres
rem -O2 + LTO: межмодульная оптимизация вместо раздельной компиляции.
rem -ffunction-sections/-fdata-sections + --gc-sections выбрасывают неиспользуемый код.
rem -fno-rtti: dynamic_cast/typeid в проекте не используются.
rem -s на линковке убирает символы и debug-секции: без них нет overlay-хвоста,
rem из-за которого сканеры помечают exe как packed/overlay.
set CXXFLAGS=-std=c++17 -O2 -flto=auto -ffunction-sections -fdata-sections -fno-rtti -Wall -Wextra -pedantic -Isrc

if not exist build mkdir build

rem Запасной HTTPS-транспорт собирается только при наличии OpenSSL: без него
rem остаётся только WinHTTP. Проверка — короткий пробник, а не путь к MSYS2.
set OPENSSL_LIBS=
echo #include ^<openssl/ssl.h^> > build\ossl_check.cpp
%CXX% %CXXFLAGS% -fsyntax-only build\ossl_check.cpp >nul 2>&1
if not errorlevel 1 set OPENSSL_LIBS=-lssl -lcrypto -lws2_32 -lcrypt32 -lbcrypt
if "%OPENSSL_LIBS%"=="" echo OpenSSL headers not found: building without the fallback transport.

rem Version resource: publisher and file description shown in file properties.
rem The .o is a build artifact, so it goes to build\ next to the test binaries.
%WINDRES% src\app\slmm.rc -O coff -o build\slmm_res.o
if errorlevel 1 goto :fail

%CXX% %CXXFLAGS% src\app\main.cpp src\app\net_check.cpp src\app\source_worker.cpp src\ui\terminal.cpp src\ui\canvas.cpp src\ui\screen.cpp ^
  src\platform\win_files.cpp src\platform\win_net.cpp src\platform\openssl_net.cpp src\platform\net_transport.cpp ^
  src\net\url.cpp src\net\http_client.cpp ^
  src\source\soundcloud_auth.cpp src\source\soundcloud_source.cpp src\source\soundcloud_resolver.cpp src\source\lrclib_source.cpp ^
  src\audio\mci_player.cpp build\slmm_res.o -o slmm.exe -Wl,--gc-sections -s -lwinmm -lwinhttp -lshell32 %OPENSSL_LIBS%
if errorlevel 1 goto :fail

echo Built slmm.exe
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
