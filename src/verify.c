#include "verify.h"

#include <stdio.h>
#include <string.h>

#include "engine.h"
#include "files.h"
#include "temperature.h"

static int verify_run(WCHAR drive)
{
    FileScanner scanner;
    TemperatureMonitor monitor;
    EngineConfig config = {1048576, 2, 4};
    Engine *engine = NULL;
    ULONGLONG bytes;
    WCHAR error[512];
    WCHAR details[512];
    int temperature = 0;
    BOOL temperatureValid;
    BOOL monitorOpen;
    int result = 0;

    file_scanner_init(&scanner);
    printf("Scanning %c:\\ for large files (read-only)...\n", (char)drive);
    if (!file_scanner_start(&scanner, drive, NULL, 0)) {
        printf("Scanner failed to start.\n");
        return 2;
    }
    WaitForSingleObject(scanner.thread, INFINITE);
    file_scanner_finish(&scanner);
    printf("Files found: %u\n", scanner.files.count);
    if (scanner.files.count == 0) {
        file_scanner_destroy(&scanner);
        return 2;
    }

    monitorOpen = temperature_monitor_open(&monitor, drive, error, ARRAYSIZE(error));
    temperatureValid = monitorOpen && temperature_monitor_read(&monitor, &temperature, details, ARRAYSIZE(details));
    if (temperatureValid) {
        printf("Temperature: %d C (maximum across volume disks)\n", temperature);
    } else {
        printf("Temperature: unavailable\n");
        result = 2;
    }

    engine = engine_create(&config, &scanner.files);
    if (engine == NULL || !engine_start(engine)) {
        printf("Engine start failed.\n");
        engine_destroy(engine);
        if (monitorOpen) {
            temperature_monitor_close(&monitor);
        }
        file_scanner_destroy(&scanner);
        return 2;
    }
    Sleep(5000);
    bytes = engine_total_bytes(engine);
    engine_request_stop(engine);
    while (!engine_is_stopped(engine)) {
        Sleep(20);
    }
    if (engine_get_error(engine, error, ARRAYSIZE(error))) {
        printf("Read engine failed.\n");
        result = 2;
    }
    printf("Read: %.2f MiB in 5 s; average %.2f MiB/s\n", (double)bytes / (1024.0 * 1024.0),
           (double)bytes / (5.0 * 1024.0 * 1024.0));
    if (bytes == 0) {
        result = 2;
    }
    engine_destroy(engine);
    if (monitorOpen) {
        temperature_monitor_close(&monitor);
    }
    file_scanner_destroy(&scanner);
    printf(result == 0 ? "VERIFY OK\n" : "VERIFY FAILED\n");
    return result;
}

int verify_maybe_run(const WCHAR *commandLine)
{
    const WCHAR prefix[] = L"--verify";
    WCHAR drive;

    if (commandLine == NULL || wcsncmp(commandLine, prefix, wcslen(prefix)) != 0) {
        return -1;
    }
    commandLine += wcslen(prefix);
    while (*commandLine == L' ') {
        ++commandLine;
    }
    drive = commandLine[0] != L'\0' ? commandLine[0] : L'D';
    if (drive >= L'a' && drive <= L'z') {
        drive -= L'a' - L'A';
    }
    if (drive < L'A' || drive > L'Z') {
        return 2;
    }
    return verify_run(drive);
}
