#include <windows.h>
#include <commctrl.h>
#include <strsafe.h>
#include <stdlib.h>

#include "chart.h"
#include "engine.h"
#include "files.h"
#include "temperature.h"
#include "verify.h"

#define APP_TITLE L"SSD Thermal Read Test"
#define TIMER_ID 1
#define WM_SCAN_COMPLETE (WM_APP + 10)

enum {
    IDC_SETTINGS = 100,
    IDC_DRIVE_LABEL,
    IDC_DRIVE,
    IDC_BLOCK_LABEL,
    IDC_BLOCK,
    IDC_THREADS_LABEL,
    IDC_THREADS,
    IDC_QUEUE_LABEL,
    IDC_QUEUE,
    IDC_TEMP_LABEL,
    IDC_TEMP_LIMIT,
    IDC_DROP_LABEL,
    IDC_DROP_LIMIT,
    IDC_MEMORY,
    IDC_READ_ONLY,
    IDC_SCAN,
    IDC_START,
    IDC_STOP,
    IDC_STATS,
    IDC_TEMP_STATS,
    IDC_FILES_LABEL,
    IDC_FILES,
    IDC_STATUS,
    IDM_EXIT,
    IDM_ABOUT
};

typedef struct {
    HINSTANCE instance;
    HWND window;
    UINT dpi;
    HFONT font;
    HWND speedChart;
    HWND temperatureChart;
    FileScanner scanner;
    BOOL scanning;
    TemperatureMonitor temperatureMonitor;
    BOOL temperatureMonitorOpen;
    WCHAR temperatureError[256];
    WCHAR temperatureDetails[512];
    Engine *engine;
    BOOL running;
    BOOL stopping;
    ChartHistory history;
    LARGE_INTEGER frequency;
    LARGE_INTEGER startTime;
    LARGE_INTEGER lastSampleTime;
    ULONGLONG lastSampleBytes;
    ULONGLONG lastTotalBytes;
    double currentSpeed;
    double averageSpeed;
    double dropPercent;
    int currentTemperature;
    int maximumTemperature;
    BOOL temperatureValid;
    TemperatureReading temperatureReading;
    WCHAR lastError[512];
    ULONGLONG nextIdleTemperature;
    LARGE_INTEGER nextIdleSample;
} App;

static App g_app;

static int scale(int value)
{
    return MulDiv(value, (INT)g_app.dpi, 96);
}

static void set_status(const WCHAR *text)
{
    SetWindowTextW(GetDlgItem(g_app.window, IDC_STATUS), text);
}

static void format_speed(double value, WCHAR *text, SIZE_T length)
{
    if (value >= 1024.0 * 1024.0 * 1024.0) {
        StringCchPrintfW(text, length, L"%.2f ГиБ/с", value / (1024.0 * 1024.0 * 1024.0));
    } else {
        StringCchPrintfW(text, length, L"%.0f МиБ/с", value / (1024.0 * 1024.0));
    }
}

static void format_data(ULONGLONG bytes, WCHAR *text, SIZE_T length)
{
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        StringCchPrintfW(text, length, L"%.2f ГиБ", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else {
        StringCchPrintfW(text, length, L"%.1f МиБ", (double)bytes / (1024.0 * 1024.0));
    }
}

static double elapsed_seconds(void)
{
    LARGE_INTEGER now;
    if (g_app.startTime.QuadPart == 0) {
        return 0;
    }
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - g_app.startTime.QuadPart) / g_app.frequency.QuadPart;
}

static void format_elapsed(double seconds, WCHAR *text, SIZE_T length)
{
    ULONG total = (ULONG)seconds;
    StringCchPrintfW(text, length, L"%02lu:%02lu", total / 60, total % 60);
}

static WCHAR selected_drive(void)
{
    LRESULT selection = SendDlgItemMessageW(g_app.window, IDC_DRIVE, CB_GETCURSEL, 0, 0);
    if (selection == CB_ERR) {
        return 0;
    }
    return (WCHAR)SendDlgItemMessageW(g_app.window, IDC_DRIVE, CB_GETITEMDATA, selection, 0);
}

