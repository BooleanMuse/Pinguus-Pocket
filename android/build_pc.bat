@echo off
rem Pinguus Pocket for the PC (testing): MSYS2 mingw64 + raylib, like Pinguus MV.
setlocal
cd /d "%~dp0"
if "%MINGW%"=="" set MINGW=C:\msys64\mingw64
set PATH=%MINGW%\bin;%PATH%
if not exist build_pc mkdir build_pc
g++ -std=c++20 -O2 -c ..\src\Platform.cpp -o build_pc\Platform.o || exit /b 1
g++ -std=c++20 -O2 -Wall -Wno-unused-function -Wno-unused-variable -c src\media_win.cpp -o build_pc\media.o || exit /b 1
g++ -std=c++20 -O2 -Wall -c src\grab_win.cpp -o build_pc\grab.o || exit /b 1
windres res_win\pocket.rc -O coff -o build_pc\icon.o || exit /b 1
g++ -std=c++20 -O2 -Wall -Wno-unused-function -Wno-unused-variable -c src\pads.cpp -o build_pc\pads.o || exit /b 1
g++ -std=c++20 -O2 -Wall -c src\midi_pc.cpp -o build_pc\midi.o || exit /b 1
g++ build_pc\pads.o build_pc\media.o build_pc\midi.o build_pc\grab.o build_pc\icon.o build_pc\Platform.o -o PinguusPocket.exe -static -mwindows -lraylib -l:libglfw3.dll.a -lopengl32 -lgdi32 -lwinmm -lcomdlg32 -lole32 -lshell32 -luuid -lmfplat -lmfreadwrite -lmfuuid -lmf -lpropsys -lwininet || exit /b 1
copy /y "%MINGW%\bin\glfw3.dll" . >nul
rem the desktop version, ready to give: PinguusPocket_Windows\ and PinguusPocket_Windows.zip
if not exist PinguusPocket_Windows mkdir PinguusPocket_Windows
copy /y PinguusPocket.exe PinguusPocket_Windows\ >nul
if errorlevel 1 (
  echo error: PinguusPocket_Windows\PinguusPocket.exe is in use - close Pinguus Pocket and build again
  exit /b 1
)
copy /y glfw3.dll PinguusPocket_Windows\ >nul
if exist yt-dlp.exe copy /y yt-dlp.exe PinguusPocket_Windows\ >nul
if exist PinguusPocket_Windows.zip del PinguusPocket_Windows.zip
rem only the program: a pocket_data\ made by running it from that folder stays out
set ZIPFILES=PinguusPocket_Windows\PinguusPocket.exe PinguusPocket_Windows\glfw3.dll
if exist PinguusPocket_Windows\yt-dlp.exe set ZIPFILES=%ZIPFILES% PinguusPocket_Windows\yt-dlp.exe
%SystemRoot%\System32\tar.exe -a -c -f PinguusPocket_Windows.zip %ZIPFILES%
echo Done: PinguusPocket.exe
