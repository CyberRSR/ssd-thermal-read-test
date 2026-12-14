#include "engine.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <strsafe.h>

typedef struct {
    OVERLAPPED overlapped;
    HANDLE event;
    void *buffer;
    DWORD fileIndex;
    BOOL pending;
} ReadRequest;

typedef struct {
    Engine *engine;
    UINT index;
    volatile LONG64 bytes;
} WorkerState;

struct Engine {
    EngineConfig config;
    FileList files;
    HANDLE threads[ENGINE_MAX_THREADS];
    WorkerState workers[ENGINE_MAX_THREADS];
    UINT threadCount;
    volatile LONG stop;
    volatile LONG fatal;
    CRITICAL_SECTION errorLock;
    WCHAR errorMessage[512];
};

typedef struct {
    Engine *engine;
    UINT workerIndex;
    HANDLE *handles;
    ULONGLONG *sizes;
    ULONGLONG *offsets;
    UINT nextFile;
    ULONGLONG totalBytes;
} WorkerContext;

static void engine_fail(Engine *engine, DWORD error, const WCHAR *operation, const WCHAR *path)
{
    WCHAR *systemMessage = NULL;

    if (error == ERROR_SUCCESS) {
        error = ERROR_GEN_FAILURE;
    }
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                   (WCHAR *)&systemMessage, 0, NULL);

    EnterCriticalSection(&engine->errorLock);
    if (!engine->fatal) {
        InterlockedExchange(&engine->fatal, 1);
        InterlockedExchange(&engine->stop, 1);
        swprintf(engine->errorMessage, ARRAYSIZE(engine->errorMessage), L"%s\n%s\n%s (0x%08lX)",
                 operation, path != NULL ? path : L"",
                 systemMessage != NULL ? systemMessage : L"Unknown error", error);
    }
    LeaveCriticalSection(&engine->errorLock);
    if (systemMessage != NULL) {
        LocalFree(systemMessage);
    }
}

static void worker_account_bytes(WorkerContext *context, DWORD bytes)
{
    context->totalBytes += bytes;
    InterlockedExchange64(&context->engine->workers[context->workerIndex].bytes,
                          (LONG64)context->totalBytes);
}

static BOOL worker_issue(WorkerContext *context, ReadRequest *request)
{
    Engine *engine = context->engine;
    UINT attempt;
    DWORD bytesRead = 0;
    ULONGLONG offset = 0;

    for (attempt = 0; attempt < engine->files.count; ++attempt) {
        UINT index = context->nextFile;
        context->nextFile = (context->nextFile + 1) % engine->files.count;
        if (context->handles[index] == INVALID_HANDLE_VALUE) {
            continue;
        }

        request->fileIndex = index;
        offset = context->offsets[index];
        context->offsets[index] += engine->config.blockSize;
        if (context->offsets[index] > context->sizes[index] - engine->config.blockSize) {
            context->offsets[index] = 0;
        }
        break;
    }
    if (attempt == engine->files.count) {
        engine_fail(engine, ERROR_FILE_NOT_FOUND, L"Нет доступного файла для чтения", NULL);
        return FALSE;
    }

    ResetEvent(request->event);
    request->overlapped.Offset = (DWORD)offset;
    request->overlapped.OffsetHigh = (DWORD)(offset >> 32);
    if (ReadFile(context->handles[request->fileIndex], request->buffer, engine->config.blockSize,
                 &bytesRead, &request->overlapped)) {
        request->pending = FALSE;
        worker_account_bytes(context, bytesRead);
        return TRUE;
    }

    if (GetLastError() == ERROR_IO_PENDING) {
        request->pending = TRUE;
        return TRUE;
    }

    engine_fail(engine, GetLastError(), L"Не удалось запустить чтение файла",
                engine->files.items[request->fileIndex].path);
    return FALSE;
}

static BOOL worker_prepare_files(WorkerContext *context)
{
    Engine *engine = context->engine;
    UINT index;
    UINT validCount = 0;
    UINT tooSmallCount = 0;
    DWORD lastError = ERROR_FILE_NOT_FOUND;

    for (index = 0; index < engine->files.count; ++index) {
        LARGE_INTEGER size;
        HANDLE handle = CreateFileW(engine->files.items[index].path, GENERIC_READ, FILE_SHARE_READ,
                                    NULL, OPEN_EXISTING,
                                    FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING |
                                        FILE_FLAG_SEQUENTIAL_SCAN,
                                    NULL);
        context->handles[index] = INVALID_HANDLE_VALUE;
        if (handle == INVALID_HANDLE_VALUE) {
            lastError = GetLastError();
            continue;
        }
        if (!GetFileSizeEx(handle, &size)) {
            lastError = GetLastError();
            CloseHandle(handle);
            continue;
        }
        if (size.QuadPart < (LONGLONG)engine->config.blockSize) {
            ++tooSmallCount;
            CloseHandle(handle);
            continue;
        }

        context->handles[index] = handle;
        context->sizes[index] = (ULONGLONG)size.QuadPart;
        context->offsets[index] =
            (((ULONGLONG)(context->workerIndex + 1) * engine->config.queueDepth +
              index) %
             (context->sizes[index] / engine->config.blockSize)) *
            engine->config.blockSize;
        ++validCount;
    }

    if (validCount == 0) {
        engine_fail(engine, lastError,
                    tooSmallCount == engine->files.count
                        ? L"Все найденные файлы меньше размера блока"
                        : L"Не удалось открыть найденные файлы",
                    engine->files.items[0].path);
        return FALSE;
    }
    return TRUE;
}