static void update_memory(void)
{
    LRESULT blockIndex = SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_GETCURSEL, 0, 0);
    LRESULT threadIndex = SendDlgItemMessageW(g_app.window, IDC_THREADS, CB_GETCURSEL, 0, 0);
    LRESULT queueIndex = SendDlgItemMessageW(g_app.window, IDC_QUEUE, CB_GETCURSEL, 0, 0);
    ULONGLONG bytes;
    WCHAR text[96];

    if (blockIndex == CB_ERR || threadIndex == CB_ERR || queueIndex == CB_ERR) {
        return;
    }
    bytes = (ULONGLONG)SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_GETITEMDATA, blockIndex, 0) *
            (threadIndex + 1) * (queueIndex + 1);
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        StringCchPrintfW(text, ARRAYSIZE(text), L"Буферы: %.1f ГиБ",
                         (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else {
        StringCchPrintfW(text, ARRAYSIZE(text), L"Буферы: %.0f МиБ",
                         (double)bytes / (1024.0 * 1024.0));
    }
    SetDlgItemTextW(g_app.window, IDC_MEMORY, text);
}

static void update_controls(void)
{
    BOOL canConfigure = !g_app.running && !g_app.scanning;
    EnableWindow(GetDlgItem(g_app.window, IDC_DRIVE), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_BLOCK), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_THREADS), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_QUEUE), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_TEMP_LIMIT), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_DROP_LIMIT), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_SCAN), canConfigure);
    EnableWindow(GetDlgItem(g_app.window, IDC_START),
                 canConfigure && g_app.scanner.files.count != 0);
    EnableWindow(GetDlgItem(g_app.window, IDC_STOP), g_app.running && !g_app.stopping);
}

static void refresh_files(void)
{
    HWND list = GetDlgItem(g_app.window, IDC_FILES);
    UINT index;

    ListView_DeleteAllItems(list);
    for (index = 0; index < g_app.scanner.files.count; ++index) {
        const SourceFile *file = &g_app.scanner.files.items[index];
        const WCHAR *path = file->path;
        WCHAR size[64];
        LVITEMW item = {0};
        if (wcsncmp(path, L"\\\\?\\", 4) == 0) {
            path += 4;
        }
        if (file->size >= 1024ULL * 1024ULL * 1024ULL) {
            StringCchPrintfW(size, ARRAYSIZE(size), L"%.2f ГиБ",
                             (double)file->size / (1024.0 * 1024.0 * 1024.0));
        } else {
            StringCchPrintfW(size, ARRAYSIZE(size), L"%.0f МиБ",
                             (double)file->size / (1024.0 * 1024.0));
        }
        item.mask = LVIF_TEXT;
        item.iItem = index;
        item.pszText = (WCHAR *)path;
        ListView_InsertItem(list, &item);
        ListView_SetItemText(list, index, 1, size);
    }
}

static void start_scan(void)
{
    WCHAR drive = selected_drive();
    WCHAR text[128];

    if (drive == 0 || g_app.running) {
        return;
    }
    g_app.scanning = file_scanner_start(&g_app.scanner, drive, g_app.window, WM_SCAN_COMPLETE) != 0;
    ListView_DeleteAllItems(GetDlgItem(g_app.window, IDC_FILES));
    if (g_app.scanning) {
        StringCchPrintfW(text, ARRAYSIZE(text), L"Поиск больших файлов на %c:\\ — только метаданные…", drive);
        set_status(text);
    } else {
        set_status(L"Не удалось запустить поиск файлов");
    }
    update_controls();
}

static void update_temperature(void)
{
    g_app.temperatureValid = FALSE;
    ZeroMemory(&g_app.temperatureReading, sizeof(g_app.temperatureReading));
    if (g_app.temperatureMonitorOpen) {
        g_app.temperatureValid = temperature_monitor_read(&g_app.temperatureMonitor, &g_app.temperatureReading,
                                                           g_app.temperatureDetails,
                                                           ARRAYSIZE(g_app.temperatureDetails)) != 0;
    }
    if (g_app.temperatureValid) {
        g_app.currentTemperature = g_app.temperatureReading.maximum;
        if (g_app.maximumTemperature < -999 || g_app.currentTemperature > g_app.maximumTemperature) {
            g_app.maximumTemperature = g_app.currentTemperature;
        }
    } else if (!g_app.temperatureMonitorOpen) {
        StringCchCopyW(g_app.temperatureDetails, ARRAYSIZE(g_app.temperatureDetails), g_app.temperatureError);
    } else {
        StringCchCopyW(g_app.temperatureDetails, ARRAYSIZE(g_app.temperatureDetails),
                       L"Температура не возвращена драйвером");
    }
}

static void drive_changed(void)
{
    WCHAR drive = selected_drive();

    if (drive == 0) {
        return;
    }
    if (g_app.temperatureMonitorOpen) {
        temperature_monitor_close(&g_app.temperatureMonitor);
        g_app.temperatureMonitorOpen = FALSE;
    }
    g_app.temperatureMonitorOpen = temperature_monitor_open(&g_app.temperatureMonitor, drive,
                                                              g_app.temperatureError,
                                                              ARRAYSIZE(g_app.temperatureError)) != 0;
    g_app.maximumTemperature = -1000;
    chart_history_reset(&g_app.history);
    g_app.nextIdleSample.QuadPart = 0;
    update_temperature();
    InvalidateRect(g_app.temperatureChart, NULL, FALSE);
    start_scan();
}

