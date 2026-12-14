#include "chart.h"

#include <math.h>
#include <stdio.h>
#include <strsafe.h>

#define CHART_CLASS_NAME L"SsdThermalChart"
#define CHART_MAX(a, b) ((a) > (b) ? (a) : (b))
#define CHART_MAX_VISIBLE_SENSORS 12

typedef struct {
    ChartHistory *history;
    BOOL temperature;
} ChartWindow;

typedef struct {
    ChartHistory *history;
    BOOL temperature;
} ChartCreate;

typedef struct {
    const ChartSample *sample;
    UINT sensorIndex;
} SensorReference;

static const COLORREF g_sensorColors[] = {
    RGB(255, 174, 66), RGB(64, 190, 255), RGB(110, 220, 120), RGB(210, 120, 255),
    RGB(255, 105, 145), RGB(255, 230, 80), RGB(70, 220, 190), RGB(255, 135, 70),
    RGB(130, 160, 255), RGB(190, 220, 100), RGB(240, 130, 220), RGB(100, 200, 230)
};

void chart_history_reset(ChartHistory *history)
{
    history->start = 0;
    history->count = 0;
    history->baseline = 0;
}

void chart_history_add(ChartHistory *history, const ChartSample *sample)
{
    UINT position;

    if (history->count == CHART_HISTORY_LIMIT) {
        history->start = (history->start + 1) % CHART_HISTORY_LIMIT;
    } else {
        ++history->count;
    }
    position = (history->start + history->count - 1) % CHART_HISTORY_LIMIT;
    history->samples[position] = *sample;
}

const ChartSample *chart_history_at(const ChartHistory *history, UINT index)
{
    if (index >= history->count) {
        return NULL;
    }
    return &history->samples[(history->start + index) % CHART_HISTORY_LIMIT];
}

static void format_speed(double bytesPerSecond, WCHAR *text, SIZE_T length)
{
    if (bytesPerSecond >= 1024.0 * 1024.0 * 1024.0) {
        StringCchPrintfW(text, length, L"%.2f ГиБ/с", bytesPerSecond / (1024.0 * 1024.0 * 1024.0));
    } else {
        StringCchPrintfW(text, length, L"%.0f МиБ/с", bytesPerSecond / (1024.0 * 1024.0));
    }
}

static void format_time(double seconds, WCHAR *text, SIZE_T length)
{
    ULONG total = (ULONG)seconds;
    if (total >= 3600) {
        StringCchPrintfW(text, length, L"%lu:%02lu:%02lu", total / 3600, (total / 60) % 60, total % 60);
    } else {
        StringCchPrintfW(text, length, L"%02lu:%02lu", total / 60, total % 60);
    }
}

static UINT collect_sensor_references(const ChartHistory *history, SensorReference *references)
{
    const ChartSample *latest;
    UINT index;
    UINT count = 0;

    if (history->count == 0) {
        return 0;
    }
    latest = chart_history_at(history, history->count - 1);
    for (index = 0; index < latest->sensorCount && count < CHART_MAX_VISIBLE_SENSORS; ++index) {
        if (latest->sensors[index].valid) {
            references[count].sample = latest;
            references[count].sensorIndex = index;
            ++count;
        }
    }
    return count;
}