static void worker_cancel_and_drain(WorkerContext *context, ReadRequest *requests)
{
    Engine *engine = context->engine;
    UINT index;

    if (context->handles != NULL) {
        for (index = 0; index < engine->files.count; ++index) {
            if (context->handles[index] != INVALID_HANDLE_VALUE) {
                CancelIoEx(context->handles[index], NULL);
            }
        }
    }
    if (requests != NULL) {
        for (index = 0; index < engine->config.queueDepth; ++index) {
            if (requests[index].pending) {
            DWORD bytes = 0;
            if (GetOverlappedResult(context->handles[requests[index].fileIndex],
                                    &requests[index].overlapped, &bytes, TRUE)) {
                worker_account_bytes(context, bytes);
            }
                requests[index].pending = FALSE;
            }
        }
    }
}

static DWORD WINAPI worker_thread(void *parameter)
{
    WorkerState *worker = (WorkerState *)parameter;
    Engine *engine = worker->engine;
    UINT workerIndex = worker->index;
    WorkerContext context;
    ReadRequest *requests = NULL;
    HANDLE *waitEvents = NULL;
    UINT index;
    UINT pendingCount = 0;

    ZeroMemory(&context, sizeof(context));
    context.engine = engine;
    context.workerIndex = workerIndex;
    context.handles = (HANDLE *)calloc(engine->files.count, sizeof(HANDLE));
    context.sizes = (ULONGLONG *)calloc(engine->files.count, sizeof(ULONGLONG));
    context.offsets = (ULONGLONG *)calloc(engine->files.count, sizeof(ULONGLONG));
    requests = (ReadRequest *)calloc(engine->config.queueDepth, sizeof(ReadRequest));
    waitEvents = (HANDLE *)calloc(engine->config.queueDepth, sizeof(HANDLE));
    if (context.handles == NULL || context.sizes == NULL || context.offsets == NULL ||
        requests == NULL || waitEvents == NULL) {
        engine_fail(engine, ERROR_NOT_ENOUGH_MEMORY, L"Недостаточно памяти для потока чтения", NULL);
        goto cleanup;
    }

    for (index = 0; index < engine->files.count; ++index) {
        context.handles[index] = INVALID_HANDLE_VALUE;
    }
    for (index = 0; index < engine->config.queueDepth; ++index) {
        requests[index].event = CreateEventW(NULL, FALSE, FALSE, NULL);
        requests[index].buffer = VirtualAlloc(NULL, engine->config.blockSize, MEM_COMMIT | MEM_RESERVE,
                                              PAGE_READWRITE);
        if (requests[index].event == NULL || requests[index].buffer == NULL) {
            engine_fail(engine, GetLastError() != ERROR_SUCCESS ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY,
                        L"Не удалось выделить буферы чтения", NULL);
            goto cleanup;
        }
        requests[index].overlapped.hEvent = requests[index].event;
        waitEvents[index] = requests[index].event;
    }

    if (!worker_prepare_files(&context)) {
        goto cleanup;
    }

    while (!engine->stop) {
        DWORD waitResult;

        for (index = 0; index < engine->config.queueDepth && !engine->stop; ++index) {
            if (!requests[index].pending) {
                if (!worker_issue(&context, &requests[index])) {
                    goto cleanup;
                }
                if (requests[index].pending) {
                    ++pendingCount;
                }
            }
        }

        if (pendingCount == 0) {
            continue;
        }
        waitResult = WaitForMultipleObjects(engine->config.queueDepth, waitEvents, FALSE, 100);
        if (waitResult == WAIT_TIMEOUT) {
            continue;
        }
        if (waitResult >= WAIT_OBJECT_0 &&
            waitResult < WAIT_OBJECT_0 + engine->config.queueDepth) {
            index = waitResult - WAIT_OBJECT_0;
            if (requests[index].pending) {
                DWORD bytes = 0;
                if (!GetOverlappedResult(context.handles[requests[index].fileIndex],
                                         &requests[index].overlapped, &bytes, FALSE)) {
                    DWORD error = GetLastError();
                    if (error != ERROR_OPERATION_ABORTED) {
                        engine_fail(engine, error, L"Ошибка чтения файла",
                                    engine->files.items[requests[index].fileIndex].path);
                        goto cleanup;
                    }
                } else {
                    worker_account_bytes(&context, bytes);
                }
                requests[index].pending = FALSE;
                --pendingCount;
            }
        } else if (waitResult == WAIT_FAILED) {
            engine_fail(engine, GetLastError(), L"Ошибка ожидания запросов чтения", NULL);
            goto cleanup;
        }
    }

cleanup:
    worker_cancel_and_drain(&context, requests);
    if (requests != NULL) {
        for (index = 0; index < engine->config.queueDepth; ++index) {
            if (requests[index].event != NULL) {
                CloseHandle(requests[index].event);
            }
            if (requests[index].buffer != NULL) {
                VirtualFree(requests[index].buffer, 0, MEM_RELEASE);
            }
        }
    }
    if (context.handles != NULL) {
        for (index = 0; index < engine->files.count; ++index) {
            if (context.handles[index] != INVALID_HANDLE_VALUE) {
                CloseHandle(context.handles[index]);
            }
        }
    }
    free(context.handles);
    free(context.sizes);
    free(context.offsets);
    free(requests);
    free(waitEvents);
    return 0;
}