static void add_idle_temperature_sample(void)
{
    LARGE_INTEGER now;
    ChartSample sample;

    QueryPerformanceCounter(&now);
    if (g_app.nextIdleSample.QuadPart != 0 && now.QuadPart < g_app.nextIdleSample.QuadPart) {
        return;
    }
    g_app.nextIdleSample.QuadPart = now.QuadPart + g_app.frequency.QuadPart;
    ZeroMemory(&sample, sizeof(sample));
    sample.time = (double)now.QuadPart / g_app.frequency.QuadPart;
    sample.temperature = g_app.currentTemperature;
    sample.temperatureValid = g_app.temperatureValid;
    sample.sensorCount = g_app.temperatureReading.count;
    if (sample.sensorCount != 0) {
        CopyMemory(sample.sensors, g_app.temperatureReading.sensors,
                   sample.sensorCount * sizeof(sample.sensors[0]));
    }
    chart_history_add(&g_app.history, &sample);
}

static void update_stats(void)
{
    WCHAR speed[64];
    WCHAR average[64];
    WCHAR data[64];
    WCHAR elapsed[64];
    WCHAR baseline[64];
    WCHAR text[512];
    ULONGLONG bytes = g_app.engine != NULL ? engine_total_bytes(g_app.engine) : g_app.lastTotalBytes;
    double seconds = elapsed_seconds();

    format_speed(g_app.currentSpeed, speed, ARRAYSIZE(speed));
    g_app.averageSpeed = seconds > 0 ? (double)bytes / seconds : 0;
    format_speed(g_app.averageSpeed, average, ARRAYSIZE(average));
    format_data(bytes, data, ARRAYSIZE(data));
    format_elapsed(seconds, elapsed, ARRAYSIZE(elapsed));
    StringCchPrintfW(text, ARRAYSIZE(text),
                     L"Скорость: %s   |   Средняя: %s   |   Прочитано: %s   |   Время: %s", speed,
                     average, data, elapsed);
    SetDlgItemTextW(g_app.window, IDC_STATS, text);

    format_speed(g_app.history.baseline, baseline, ARRAYSIZE(baseline));
    if (g_app.temperatureValid) {
        StringCchPrintfW(text, ARRAYSIZE(text),
                         L"Температура: %d °C   |   Максимум: %d °C   |   Базовая скорость: %s   |   Падение: %.1f%%",
                         g_app.currentTemperature, g_app.maximumTemperature, baseline, g_app.dropPercent);
    } else {
        StringCchPrintfW(text, ARRAYSIZE(text),
                         L"Температура: нет данных   |   Базовая скорость: %s   |   Падение: %.1f%%", baseline,
                         g_app.dropPercent);
    }
    SetDlgItemTextW(g_app.window, IDC_TEMP_STATS, text);
}

