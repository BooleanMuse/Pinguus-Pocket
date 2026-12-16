// ============================================================================
// Platform.h — procesos (ffmpeg), diálogos nativos y archivos con rutas UTF-8.
//
// Igual que en el Pinguus original, todo lo que necesita <windows.h> vive en
// Platform.cpp: windows.h declara Rectangle(), DrawText(), CloseWindow()...
// con los mismos nombres que raylib y no pueden convivir en el mismo .cpp.
//
// Diferencia con el original: aquí los procesos se lanzan con CreateProcessW
// y la línea de comandos en UTF-8 convertida a UTF-16, sin pasar por cmd.exe.
// Así un vídeo en "Música/canción ñ.mp4" llega intacto a ffmpeg.
// ============================================================================
#pragma once
#include <string>
#include <vector>
#include <cstdio>
#include <cstddef>

namespace plat {

// Lanza un programa y espera. Devuelve el código de salida (-1 si no arrancó).
// Si `output` no es nulo recoge stdout+stderr.
int Run(const std::string& cmdline, std::string* output = nullptr);

// Proceso al que se le escribe por stdin (exportación de vídeo a ffmpeg).
// stderr va a `logPath` para poder enseñar el error si algo falla.
struct Pipe;
Pipe* OpenWritePipe(const std::string& cmdline, const std::string& logPath);
bool  PipeWrite(Pipe* p, const void* data, size_t n);
int   PipeClose(Pipe* p, bool kill = false);   // devuelve el código de salida

// Process whose stdout we read as a stream (video playback through ffmpeg).
struct RPipe;
RPipe* OpenReadPipe(const std::string& cmdline);
size_t RPipeRead(RPipe* p, void* buf, size_t n);   // blocks until n bytes or EOF; returns bytes read
void   RPipeClose(RPipe* p);                        // kills the process if still running

// Diálogos. `patterns` separados por espacios: "*.mp4 *.mov".
bool OpenFileDialog(const char* title, const char* patterns, std::vector<std::string>& out, bool multi);
bool SaveFileDialog(const char* title, const char* defaultName, std::string& out);
bool FolderDialog(const char* title, std::string& out);
// Files in a folder (and its subfolders up to `depth`), full paths
std::vector<std::string> ListFiles(const std::string& dir, int depth = 1);

FILE* FOpen(const std::string& pathUtf8, const char* mode);
bool  Exists(const std::string& pathUtf8);
long long FileSize(const std::string& pathUtf8);
void  MakeDirs(const std::string& pathUtf8);
void  Remove(const std::string& pathUtf8);
std::string ExeDir();                 // con barra final
void  Reveal(const std::string& pathUtf8);  // abre el explorador señalando el archivo
double Now();                          // segundos, reloj monótono

bool ReadFile(const std::string& path, std::string& out);
// `n` bytes from `offset` (fewer at the end of the file)
bool ReadFileRange(const std::string& path, long long offset, size_t n, std::string& out);
bool Rename(const std::string& from, const std::string& to);   // replaces `to`
void Touch(const std::string& path);                            // modified time = now
struct FileInfo { std::string path; long long size = 0; long long mtime = 0; };
std::vector<FileInfo> ListFilesInfo(const std::string& dir);    // files directly in dir
bool WriteFile(const std::string& path, const std::string& data);

// Argumentos del programa en UTF-8 (en Windows argv llega en ANSI y rompe acentos).
std::vector<std::string> Args(int argc, char** argv);

// Comillas para un argumento de línea de comandos.
std::string Q(const std::string& s);

} // namespace plat
