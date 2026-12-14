#pragma once

#include <windows.h>
#include "temperature.h"

#define CHART_HISTORY_LIMIT 3600

typedef struct {
    double time;
    double speed;
    int temperature;
    BOOL temperatureValid;
    BOOL speedDrop;
    BOOL thermalDrop;
    TemperatureSensor sensors[TEMPERATURE_MAX_SERIES];
    UINT sensorCount;
} ChartSample;

typedef struct {
    ChartSample samples[CHART_HISTORY_LIMIT];
    UINT start;
    UINT count;
    double baseline;
    int temperatureThreshold;
    int dropThreshold;
} ChartHistory;

void chart_history_reset(ChartHistory *history);
void chart_history_add(ChartHistory *history, const ChartSample *sample);
const ChartSample *chart_history_at(const ChartHistory *history, UINT index);
BOOL chart_register_class(HINSTANCE instance);
HWND chart_create(HINSTANCE instance, HWND parent, ChartHistory *history, BOOL temperature);