static void add_sample(void)
{
    LARGE_INTEGER now;
    double delta;
    double elapsed;
    ULONGLONG bytes = engine_total_bytes(g_app.engine);
    ChartSample sample;
    UINT previousCount = g_app.history.count;
    UINT averageCount = 0;
    double average = 0;

    QueryPerformanceCounter(&now);
    delta = (double)(now.QuadPart - g_app.lastSampleTime.QuadPart) / g_app.frequency.QuadPart;
    if (delta < 0.90) {
        return;
    }
    elapsed = (double)(now.QuadPart - g_app.startTime.QuadPart) / g_app.frequency.QuadPart;
    g_app.currentSpeed = delta > 0 ? (double)(bytes - g_app.lastSampleBytes) / delta : 0;
    g_app.lastSampleBytes = bytes;
    g_app.lastSampleTime = now;
    update_temperature();

    ZeroMemory(&sample, sizeof(sample));
    sample.time = elapsed;
    sample.speed = g_app.currentSpeed;
    sample.temperature = g_app.currentTemperature;
    sample.temperatureValid = g_app.temperatureValid;
    sample.sensorCount = g_app.temperatureReading.count;
    if (sample.sensorCount != 0) {
        CopyMemory(sample.sensors, g_app.temperatureReading.sensors,
                   sample.sensorCount * sizeof(sample.sensors[0]));
    }

    average = sample.speed;
    averageCount = 1;
    while (averageCount < 5 && averageCount <= previousCount) {
        average += chart_history_at(&g_app.history, previousCount - averageCount)->speed;
        ++averageCount;
    }
    average /= averageCount;
    if (previousCount + 1 >= 10 && average > g_app.history.baseline) {
        g_app.history.baseline = average;
    }
    g_app.dropPercent = g_app.history.baseline > 0
                            ? (g_app.history.baseline - average) / g_app.history.baseline * 100.0
                            : 0;
    if (g_app.dropPercent < 0) {
        g_app.dropPercent = 0;
    }
    sample.speedDrop = previousCount + 1 >= 10 && g_app.dropPercent >= g_app.history.dropThreshold;
    sample.thermalDrop = sample.speedDrop && sample.temperatureValid &&
                         sample.temperature >= g_app.history.temperatureThreshold;
    chart_history_add(&g_app.history, &sample);

    if (sample.thermalDrop) {
        WCHAR status[256];
        StringCchPrintfW(status, ARRAYSIZE(status),
                         L"ПАДЕНИЕ ПРИ ВЫСОКОЙ ТЕМПЕРАТУРЕ: -%.1f%% при %d °C", g_app.dropPercent,
                         sample.temperature);
        set_status(status);
    } else if (sample.speedDrop) {
        WCHAR status[256];
        StringCchPrintfW(status, ARRAYSIZE(status), L"Падение скорости: -%.1f%% (температурный порог не достигнут)",
                         g_app.dropPercent);
        set_status(status);
    } else {
        set_status(g_app.temperatureDetails);
    }
    InvalidateRect(g_app.speedChart, NULL, FALSE);
    InvalidateRect(g_app.temperatureChart, NULL, FALSE);
}