Engine *engine_create(const EngineConfig *config, const FileList *files)
{
    Engine *engine;

    if (config == NULL || files == NULL || files->count == 0 ||
        config->blockSize < ENGINE_MIN_BLOCK_SIZE ||
        config->blockSize > ENGINE_MAX_BLOCK_SIZE ||
        (config->blockSize & (config->blockSize - 1)) != 0 ||
        config->threadCount == 0 || config->threadCount > ENGINE_MAX_THREADS ||
        config->queueDepth == 0 || config->queueDepth > ENGINE_MAX_QUEUE_DEPTH) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }

    engine = (Engine *)calloc(1, sizeof(*engine));
    if (engine == NULL) {
        return NULL;
    }
    engine->config = *config;
    InitializeCriticalSection(&engine->errorLock);
    if (!file_list_copy(&engine->files, files)) {
        DeleteCriticalSection(&engine->errorLock);
        free(engine);
        return NULL;
    }
    return engine;
}

BOOL engine_start(Engine *engine)
{
    UINT index;

    if (engine == NULL || engine->threadCount != 0) {
        return FALSE;
    }
    for (index = 0; index < engine->config.threadCount; ++index) {
        engine->workers[index].engine = engine;
        engine->workers[index].index = index;
        engine->threads[index] = CreateThread(NULL, 0, worker_thread, &engine->workers[index], 0, NULL);
        if (engine->threads[index] == NULL) {
            InterlockedExchange(&engine->stop, 1);
            if (engine->threadCount != 0) {
                WaitForMultipleObjects(engine->threadCount, engine->threads, TRUE, INFINITE);
            }
            return FALSE;
        }
        ++engine->threadCount;
    }
    return TRUE;
}

void engine_request_stop(Engine *engine)
{
    if (engine != NULL) {
        InterlockedExchange(&engine->stop, 1);
    }
}

BOOL engine_is_stopped(Engine *engine)
{
    UINT index;

    if (engine == NULL) {
        return TRUE;
    }
    for (index = 0; index < engine->threadCount; ++index) {
        if (WaitForSingleObject(engine->threads[index], 0) != WAIT_OBJECT_0) {
            return FALSE;
        }
    }
    return TRUE;
}

void engine_destroy(Engine *engine)
{
    UINT index;

    if (engine == NULL) {
        return;
    }
    engine_request_stop(engine);
    for (index = 0; index < engine->threadCount; ++index) {
        WaitForSingleObject(engine->threads[index], INFINITE);
        CloseHandle(engine->threads[index]);
    }
    file_list_clear(&engine->files);
    DeleteCriticalSection(&engine->errorLock);
    free(engine);
}

ULONGLONG engine_total_bytes(const Engine *engine)
{
    ULONGLONG total = 0;
    UINT index;

    if (engine == NULL) {
        return 0;
    }
    for (index = 0; index < engine->config.threadCount; ++index) {
        total += (ULONGLONG)InterlockedCompareExchange64(
            (volatile LONG64 *)&engine->workers[index].bytes, 0, 0);
    }
    return total;
}

BOOL engine_get_error(Engine *engine, WCHAR *message, SIZE_T messageLength)
{
    BOOL result;

    if (engine == NULL || message == NULL || messageLength == 0) {
        return FALSE;
    }
    EnterCriticalSection(&engine->errorLock);
    result = engine->fatal != 0;
    if (result) {
        StringCchCopyW(message, messageLength, engine->errorMessage);
    }
    LeaveCriticalSection(&engine->errorLock);
    return result;
}
