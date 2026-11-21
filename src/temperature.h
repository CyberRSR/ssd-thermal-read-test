#pragma once

#include <windows.h>

#define TEMPERATURE_MAX_DISKS 32

typedef struct {
    DWORD diskNumber;
    HANDLE handle;
} TemperatureDisk;

typedef struct {
    TemperatureDisk disks[TEMPERATURE_MAX_DISKS];
    UINT count;
} TemperatureMonitor;

BOOL temperature_monitor_open(TemperatureMonitor *monitor, WCHAR driveLetter, WCHAR *error, SIZE_T errorLength);
BOOL temperature_monitor_read(TemperatureMonitor *monitor, int *temperature, WCHAR *details, SIZE_T detailsLength);
void temperature_monitor_close(TemperatureMonitor *monitor);