static BOOL read_settings(EngineConfig *config)
{
    LRESULT index;
    WCHAR *end;
    WCHAR text[32];
    long temperature;
    long drop;

    index = SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_GETCURSEL, 0, 0);
    config->blockSize = (DWORD)SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_GETITEMDATA, index, 0);
    index = SendDlgItemMessageW(g_app.window, IDC_THREADS, CB_GETCURSEL, 0, 0);
    config->threadCount = (UINT)index + 1;
    index = SendDlgItemMessageW(g_app.window, IDC_QUEUE, CB_GETCURSEL, 0, 0);
    config->queueDepth = (UINT)index + 1;

    GetDlgItemTextW(g_app.window, IDC_TEMP_LIMIT, text, ARRAYSIZE(text));
    temperature = wcstol(text, &end, 10);
    if (end == text || temperature < 40 || temperature > 110) {
        MessageBoxW(g_app.window, L"Температурный порог должен быть от 40 до 110 °C.", APP_TITLE,
                    MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    GetDlgItemTextW(g_app.window, IDC_DROP_LIMIT, text, ARRAYSIZE(text));
    drop = wcstol(text, &end, 10);
    if (end == text || drop < 5 || drop > 90) {
        MessageBoxW(g_app.window, L"Порог падения скорости должен быть от 5 до 90%.", APP_TITLE,
                    MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    g_app.history.temperatureThreshold = (int)temperature;
    g_app.history.dropThreshold = (int)drop;
    return TRUE;
}

static void start_test(void)
{
    EngineConfig config;
    DWORD error = ERROR_SUCCESS;

    if (g_app.running || g_app.scanning || g_app.scanner.files.count == 0) {
        return;
    }
    if (!read_settings(&config)) {
        return;
    }
    g_app.engine = engine_create(&config, &g_app.scanner.files);
    if (g_app.engine == NULL || !engine_start(g_app.engine)) {
        error = GetLastError();
        engine_destroy(g_app.engine);
        g_app.engine = NULL;
        WCHAR message[256];
        StringCchPrintfW(message, ARRAYSIZE(message), L"Не удалось запустить тест. Код ошибки: 0x%08lX", error);
        MessageBoxW(g_app.window, message, APP_TITLE, MB_OK | MB_ICONERROR);
        return;
    }

    chart_history_reset(&g_app.history);
    QueryPerformanceCounter(&g_app.startTime);
    g_app.lastSampleTime = g_app.startTime;
    g_app.lastSampleBytes = 0;
    g_app.lastTotalBytes = 0;
    g_app.currentSpeed = 0;
    g_app.averageSpeed = 0;
    g_app.dropPercent = 0;
    g_app.maximumTemperature = -1000;
    g_app.lastError[0] = L'\0';
    g_app.nextIdleSample.QuadPart = 0;
    g_app.running = TRUE;
    g_app.stopping = FALSE;
    update_temperature();
    update_controls();
    update_stats();
    set_status(L"Идёт постоянное чтение. Запись не выполняется.");
}

static void stop_test(void)
{
    if (g_app.engine != NULL && !g_app.stopping) {
        g_app.stopping = TRUE;
        engine_request_stop(g_app.engine);
        set_status(L"Остановка: ожидание завершения уже выданных запросов…");
        update_controls();
    }
}

static void on_timer(void)
{
    if (g_app.engine != NULL) {
        if (!g_app.stopping && engine_get_error(g_app.engine, g_app.lastError, ARRAYSIZE(g_app.lastError))) {
            g_app.stopping = TRUE;
            engine_request_stop(g_app.engine);
            update_controls();
        }
        if (engine_is_stopped(g_app.engine)) {
            g_app.lastTotalBytes = engine_total_bytes(g_app.engine);
            engine_destroy(g_app.engine);
            g_app.engine = NULL;
            g_app.running = FALSE;
            g_app.stopping = FALSE;
            update_controls();
            update_stats();
            InvalidateRect(g_app.speedChart, NULL, FALSE);
            InvalidateRect(g_app.temperatureChart, NULL, FALSE);
            if (g_app.lastError[0] != L'\0') {
                set_status(L"Тест остановлен из-за ошибки чтения");
                MessageBoxW(g_app.window, g_app.lastError, APP_TITLE, MB_OK | MB_ICONERROR);
            } else {
                set_status(L"Тест остановлен. Данные графиков остались только в памяти.");
            }
        } else if (!g_app.stopping) {
            add_sample();
            update_stats();
        }
    } else if (GetTickCount64() >= g_app.nextIdleTemperature) {
        g_app.nextIdleTemperature = GetTickCount64() + 2000;
        update_temperature();
        add_idle_temperature_sample();
        InvalidateRect(g_app.temperatureChart, NULL, FALSE);
        if (!g_app.scanning) {
            set_status(g_app.temperatureDetails);
        }
    }
}

static HWND add_control(const WCHAR *className, const WCHAR *text, DWORD style, int identifier,
                        HMENU menu)
{
    HWND control = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                                   g_app.window, menu, g_app.instance, NULL);
    (void)identifier;
    SendMessage(control, WM_SETFONT, (WPARAM)g_app.font, FALSE);
    return control;
}

static HWND add_label(const WCHAR *text, int identifier)
{
    return add_control(L"STATIC", text, SS_LEFT | SS_CENTERIMAGE, identifier, (HMENU)(INT_PTR)identifier);
}

static HWND add_combo(int identifier)
{
    return add_control(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP, identifier, (HMENU)(INT_PTR)identifier);
}

static HWND add_button(const WCHAR *text, int identifier)
{
    return add_control(WC_BUTTONW, text, WS_TABSTOP, identifier, (HMENU)(INT_PTR)identifier);
}

static void create_controls(void)
{
    HWND list;
    LVCOLUMNW column = {0};
    int index;

    add_control(WC_BUTTONW, L"Настройки теста", BS_GROUPBOX, IDC_SETTINGS, (HMENU)(INT_PTR)IDC_SETTINGS);
    add_label(L"Диск", IDC_DRIVE_LABEL);
    add_combo(IDC_DRIVE);
    add_label(L"Блок", IDC_BLOCK_LABEL);
    add_combo(IDC_BLOCK);
    add_label(L"Потоки", IDC_THREADS_LABEL);
    add_combo(IDC_THREADS);
    add_label(L"Очередь/поток", IDC_QUEUE_LABEL);
    add_combo(IDC_QUEUE);
    add_label(L"Порог температуры, °C", IDC_TEMP_LABEL);
    HWND edit = add_control(WC_EDITW, L"70", ES_NUMBER | ES_CENTER | WS_TABSTOP | WS_BORDER,
                            IDC_TEMP_LIMIT, (HMENU)(INT_PTR)IDC_TEMP_LIMIT);
    SendMessage(edit, EM_SETLIMITTEXT, 3, 0);
    add_label(L"Падение скорости, %", IDC_DROP_LABEL);
    edit = add_control(WC_EDITW, L"20", ES_NUMBER | ES_CENTER | WS_TABSTOP | WS_BORDER, IDC_DROP_LIMIT,
                       (HMENU)(INT_PTR)IDC_DROP_LIMIT);
    SendMessage(edit, EM_SETLIMITTEXT, 2, 0);
    add_label(L"", IDC_MEMORY);
    add_label(L"Только чтение; файлы и логи не создаются", IDC_READ_ONLY);
    add_button(L"Обновить файлы", IDC_SCAN);
    add_button(L"Старт", IDC_START);
    add_button(L"Стоп", IDC_STOP);
    add_label(L"", IDC_STATS);
    add_label(L"", IDC_TEMP_STATS);
    add_label(L"До 16 самых больших файлов (≥64 МиБ):", IDC_FILES_LABEL);

    list = add_control(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_TABSTOP |
                                              WS_BORDER,
                       IDC_FILES, (HMENU)(INT_PTR)IDC_FILES);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.pszText = L"Файл";
    column.cx = 800;
    ListView_InsertColumn(list, 0, &column);
    column.pszText = L"Размер";
    column.cx = 110;
    column.iSubItem = 1;
    ListView_InsertColumn(list, 1, &column);
    add_label(L"", IDC_STATUS);

    g_app.speedChart = chart_create(g_app.instance, g_app.window, &g_app.history, FALSE);
    g_app.temperatureChart = chart_create(g_app.instance, g_app.window, &g_app.history, TRUE);

    const DWORD blocks[] = {65536, 131072, 262144, 524288, 1048576, 2097152, 4194304, 8388608, 16777216, 33554432, 67108864, 134217728, 268435456};
    const WCHAR *blockNames[] = {L"64 КиБ", L"128 КиБ", L"256 КиБ", L"512 КиБ",
                                 L"1 МиБ", L"2 МиБ", L"4 МиБ", L"8 МиБ", L"16 МиБ", L"32 МиБ", L"64 МиБ", L"128 МиБ",
                                 L"256 МиБ"};
    for (index = 0; index < (int)ARRAYSIZE(blocks); ++index) {
        LRESULT item = SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_ADDSTRING, 0, (LPARAM)blockNames[index]);
        SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_SETITEMDATA, item, blocks[index]);
    }
    SendDlgItemMessageW(g_app.window, IDC_BLOCK, CB_SETCURSEL, 4, 0);
    for (index = 1; index <= ENGINE_MAX_THREADS; ++index) {
        WCHAR text[16];
        StringCchPrintfW(text, ARRAYSIZE(text), L"%d", index);
        SendDlgItemMessageW(g_app.window, IDC_THREADS, CB_ADDSTRING, 0, (LPARAM)text);
    }
    SendDlgItemMessageW(g_app.window, IDC_THREADS, CB_SETCURSEL, 3, 0);
    for (index = 1; index <= ENGINE_MAX_QUEUE_DEPTH; ++index) {
        WCHAR text[16];
        StringCchPrintfW(text, ARRAYSIZE(text), L"%d", index);
        SendDlgItemMessageW(g_app.window, IDC_QUEUE, CB_ADDSTRING, 0, (LPARAM)text);
    }
    SendDlgItemMessageW(g_app.window, IDC_QUEUE, CB_SETCURSEL, 7, 0);
}

