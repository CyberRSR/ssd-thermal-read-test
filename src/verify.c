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
    TemperatureReading reading = {0};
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
    temperatureValid = monitorOpen && temperature_monitor_read(&monitor, &reading, details, ARRAYSIZE(details));
    if (temperatureValid) {
        printf("Temperature: %d C (maximum across volume disks)\n", reading.maximum);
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

static int sensors_run(WCHAR drive)
{
    TemperatureMonitor monitor;
    TemperatureReading reading;
    WCHAR error[512];
    WCHAR details[2048];
    UINT index;

    if (!temperature_monitor_open(&monitor, drive, error, ARRAYSIZE(error))) {
        printf("Temperature monitor open failed.\n");
        return 2;
    }
    if (!temperature_monitor_read(&monitor, &reading, details, ARRAYSIZE(details))) {
        printf("No temperature sensors returned.\n");
        temperature_monitor_close(&monitor);
        return 2;
    }
    printf("Drive %c: physical disks: %u\n", (char)drive, monitor.count);
    for (index = 0; index < monitor.count; ++index) {
        printf("  PhysicalDrive%lu\n", monitor.disks[index].diskNumber);
    }
    for (index = 0; index < reading.count; ++index) {
        printf("Sensor %u: disk %u, index %u, %d C\n", index, reading.sensors[index].diskIndex,
               reading.sensors[index].sensorIndex, reading.sensors[index].value);
    }
    temperature_monitor_close(&monitor);
    printf("SENSORS OK\n");
    return 0;
}

int verify_maybe_run(const WCHAR *commandLine)
{
    const WCHAR prefix[] = L"--verify";
    const WCHAR sensorsPrefix[] = L"--sensors";
    BOOL sensorsOnly = FALSE;
    WCHAR drive;

    if (commandLine == NULL) {
        return -1;
    }
    if (wcsncmp(commandLine, sensorsPrefix, wcslen(sensorsPrefix)) == 0) {
        commandLine += wcslen(sensorsPrefix);
        sensorsOnly = TRUE;
    } else if (wcsncmp(commandLine, prefix, wcslen(prefix)) == 0) {
        commandLine += wcslen(prefix);
    } else {
        return -1;
    }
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
    return sensorsOnly ? sensors_run(drive) : verify_run(drive);
}
