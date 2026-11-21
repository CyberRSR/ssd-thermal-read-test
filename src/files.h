#pragma once

#include <windows.h>

#define SOURCE_FILE_LIMIT 16
#define SOURCE_FILE_MIN_SIZE (64ULL * 1024ULL * 1024ULL)

typedef struct {
    WCHAR *path;
    ULONGLONG size;
} SourceFile;

typedef struct {
    SourceFile items[SOURCE_FILE_LIMIT];
    UINT count;
} FileList;

typedef struct {
    HANDLE thread;
    HWND notifyWindow;
    UINT notifyMessage;
    UINT generation;
    volatile LONG cancel;
    BOOL completed;
    DWORD directories;
    DWORD inaccessible;
    WCHAR root[16];
    FileList files;
} FileScanner;

void file_list_clear(FileList *list);
BOOL file_list_copy(FileList *destination, const FileList *source);

void file_scanner_init(FileScanner *scanner);
BOOL file_scanner_start(FileScanner *scanner, WCHAR driveLetter, HWND window, UINT message);
void file_scanner_finish(FileScanner *scanner);
void file_scanner_cancel_wait(FileScanner *scanner);
void file_scanner_destroy(FileScanner *scanner);