static void populate_drives(void)
{
    DWORD drives = GetLogicalDrives();
    int index;
    int selected = -1;

    for (index = 0; index < 26; ++index) {
        if ((drives & (1UL << index)) != 0) {
            WCHAR root[] = {L'A' + (WCHAR)index, L':', L'\\', L'\0'};
            if (GetDriveTypeW(root) == DRIVE_FIXED) {
                WCHAR label[128] = L"";
                WCHAR item[256];
                ULARGE_INTEGER freeBytes;
                ULARGE_INTEGER totalBytes;
                GetVolumeInformationW(root, label, ARRAYSIZE(label), NULL, NULL, NULL, NULL, 0);
                GetDiskFreeSpaceExW(root, &freeBytes, &totalBytes, NULL);
                StringCchPrintfW(item, ARRAYSIZE(item), L"%s — %.2f ТиБ%s%s", root,
                                 (double)totalBytes.QuadPart / (1024.0 * 1024.0 * 1024.0 * 1024.0),
                                 label[0] != L'\0' ? L" — " : L"", label);
                LRESULT itemIndex = SendDlgItemMessageW(g_app.window, IDC_DRIVE, CB_ADDSTRING, 0, (LPARAM)item);
                SendDlgItemMessageW(g_app.window, IDC_DRIVE, CB_SETITEMDATA, itemIndex, L'A' + index);
                if (index == 3) {
                    selected = (int)itemIndex;
                }
                if (selected < 0) {
                    selected = 0;
                }
            }
        }
    }
    if (selected >= 0) {
        SendDlgItemMessageW(g_app.window, IDC_DRIVE, CB_SETCURSEL, selected, 0);
        drive_changed();
    }
}

static void move_control(int identifier, int x, int y, int width, int height)
{
    MoveWindow(GetDlgItem(g_app.window, identifier), scale(x), scale(y), scale(width), scale(height), TRUE);
}

