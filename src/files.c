#include "files.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <strsafe.h>

#define PATH_CAPACITY 32768

static void file_list_add(FileList *list, const WCHAR *path, ULONGLONG size)
{
    UINT position;
    WCHAR *copy;

    if (size < SOURCE_FILE_MIN_SIZE) {
        return;
    }
    if (list->count == SOURCE_FILE_LIMIT && size <= list->items[list->count - 1].size) {
        return;
    }

    position = 0;
    while (position < list->count && list->items[position].size >= size) {
        ++position;
    }
    if (position == SOURCE_FILE_LIMIT) {
        return;
    }

    copy = (WCHAR *)malloc((wcslen(path) + 1) * sizeof(WCHAR));
    if (copy == NULL) {
        return;
    }
    StringCchCopyW(copy, wcslen(path) + 1, path);

    if (list->count == SOURCE_FILE_LIMIT) {
        free(list->items[list->count - 1].path);
    } else {
        ++list->count;
    }
    if (list->count - position > 1) {
        memmove(&list->items[position + 1], &list->items[position],
                (list->count - position - 1) * sizeof(list->items[0]));
    }
    list->items[position].path = copy;
    list->items[position].size = size;
}

void file_list_clear(FileList *list)
{
    UINT index;

    if (list == NULL) {
        return;
    }
    for (index = 0; index < list->count; ++index) {
        free(list->items[index].path);
    }
    ZeroMemory(list, sizeof(*list));
}

BOOL file_list_copy(FileList *destination, const FileList *source)
{
    UINT index;

    ZeroMemory(destination, sizeof(*destination));
    for (index = 0; index < source->count; ++index) {
        SIZE_T length = wcslen(source->items[index].path) + 1;
        destination->items[index].path = (WCHAR *)malloc(length * sizeof(WCHAR));
        if (destination->items[index].path == NULL) {
            file_list_clear(destination);
            return FALSE;
        }
        StringCchCopyW(destination->items[index].path, length, source->items[index].path);
        destination->items[index].size = source->items[index].size;
        ++destination->count;
    }
    return TRUE;
}

static BOOL path_append(WCHAR *path, SIZE_T *length, const WCHAR *suffix)
{
    SIZE_T suffixLength = wcslen(suffix);

    if (*length + suffixLength + 1 >= PATH_CAPACITY) {
        return FALSE;
    }
    memcpy(path + *length, suffix, (suffixLength + 1) * sizeof(WCHAR));
    *length += suffixLength;
    return TRUE;
}

static BOOL scanner_directory_is_skipped(const WCHAR *name)
{
    return _wcsicmp(name, L"$Recycle.Bin") == 0 ||
           _wcsicmp(name, L"$RECYCLE.BIN") == 0 ||
           _wcsicmp(name, L"System Volume Information") == 0;
}

static void scanner_add_file(FileScanner *scanner, const WCHAR *path, const WIN32_FIND_DATAW *data)
{
    ULONGLONG size;

    if ((data->dwFileAttributes & (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_OFFLINE |
                                   FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) != 0) {
        return;
    }
    size = ((ULONGLONG)data->nFileSizeHigh << 32) | data->nFileSizeLow;
    file_list_add(&scanner->files, path, size);
}

static void scanner_walk(FileScanner *scanner, WCHAR *path, SIZE_T *length)
{
    WIN32_FIND_DATAW data;
    HANDLE find;
    SIZE_T directoryLength = *length;

    if (scanner->cancel || !path_append(path, length, L"\\*")) {
        return;
    }
    find = FindFirstFileExW(path, FindExInfoBasic, &data, FindExSearchNameMatch, NULL,
                            FIND_FIRST_EX_LARGE_FETCH);
    *length = directoryLength;
    path[*length] = L'\0';
    if (find == INVALID_HANDLE_VALUE) {
        ++scanner->inaccessible;
        return;
    }

    do {
        SIZE_T savedLength;
        DWORD attributes = data.dwFileAttributes;

        if (scanner->cancel) {
            break;
        }
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0 ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            continue;
        }

        savedLength = *length;
        if (!path_append(path, length, L"\\") || !path_append(path, length, data.cFileName)) {
            *length = savedLength;
            path[*length] = L'\0';
            continue;
        }

        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!scanner_directory_is_skipped(data.cFileName)) {
                ++scanner->directories;
                scanner_walk(scanner, path, length);
            }
        } else {
            scanner_add_file(scanner, path, &data);
        }
        *length = savedLength;
        path[*length] = L'\0';
    } while (FindNextFileW(find, &data));

    FindClose(find);
}

static DWORD WINAPI scanner_thread(void *parameter)
{
    FileScanner *scanner = (FileScanner *)parameter;
    WCHAR *path = (WCHAR *)malloc(PATH_CAPACITY * sizeof(WCHAR));
    SIZE_T length;

    if (path != NULL) {
        StringCchCopyW(path, PATH_CAPACITY, scanner->root);
        length = wcslen(path);
        if (length > 0 && path[length - 1] == L'\\') {
            path[--length] = L'\0';
        }
        scanner_walk(scanner, path, &length);
        free(path);
    }

    scanner->completed = TRUE;
    if (scanner->notifyWindow != NULL) {
        PostMessage(scanner->notifyWindow, scanner->notifyMessage, scanner->generation, 0);
    }
    return 0;
}

void file_scanner_init(FileScanner *scanner)
{
    ZeroMemory(scanner, sizeof(*scanner));
}

BOOL file_scanner_start(FileScanner *scanner, WCHAR driveLetter, HWND window, UINT message)
{
    file_scanner_cancel_wait(scanner);
    file_list_clear(&scanner->files);
    scanner->cancel = 0;
    scanner->completed = FALSE;
    scanner->directories = 0;
    scanner->inaccessible = 0;
    scanner->notifyWindow = window;
    scanner->notifyMessage = message;
    ++scanner->generation;
    swprintf(scanner->root, ARRAYSIZE(scanner->root), L"\\\\?\\%c:", driveLetter);
    scanner->thread = CreateThread(NULL, 0, scanner_thread, scanner, 0, NULL);
    return scanner->thread != NULL;
}

void file_scanner_finish(FileScanner *scanner)
{
    if (scanner->thread != NULL) {
        CloseHandle(scanner->thread);
        scanner->thread = NULL;
    }
}

void file_scanner_cancel_wait(FileScanner *scanner)
{
    if (scanner->thread != NULL) {
        InterlockedExchange(&scanner->cancel, 1);
        WaitForSingleObject(scanner->thread, INFINITE);
        file_scanner_finish(scanner);
    }
}

void file_scanner_destroy(FileScanner *scanner)
{
    file_scanner_cancel_wait(scanner);
    file_list_clear(&scanner->files);
}
