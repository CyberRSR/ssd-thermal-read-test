#include "temperature.h"

#include <winioctl.h>
#include <strsafe.h>

static BOOL temperature_is_valid(int value)
{
    return value >= -80 && value <= 200;
}

static BOOL query_standard_temperature(HANDLE handle, STORAGE_PROPERTY_ID property, int *temperature)
{
    BYTE buffer[4096];
    STORAGE_PROPERTY_QUERY *query = (STORAGE_PROPERTY_QUERY *)buffer;
    STORAGE_TEMPERATURE_DATA_DESCRIPTOR *descriptor = (STORAGE_TEMPERATURE_DATA_DESCRIPTOR *)buffer;
    DWORD returned = 0;
    UINT index;
    UINT count;
    int selected = 0;
    BOOL found = FALSE;

    ZeroMemory(buffer, sizeof(buffer));
    query->PropertyId = property;
    query->QueryType = PropertyStandardQuery;
    if (!DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, buffer, sizeof(buffer), buffer,
                         sizeof(buffer), &returned, NULL) ||
        returned < (DWORD)FIELD_OFFSET(STORAGE_TEMPERATURE_DATA_DESCRIPTOR, TemperatureInfo)) {
        return FALSE;
    }
    if (descriptor->Version < (DWORD)FIELD_OFFSET(STORAGE_TEMPERATURE_DATA_DESCRIPTOR, TemperatureInfo) ||
        descriptor->Size < (DWORD)FIELD_OFFSET(STORAGE_TEMPERATURE_DATA_DESCRIPTOR, TemperatureInfo) ||
        descriptor->Size > returned) {
        return FALSE;
    }

    count = (descriptor->Size - (DWORD)FIELD_OFFSET(STORAGE_TEMPERATURE_DATA_DESCRIPTOR, TemperatureInfo)) /
            sizeof(STORAGE_TEMPERATURE_INFO);
    if (descriptor->InfoCount < count) {
        count = descriptor->InfoCount;
    }
    for (index = 0; index < count; ++index) {
        const STORAGE_TEMPERATURE_INFO *info = &descriptor->TemperatureInfo[index];
        int value = info->Temperature;
        if ((USHORT)info->Temperature == STORAGE_TEMPERATURE_VALUE_NOT_REPORTED ||
            !temperature_is_valid(value)) {
            continue;
        }
        if (info->Index == 0) {
            *temperature = value;
            return TRUE;
        }
        if (!found || value > selected) {
            selected = value;
            found = TRUE;
        }
    }
    if (found) {
        *temperature = selected;
    }
    return found;
}

static BOOL query_nvme_temperature(HANDLE handle, STORAGE_PROPERTY_ID property, int *temperature)
{
    BYTE buffer[FIELD_OFFSET(STORAGE_PROPERTY_QUERY, AdditionalParameters) +
                sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + 512];
    STORAGE_PROPERTY_QUERY *query = (STORAGE_PROPERTY_QUERY *)buffer;
    STORAGE_PROTOCOL_DATA_DESCRIPTOR *descriptor = (STORAGE_PROTOCOL_DATA_DESCRIPTOR *)buffer;
    STORAGE_PROTOCOL_SPECIFIC_DATA *protocol;
    DWORD returned = 0;
    const BYTE *data;
    SIZE_T dataBase;
    int kelvin;

    ZeroMemory(buffer, sizeof(buffer));
    query->PropertyId = property;
    query->QueryType = PropertyStandardQuery;
    protocol = (STORAGE_PROTOCOL_SPECIFIC_DATA *)query->AdditionalParameters;
    protocol->ProtocolType = ProtocolTypeNvme;
    protocol->DataType = NVMeDataTypeLogPage;
    protocol->ProtocolDataRequestValue = 0x02;
    protocol->ProtocolDataOffset = sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
    protocol->ProtocolDataLength = 512;

    if (!DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, buffer, sizeof(buffer), buffer,
                         sizeof(buffer), &returned, NULL) ||
        returned < sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR)) {
        return FALSE;
    }
    if (descriptor->Version != sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR) ||
        descriptor->Size != sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR)) {
        return FALSE;
    }

    protocol = &descriptor->ProtocolSpecificData;
    dataBase = FIELD_OFFSET(STORAGE_PROTOCOL_DATA_DESCRIPTOR, ProtocolSpecificData);
    if (protocol->ProtocolDataOffset < sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) ||
        protocol->ProtocolDataLength < 2 || protocol->ProtocolDataOffset > sizeof(buffer) - dataBase - 2) {
        return FALSE;
    }
    data = (const BYTE *)protocol + protocol->ProtocolDataOffset;
    kelvin = (int)data[0] | ((int)data[1] << 8);
    *temperature = kelvin - 273;
    return temperature_is_valid(*temperature);
}