static void layout_window(void)
{
    RECT client;
    int width;
    int height;
    int chartTop = 374;
    int statusHeight = 26;
    int chartHeight;

    GetClientRect(g_app.window, &client);
    width = (client.right - client.left) * 96 / (INT)g_app.dpi;
    height = (client.bottom - client.top) * 96 / (INT)g_app.dpi;
    chartHeight = (height - chartTop - statusHeight - 22) / 2;

    move_control(IDC_SETTINGS, 12, 10, width - 24, 132);
    move_control(IDC_DRIVE_LABEL, 26, 31, 42, 24);
    move_control(IDC_DRIVE, 72, 30, 225, 300);
    move_control(IDC_BLOCK_LABEL, 312, 31, 45, 24);
    move_control(IDC_BLOCK, 360, 30, 105, 300);
    move_control(IDC_THREADS_LABEL, 480, 31, 62, 24);
    move_control(IDC_THREADS, 546, 30, 66, 300);
    move_control(IDC_QUEUE_LABEL, 628, 31, 110, 24);
    move_control(IDC_QUEUE, 742, 30, 66, 300);
    move_control(IDC_MEMORY, 824, 31, width - 850, 24);
    move_control(IDC_TEMP_LABEL, 26, 77, 168, 24);
    move_control(IDC_TEMP_LIMIT, 198, 76, 55, 24);
    move_control(IDC_DROP_LABEL, 270, 77, 150, 24);
    move_control(IDC_DROP_LIMIT, 424, 76, 55, 24);
    move_control(IDC_SCAN, 496, 74, 130, 30);
    move_control(IDC_START, 638, 74, 110, 30);
    move_control(IDC_STOP, 760, 74, 110, 30);
    move_control(IDC_READ_ONLY, 824, 77, width - 850, 24);
    move_control(IDC_STATS, 18, 148, width - 36, 26);
    move_control(IDC_TEMP_STATS, 18, 174, width - 36, 26);
    move_control(IDC_FILES_LABEL, 18, 204, width - 36, 20);
    move_control(IDC_FILES, 18, 226, width - 36, 136);
    move_control(IDC_STATUS, 12, height - 28, width - 24, 24);
    MoveWindow(g_app.speedChart, scale(12), scale(chartTop), scale(width - 24), scale(chartHeight), TRUE);
    MoveWindow(g_app.temperatureChart, scale(12), scale(chartTop + chartHeight + 10), scale(width - 24),
               scale(chartHeight), TRUE);
    ListView_SetColumnWidth(GetDlgItem(g_app.window, IDC_FILES), 0, scale(width - 36 - 116));
    ListView_SetColumnWidth(GetDlgItem(g_app.window, IDC_FILES), 1, scale(110));
}

static void create_menu(void)
{
    HMENU menu = CreateMenu();
    HMENU fileMenu = CreatePopupMenu();
    HMENU testMenu = CreatePopupMenu();
    HMENU helpMenu = CreatePopupMenu();
    AppendMenuW(fileMenu, MF_STRING, IDM_EXIT, L"Выход");
    AppendMenuW(testMenu, MF_STRING, IDC_START, L"Старт");
    AppendMenuW(testMenu, MF_STRING, IDC_STOP, L"Стоп");
    AppendMenuW(testMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(testMenu, MF_STRING, IDC_SCAN, L"Обновить список файлов");
    AppendMenuW(helpMenu, MF_STRING, IDM_ABOUT, L"О программе и признаках троттлинга");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)fileMenu, L"Файл");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)testMenu, L"Тест");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)helpMenu, L"Справка");
    SetMenu(g_app.window, menu);
}

static void show_about(void)
{
    MessageBoxW(
        g_app.window,
        L"Программа открывает только заранее найденные большие файлы с GENERIC_READ. "
        L"Тестовые файлы, настройки и логи на диск не записываются.\n\n"
        L"Очередь задаётся на каждый поток. Используются overlapped ReadFile, FILE_FLAG_NO_BUFFERING "
        L"и выровненные буферы.\n\n"
        L"Базовая скорость — максимум пятисекундного среднего после 10 секунд прогрева. "
        L"Оранжевый участок означает падение на заданный процент; красный — падение при температуре "
        L"не ниже заданного порога. Это диагностический признак, а не аппаратный флаг троттлинга.\n\n"
        L"Для NVMe отображаются composite и все доступные датчики 1–8 отдельными цветными линиями. "
        L"Для RAID-тома линии подписаны номером SSD, а порог проверяется по максимальной температуре. "
        L"История — 3600 секунд, только в памяти.",
        APP_TITLE, MB_OK | MB_ICONINFORMATION);
}