static void draw_legend_item(HDC dc, int x, int y, int width, COLORREF color, int penStyle,
                             const WCHAR *text, UINT dpi)
{
    HPEN pen = CreatePen(penStyle, 2, color);
    HPEN oldPen = (HPEN)SelectObject(dc, pen);
    RECT textRect;
    INT lineY = y + MulDiv(7, dpi, 96);

    MoveToEx(dc, x, lineY, NULL);
    LineTo(dc, x + MulDiv(18, dpi, 96), lineY);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    SetTextColor(dc, color);
    textRect.left = x + MulDiv(24, dpi, 96);
    textRect.top = y;
    textRect.right = x + width;
    textRect.bottom = y + MulDiv(17, dpi, 96);
    DrawTextW(dc, text, -1, &textRect, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void draw_legends(ChartWindow *window, HDC dc, const RECT *plot, const SensorReference *references,
                         UINT referenceCount, UINT dpi)
{
    int width = plot->right - plot->left;
    int columns = window->temperature ? (referenceCount > 6 ? 3 : (referenceCount > 2 ? 2 : 1)) : 2;
    int rows;
    int itemWidth;
    UINT index;

    if (columns < 1) {
        columns = 1;
    }
    itemWidth = width / columns;
    rows = window->temperature ? (int)((referenceCount + columns - 1) / columns) : 2;
    if (rows < 1) {
        rows = 1;
    }

    if (window->temperature) {
        for (index = 0; index < referenceCount; ++index) {
            const TemperatureSensor *sensor = &references[index].sample->sensors[references[index].sensorIndex];
            WCHAR text[128];
            int row = (int)index % rows;
            int column = (int)index / rows;
            StringCchPrintfW(text, ARRAYSIZE(text), L"%s: %d °C", sensor->label, sensor->value);
            draw_legend_item(dc, plot->left + column * itemWidth,
                             plot->top + row * MulDiv(18, dpi, 96), itemWidth,
                             g_sensorColors[index % ARRAYSIZE(g_sensorColors)], PS_SOLID, text, dpi);
        }
        draw_legend_item(dc, plot->left, plot->top + rows * MulDiv(18, dpi, 96), itemWidth,
                         RGB(255, 75, 85), PS_DOT, L"Порог температуры", dpi);
    } else {
        draw_legend_item(dc, plot->left, plot->top, itemWidth, RGB(40, 205, 240), PS_SOLID,
                         L"Скорость чтения", dpi);
        draw_legend_item(dc, plot->left + itemWidth, plot->top, itemWidth, RGB(135, 145, 155), PS_DOT,
                         L"Базовая скорость", dpi);
        draw_legend_item(dc, plot->left, plot->top + MulDiv(18, dpi, 96), itemWidth,
                         RGB(255, 174, 66), PS_SOLID, L"Падение скорости", dpi);
        draw_legend_item(dc, plot->left + itemWidth, plot->top + MulDiv(18, dpi, 96), itemWidth,
                         RGB(255, 75, 85), PS_SOLID, L"Падение при высокой температуре", dpi);
    }
}

static void chart_paint(ChartWindow *window, HWND hwnd)
{
    PAINTSTRUCT paint;
    HDC screen;
    HDC dc;
    HBITMAP bitmap;
    HBITMAP oldBitmap;
    RECT client;
    RECT plot;
    INT width;
    INT height;
    UINT dpi = GetDpiForWindow(hwnd);
    HFONT font;
    HFONT oldFont;
    HPEN gridPen;
    HPEN linePen;
    HPEN dropPen;
    HPEN thermalPen;
    HPEN thresholdPen;
    HPEN baselinePen;
    HPEN oldPen;
    const ChartSample *latest = NULL;
    SensorReference references[CHART_MAX_VISIBLE_SENSORS];
    UINT referenceCount = 0;
    double minimum = 0;
    double maximum = 0;
    double timeMinimum = 0;
    double timeMaximum = 60;
    double timeOrigin = 0;
    WCHAR title[160];
    WCHAR value[96];
    UINT index;

    BeginPaint(hwnd, &paint);
    screen = paint.hdc;
    GetClientRect(hwnd, &client);
    width = client.right - client.left;
    height = client.bottom - client.top;
    dc = CreateCompatibleDC(screen);
    bitmap = CreateCompatibleBitmap(screen, width, height);
    oldBitmap = (HBITMAP)SelectObject(dc, bitmap);
    font = CreateFontW(-MulDiv(9, (INT)dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    oldFont = (HFONT)SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);

    HBRUSH background = CreateSolidBrush(RGB(15, 20, 28));
    FillRect(dc, &client, background);
    DeleteObject(background);

    gridPen = CreatePen(PS_SOLID, 1, RGB(48, 58, 70));
    linePen = CreatePen(PS_SOLID, 2, RGB(40, 205, 240));
    dropPen = CreatePen(PS_SOLID, 2, RGB(255, 174, 66));
    thermalPen = CreatePen(PS_SOLID, 2, RGB(255, 75, 85));
    thresholdPen = CreatePen(PS_DOT, 1, RGB(255, 75, 85));
    baselinePen = CreatePen(PS_DOT, 1, RGB(135, 145, 155));

    plot.left = MulDiv(64, dpi, 96);
    plot.right = width - MulDiv(18, dpi, 96);
    if (window->history->count != 0) {
        latest = chart_history_at(window->history, window->history->count - 1);
        timeOrigin = chart_history_at(window->history, 0)->time;
        timeMinimum = 0;
        timeMaximum = latest->time - timeOrigin;
        if (timeMaximum < 60) {
            timeMaximum = 60;
        }
    }
    if (window->temperature) {
        referenceCount = collect_sensor_references(window->history, references);
    }
    plot.top = MulDiv(window->temperature ? 64 : 66, dpi, 96);
    if (window->temperature && referenceCount > 6) {
        plot.top += MulDiv(18, dpi, 96);
    }
    plot.bottom = height - MulDiv(30, dpi, 96);

    if (window->temperature) {
        int minimumTemperature = 1000;
        int maximumTemperature = -1000;
        StringCchCopyW(title, ARRAYSIZE(title), L"Температура SSD");
        StringCchCatW(title, ARRAYSIZE(title),
                      window->history->count != 0 ? L" — все датчики" : L" — датчики появятся после опроса");
        for (index = 0; index < window->history->count; ++index) {
            const ChartSample *sample = chart_history_at(window->history, index);
            UINT sensorIndex;
            for (sensorIndex = 0; sensorIndex < sample->sensorCount; ++sensorIndex) {
                if (sample->sensors[sensorIndex].valid) {
                    int sensorValue = sample->sensors[sensorIndex].value;
                    if (sensorValue < minimumTemperature) {
                        minimumTemperature = sensorValue;
                    }
                    if (sensorValue > maximumTemperature) {
                        maximumTemperature = sensorValue;
                    }
                }
            }
        }
        if (minimumTemperature == 1000) {
            minimumTemperature = 0;
            maximumTemperature = 100;
        }
        minimum = CHART_MAX(0, floor((minimumTemperature - 5) / 10.0) * 10.0);
        maximum = CHART_MAX(minimum + 20, ceil((maximumTemperature + 5) / 10.0) * 10.0);
        maximum = CHART_MAX(maximum, (double)window->history->temperatureThreshold + 5);
        if (latest != NULL && latest->temperatureValid) {
            StringCchPrintfW(value, ARRAYSIZE(value), L"Максимум: %d °C", latest->temperature);
        } else {
            StringCchCopyW(value, ARRAYSIZE(value), L"Нет данных");
        }
    } else {
        StringCchCopyW(title, ARRAYSIZE(title), L"Скорость чтения");
        maximum = window->history->baseline;
        for (index = 0; index < window->history->count; ++index) {
            maximum = CHART_MAX(maximum, chart_history_at(window->history, index)->speed);
        }
        maximum = CHART_MAX(maximum * 1.10, 1024.0 * 1024.0);
        StringCchCatW(title, ARRAYSIZE(title),
                      maximum >= 1024.0 * 1024.0 * 1024.0 ? L", ГиБ/с" : L", МиБ/с");
        if (latest != NULL) {
            format_speed(latest->speed, value, ARRAYSIZE(value));
        } else {
            StringCchCopyW(value, ARRAYSIZE(value), L"—");
        }
    }

    if (latest != NULL && latest->thermalDrop) {
        StringCchCatW(title, ARRAYSIZE(title), L" — ПАДЕНИЕ ПРИ ВЫСОКОЙ ТЕМПЕРАТУРЕ");
    }
    SetTextColor(dc, latest != NULL && latest->thermalDrop ? RGB(255, 75, 85) : RGB(225, 232, 240));
    RECT titleRect = {MulDiv(12, dpi, 96), MulDiv(8, dpi, 96), plot.right - MulDiv(170, dpi, 96),
                      MulDiv(28, dpi, 96)};
    DrawTextW(dc, title, -1, &titleRect, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT valueRect = {plot.right - MulDiv(175, dpi, 96), MulDiv(8, dpi, 96), plot.right,
                      MulDiv(28, dpi, 96)};
    DrawTextW(dc, value, -1, &valueRect, DT_RIGHT | DT_SINGLELINE);
    draw_legends(window, dc, &plot, references, referenceCount, dpi);

    oldPen = (HPEN)SelectObject(dc, gridPen);
    SetTextColor(dc, RGB(155, 168, 180));
    for (index = 0; index <= 5; ++index) {
        INT y = plot.top + (plot.bottom - plot.top) * (INT)index / 5;
        WCHAR label[64];
        double axisValue = maximum - (maximum - minimum) * index / 5.0;
        MoveToEx(dc, plot.left, y, NULL);
        LineTo(dc, plot.right, y);
        if (window->temperature) {
            StringCchPrintfW(label, ARRAYSIZE(label), L"%.0f °C", axisValue);
        } else if (maximum >= 1024.0 * 1024.0 * 1024.0) {
            StringCchPrintfW(label, ARRAYSIZE(label), L"%.2f", axisValue / (1024.0 * 1024.0 * 1024.0));
        } else {
            StringCchPrintfW(label, ARRAYSIZE(label), L"%.2f", axisValue / (1024.0 * 1024.0));
        }
        RECT labelRect = {0, y - MulDiv(8, dpi, 96), plot.left - MulDiv(7, dpi, 96),
                          y + MulDiv(9, dpi, 96)};
        DrawTextW(dc, label, -1, &labelRect, DT_RIGHT | DT_SINGLELINE);
    }
    for (index = 0; index <= 5; ++index) {
        INT x = plot.left + (plot.right - plot.left) * (INT)index / 5;
        WCHAR label[64];
        MoveToEx(dc, x, plot.top, NULL);
        LineTo(dc, x, plot.bottom);
        format_time(timeMinimum + (timeMaximum - timeMinimum) * index / 5.0, label, ARRAYSIZE(label));
        RECT labelRect = {x - MulDiv(35, dpi, 96), plot.bottom + MulDiv(6, dpi, 96),
                          x + MulDiv(35, dpi, 96), height};
        DrawTextW(dc, label, -1, &labelRect, DT_CENTER | DT_SINGLELINE);
    }

    if (!window->temperature && window->history->baseline > 0 &&
        window->history->baseline <= maximum) {
        INT y = plot.bottom - (INT)((window->history->baseline - minimum) /
                                   (maximum - minimum) * (plot.bottom - plot.top));
        SelectObject(dc, baselinePen);
        MoveToEx(dc, plot.left, y, NULL);
        LineTo(dc, plot.right, y);
    }
    if (window->temperature && window->history->temperatureThreshold >= minimum &&
        window->history->temperatureThreshold <= maximum) {
        INT y = plot.bottom - (INT)((window->history->temperatureThreshold - minimum) /
                                   (maximum - minimum) * (plot.bottom - plot.top));
        SelectObject(dc, thresholdPen);
        MoveToEx(dc, plot.left, y, NULL);
        LineTo(dc, plot.right, y);
    }

    if (window->history->count == 0) {
        SetTextColor(dc, RGB(155, 168, 180));
        DrawTextW(dc, window->temperature ? L"Опрос температурных датчиков…" : L"Данные появятся после запуска теста",
                  -1, &plot, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (window->temperature) {
        UINT referenceIndex;
        for (referenceIndex = 0; referenceIndex < referenceCount; ++referenceIndex) {
            HPEN sensorPen = CreatePen(PS_SOLID, 2, g_sensorColors[referenceIndex % ARRAYSIZE(g_sensorColors)]);
            INT previousX = 0;
            INT previousY = 0;
            BOOL havePrevious = FALSE;
            SelectObject(dc, sensorPen);
            for (index = 0; index < window->history->count; ++index) {
                const ChartSample *sample = chart_history_at(window->history, index);
                const TemperatureSensor *sensor;
                INT x;
                INT y;
                if (references[referenceIndex].sensorIndex >= sample->sensorCount) {
                    havePrevious = FALSE;
                    continue;
                }
                sensor = &sample->sensors[references[referenceIndex].sensorIndex];
                if (!sensor->valid) {
                    havePrevious = FALSE;
                    continue;
                }
                x = plot.left + (INT)((sample->time - timeOrigin) / (timeMaximum - timeMinimum) *
                                      (plot.right - plot.left));
                y = plot.bottom - (INT)((sensor->value - minimum) / (maximum - minimum) *
                                        (plot.bottom - plot.top));
                if (havePrevious) {
                    MoveToEx(dc, previousX, previousY, NULL);
                    LineTo(dc, x, y);
                }
                previousX = x;
                previousY = y;
                havePrevious = TRUE;
            }
            DeleteObject(sensorPen);
        }
    } else {
        INT previousX = 0;
        INT previousY = 0;
        BOOL havePrevious = FALSE;
        for (index = 0; index < window->history->count; ++index) {
            const ChartSample *sample = chart_history_at(window->history, index);
            INT x = plot.left + (INT)((sample->time - timeOrigin) / (timeMaximum - timeMinimum) *
                                      (plot.right - plot.left));
            INT y = plot.bottom - (INT)((sample->speed - minimum) / (maximum - minimum) *
                                        (plot.bottom - plot.top));
            if (havePrevious) {
                HPEN segmentPen = linePen;
                if (sample->thermalDrop) {
                    segmentPen = thermalPen;
                } else if (sample->speedDrop) {
                    segmentPen = dropPen;
                }
                SelectObject(dc, segmentPen);
                MoveToEx(dc, previousX, previousY, NULL);
                LineTo(dc, x, y);
            }
            previousX = x;
            previousY = y;
            havePrevious = TRUE;
        }
    }

    SelectObject(dc, gridPen);
    SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    Rectangle(dc, plot.left, plot.top, plot.right, plot.bottom);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldFont);
    BitBlt(screen, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteObject(font);
    DeleteObject(gridPen);
    DeleteObject(linePen);
    DeleteObject(dropPen);
    DeleteObject(thermalPen);
    DeleteObject(thresholdPen);
    DeleteObject(baselinePen);
    DeleteDC(dc);
    EndPaint(hwnd, &paint);
}

static LRESULT CALLBACK chart_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    ChartWindow *window = (ChartWindow *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (message) {
    case WM_CREATE: {
        const ChartCreate *create = (const ChartCreate *)((CREATESTRUCTW *)lParam)->lpCreateParams;
        window = (ChartWindow *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*window));
        if (window == NULL) {
            return -1;
        }
        window->history = create->history;
        window->temperature = create->temperature;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)window);
        return 0;
    }
    case WM_PAINT:
        chart_paint(window, hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        HeapFree(GetProcessHeap(), 0, window);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

BOOL chart_register_class(HINSTANCE instance)
{
    WNDCLASSEXW windowClass = {sizeof(windowClass)};
    windowClass.style = CS_HREDRAW | CS_VREDRAW;
    windowClass.lpfnWndProc = chart_proc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursor(NULL, IDC_ARROW);
    windowClass.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    windowClass.lpszClassName = CHART_CLASS_NAME;
    return RegisterClassExW(&windowClass) != 0;
}

HWND chart_create(HINSTANCE instance, HWND parent, ChartHistory *history, BOOL temperature)
{
    ChartCreate create;
    create.history = history;
    create.temperature = temperature;
    return CreateWindowExW(0, CHART_CLASS_NAME, NULL, WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, NULL,
                           instance, &create);
}
