#ifndef SENSOR_H
#define SENSOR_H

#include <stdbool.h>
#include <stddef.h>
#include "../source/source.h"

#define SENSOR_NAME_MAX 32
#define METRIC_NAME_MAX 32
#define METRIC_UNIT_MAX 16
#define MAX_METRICS 8

// A minimal sensor identity
typedef struct {
  int id;
} sensor;

// A single named measurement of a sensor, e.g. ("temperature", "C", 22.5).
// The value only changes through applyReading; nothing here fabricates data.
typedef struct {
  char name[METRIC_NAME_MAX];
  char unit[METRIC_UNIT_MAX];
  float value;
  // Source feeding this metric; empty until bound from config.
  char source[SOURCE_ID_MAX];
  // Query locating the value inside the source payload.
  char path[SOURCE_PATH_MAX];
  // Liveness of this binding.
  SourceStatus status;
  // Unix seconds of the last good reading, 0 when none arrived yet.
  uint64_t lastOk;
  // Reason for the last failure, "" when none (cleared on success).
  char lastError[ERROR_MSG_MAX];
} Metric;

// A sensor is an identity plus an open-ended list of metrics.
// Nothing outside the data sources knows which metrics exist.
typedef struct {
  int id;
  char name[SENSOR_NAME_MAX];
  Metric metrics[MAX_METRICS];
  size_t metricCount;
} sensorData;

void initSensor(sensor* s, int id);

void initSensorData(sensorData* d);

// Adds a metric with the given name, unit and value. The metric starts
// unbound (SRC_OFFLINE); config loading binds it to a source later.
// Returns false if the sensor is full or the name is missing/empty.
bool addMetric(sensorData* d, const char* name, const char* unit, float value);

// Returns the metric with the given name, or NULL if not present.
Metric* findMetric(sensorData* d, const char* name);

// Binds a metric to a data source and query. Until bound, metrics stay
// SRC_OFFLINE.
void bindMetric(Metric* m, const char* source, const char* path);

// Applies a validated reading to the metric with a matching name.
// Non-finite values are rejected and recorded as errors; the last good
// value is always kept. On success the metric goes SRC_ONLINE and the
// error state is cleared. Returns false when no metric matches.
bool applyReading(sensorData* d, const Reading* r);

// Records a poll failure on one metric without touching its value.
void recordMetricError(Metric* m, const char* reason);

// Ages an SRC_ONLINE metric into SRC_STALE when its last good reading is
// older than staleAfterS. SRC_ERROR and SRC_OFFLINE are left alone: they
// clear only on the next successful reading.
void refreshMetricStatus(Metric* m, uint64_t now, uint64_t staleAfterS);

void printSensorData(sensorData d);

int sensorDataToString(sensorData d, char* buf, size_t bufSize);

#endif
