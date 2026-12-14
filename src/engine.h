#pragma once

#include <windows.h>
#include "files.h"

#define ENGINE_MAX_THREADS 32
#define ENGINE_MAX_QUEUE_DEPTH 64
#define ENGINE_MIN_BLOCK_SIZE (64U * 1024U)
#define ENGINE_MAX_BLOCK_SIZE (256U * 1024U * 1024U)

typedef struct {
    DWORD blockSize;
    UINT threadCount;
    UINT queueDepth;
} EngineConfig;

typedef struct Engine Engine;

Engine *engine_create(const EngineConfig *config, const FileList *files);
BOOL engine_start(Engine *engine);
void engine_request_stop(Engine *engine);
BOOL engine_is_stopped(Engine *engine);
void engine_destroy(Engine *engine);
ULONGLONG engine_total_bytes(const Engine *engine);
BOOL engine_get_error(Engine *engine, WCHAR *message, SIZE_T messageLength);
