#pragma once

#include <windows.h>

#define TEMPERATURE_MAX_DISKS 32
#define TEMPERATURE_MAX_SENSORS_PER_DISK 9
#define TEMPERATURE_MAX_SERIES (TEMPERATURE_MAX_DISKS * TEMPERATURE_MAX_SENSORS_PER_DISK)

typedef struct {
    DWORD diskNumber;
    HANDLE handle;
} TemperatureDisk;

typedef struct {
    TemperatureDisk disks[TEMPERATURE_MAX_DISKS];
    UINT count;
} TemperatureMonitor;

typedef struct {
    UINT diskIndex;
    UINT sensorIndex;
    int value;
    BOOL valid;
    WCHAR label[64];
} TemperatureSensor;

typedef struct {
    TemperatureSensor sensors[TEMPERATURE_MAX_SERIES];
    UINT count;
    int maximum;
    BOOL maximumValid;
} TemperatureReading;

BOOL temperature_monitor_open(TemperatureMonitor *monitor, WCHAR driveLetter, WCHAR *error, SIZE_T errorLength);
BOOL temperature_monitor_read(TemperatureMonitor *monitor, TemperatureReading *reading, WCHAR *details,
                              SIZE_T detailsLength);
void temperature_monitor_close(TemperatureMonitor *monitor);