static BOOL CALLBACK set_child_font(HWND child, LPARAM font)
{
    SendMessage(child, WM_SETFONT, (WPARAM)font, TRUE);
    return TRUE;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_DRIVE:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                drive_changed();
            }
            return 0;
        case IDC_BLOCK:
        case IDC_THREADS:
        case IDC_QUEUE:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                update_memory();
            }
            return 0;
        case IDC_START:
            start_test();
            return 0;
        case IDC_STOP:
            stop_test();
            return 0;
        case IDC_SCAN:
            start_scan();
            return 0;
        case IDM_EXIT:
            SendMessage(hwnd, WM_CLOSE, 0, 0);
            return 0;
        case IDM_ABOUT:
            show_about();
            return 0;
        default:
            break;
        }
        break;
    case WM_SCAN_COMPLETE:
        if ((UINT)wParam == g_app.scanner.generation) {
            file_scanner_finish(&g_app.scanner);
            g_app.scanning = FALSE;
            refresh_files();
            update_controls();
            WCHAR status[256];
            if (g_app.scanner.files.count == 0) {
                set_status(L"Большие файлы не найдены. Выберите другой диск.");
            } else {
                StringCchPrintfW(status, ARRAYSIZE(status), L"Найдено файлов: %u. %s",
                                 g_app.scanner.files.count, g_app.temperatureDetails);
                set_status(status);
            }
        }
        return 0;
    case WM_TIMER:
        if (wParam == TIMER_ID) {
            on_timer();
        }
        return 0;
    case WM_SIZE:
        layout_window();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *info = (MINMAXINFO *)lParam;
        info->ptMinTrackSize.x = scale(1100);
        info->ptMinTrackSize.y = scale(780);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *suggested = (const RECT *)lParam;
        g_app.dpi = HIWORD(wParam);
        DeleteObject(g_app.font);
        g_app.font = CreateFontW(-MulDiv(9, (INT)g_app.dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        EnumChildWindows(hwnd, set_child_font, (LPARAM)g_app.font);
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout_window();
        return 0;
    }
    case WM_CLOSE:
        file_scanner_cancel_wait(&g_app.scanner);
        if (g_app.engine != NULL) {
            engine_request_stop(g_app.engine);
            engine_destroy(g_app.engine);
            g_app.engine = NULL;
        }
        if (g_app.temperatureMonitorOpen) {
            temperature_monitor_close(&g_app.temperatureMonitor);
            g_app.temperatureMonitorOpen = FALSE;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        file_scanner_destroy(&g_app.scanner);
        DeleteObject(g_app.font);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previousInstance, WCHAR *commandLine, int showCommand)
{
    WNDCLASSEXW windowClass = {sizeof(windowClass)};
    INITCOMMONCONTROLSEX commonControls = {sizeof(commonControls), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES};

    int verifyResult;

    (void)previousInstance;
    verifyResult = verify_maybe_run(commandLine);
    if (verifyResult >= 0) {
        return verifyResult;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    InitCommonControlsEx(&commonControls);
    ZeroMemory(&g_app, sizeof(g_app));
    g_app.instance = instance;
    g_app.dpi = GetDpiForSystem();
    g_app.history.temperatureThreshold = 70;
    g_app.history.dropThreshold = 20;
    g_app.maximumTemperature = -1000;
    QueryPerformanceFrequency(&g_app.frequency);
    file_scanner_init(&g_app.scanner);
    g_app.font = CreateFontW(-MulDiv(9, (INT)g_app.dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    if (!chart_register_class(instance)) {
        return 1;
    }
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = window_proc;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    windowClass.hCursor = LoadCursor(NULL, IDC_ARROW);
    windowClass.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    windowClass.lpszClassName = L"SsdThermalTestWindow";
    windowClass.hIconSm = windowClass.hIcon;
    if (RegisterClassExW(&windowClass) == 0) {
        return 1;
    }

    g_app.window = CreateWindowExW(0, windowClass.lpszClassName, APP_TITLE, WS_OVERLAPPEDWINDOW,
                                   CW_USEDEFAULT, CW_USEDEFAULT, scale(1200), scale(900), NULL, NULL,
                                   instance, NULL);
    if (g_app.window == NULL) {
        return 1;
    }
    create_controls();
    create_menu();
    layout_window();
    update_memory();
    update_controls();
    populate_drives();
    update_stats();
    SetTimer(g_app.window, TIMER_ID, 250, NULL);
    ShowWindow(g_app.window, showCommand);
    UpdateWindow(g_app.window);

    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(g_app.window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return (int)message.wParam;
}