static BOOL query_disk_temperature(HANDLE handle, int *temperature, const WCHAR **source)
{
    if (handle == INVALID_HANDLE_VALUE) {
        return FALSE;
    }
    if (query_standard_temperature(handle, StorageDeviceTemperatureProperty, temperature) ||
        query_standard_temperature(handle, StorageAdapterTemperatureProperty, temperature)) {
        *source = L"Windows";
        return TRUE;
    }
    if (query_nvme_temperature(handle, StorageDeviceProtocolSpecificProperty, temperature) ||
        query_nvme_temperature(handle, StorageAdapterProtocolSpecificProperty, temperature)) {
        *source = L"NVMe SMART";
        return TRUE;
    }
    return FALSE;
}

BOOL temperature_monitor_open(TemperatureMonitor *monitor, WCHAR driveLetter, WCHAR *error,
                              SIZE_T errorLength)
{
    WCHAR path[32];
    HANDLE volume;
    BYTE buffer[sizeof(VOLUME_DISK_EXTENTS) + 63 * sizeof(DISK_EXTENT)];
    VOLUME_DISK_EXTENTS *extents = (VOLUME_DISK_EXTENTS *)buffer;
    DWORD returned = 0;
    UINT index;

    ZeroMemory(monitor, sizeof(*monitor));
    if (error != NULL && errorLength > 0) {
        error[0] = L'\0';
    }
    StringCchPrintfW(path, ARRAYSIZE(path), L"\\\\.\\%c:", driveLetter);
    volume = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, NULL);
    if (volume == INVALID_HANDLE_VALUE) {
        if (error != NULL) {
            StringCchPrintfW(error, errorLength, L"Не удалось открыть том для определения SSD (0x%08lX)",
                             GetLastError());
        }
        return FALSE;
    }

    ZeroMemory(buffer, sizeof(buffer));
    if (!DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, buffer, sizeof(buffer),
                         &returned, NULL)) {
        if (error != NULL) {
            StringCchPrintfW(error, errorLength, L"IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS: 0x%08lX",
                             GetLastError());
        }
        CloseHandle(volume);
        return FALSE;
    }
    CloseHandle(volume);

    for (index = 0; index < extents->NumberOfDiskExtents && index < 64; ++index) {
        DWORD diskNumber = extents->Extents[index].DiskNumber;
        UINT diskIndex;
        for (diskIndex = 0; diskIndex < monitor->count; ++diskIndex) {
            if (monitor->disks[diskIndex].diskNumber == diskNumber) {
                break;
            }
        }
        if (diskIndex < monitor->count || monitor->count >= TEMPERATURE_MAX_DISKS) {
            continue;
        }

        monitor->disks[monitor->count].diskNumber = diskNumber;
        StringCchPrintfW(path, ARRAYSIZE(path), L"\\\\.\\PhysicalDrive%lu", diskNumber);
        monitor->disks[monitor->count].handle =
            CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        ++monitor->count;
    }

    if (monitor->count == 0) {
        if (error != NULL) {
            StringCchCopyW(error, errorLength, L"Физические диски тома не обнаружены");
        }
        return FALSE;
    }
    return TRUE;
}

BOOL temperature_monitor_read(TemperatureMonitor *monitor, int *temperature, WCHAR *details,
                              SIZE_T detailsLength)
{
    UINT index;
    UINT validCount = 0;
    int maximum = 0;

    if (details != NULL && detailsLength > 0) {
        details[0] = L'\0';
    }
    for (index = 0; index < monitor->count; ++index) {
        int value = 0;
        const WCHAR *source = L"";
        WCHAR item[96];

        if (query_disk_temperature(monitor->disks[index].handle, &value, &source)) {
            StringCchPrintfW(item, ARRAYSIZE(item), L"SSD %lu: %d °C (%s)", monitor->disks[index].diskNumber,
                             value, source);
            if (validCount == 0 || value > maximum) {
                maximum = value;
            }
            ++validCount;
        } else {
            StringCchPrintfW(item, ARRAYSIZE(item), L"SSD %lu: нет данных",
                             monitor->disks[index].diskNumber);
        }
        if (details != NULL) {
            if (index != 0) {
                StringCchCatW(details, detailsLength, L"  |  ");
            }
            StringCchCatW(details, detailsLength, item);
        }
    }
    if (validCount != 0) {
        *temperature = maximum;
        return TRUE;
    }
    return FALSE;
}

void temperature_monitor_close(TemperatureMonitor *monitor)
{
    UINT index;

    for (index = 0; index < monitor->count; ++index) {
        if (monitor->disks[index].handle != INVALID_HANDLE_VALUE) {
            CloseHandle(monitor->disks[index].handle);
        }
    }
    ZeroMemory(monitor, sizeof(*monitor));
}
