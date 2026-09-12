#include "sensor.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void initSensor(sensor* s, int id) {
  s->id = id;
}

void initSensorData(sensorData* d) {
  memset(d, 0, sizeof(*d));
}

bool addMetric(sensorData* d, const char* name, const char* unit, float value) {
  if (d == NULL || name == NULL || name[0] == '\0') return false;
  if (d->metricCount >= MAX_METRICS) return false;

  Metric* m = &d->metrics[d->metricCount];
  snprintf(m->name, sizeof(m->name), "%s", name);
  snprintf(m->unit, sizeof(m->unit), "%s", unit != NULL ? unit : "");
  m->value = value;
  m->source[0] = '\0';
  m->path[0] = '\0';
  m->status = SRC_OFFLINE;
  m->lastOk = 0;
  m->lastError[0] = '\0';
  d->metricCount++;
  return true;
}

Metric* findMetric(sensorData* d, const char* name) {
  if (d == NULL || name == NULL) return NULL;
  for (size_t i = 0; i < d->metricCount; i++) {
    if (strcmp(d->metrics[i].name, name) == 0) return &d->metrics[i];
  }
  return NULL;
}

void bindMetric(Metric* m, const char* source, const char* path) {
  if (m == NULL) return;
  snprintf(m->source, sizeof(m->source), "%s", source != NULL ? source : "");
  snprintf(m->path, sizeof(m->path), "%s", path != NULL ? path : "");
}

static bool applyMetricReading(Metric* m, const Reading* r) {
  if (strcmp(r->metric, m->name) != 0) return false;
  if (!isfinite(r->value)) {
    recordMetricError(m, "non-finite value");
    return false;
  }
  m->value = r->value;
  m->lastOk = r->fetchedAt;
  m->lastError[0] = '\0';
  m->status = SRC_ONLINE;
  return true;
}

bool applyReading(sensorData* d, const Reading* r) {
  if (d == NULL || r == NULL) return false;
  Metric* m = findMetric(d, r->metric);
  if (m == NULL) return false;
  return applyMetricReading(m, r);
}

void recordMetricError(Metric* m, const char* reason) {
  if (m == NULL) return;
  snprintf(m->lastError, sizeof(m->lastError), "%s",
           reason != NULL ? reason : "unknown error");
  m->status = SRC_ERROR;
}

void refreshMetricStatus(Metric* m, uint64_t now, uint64_t staleAfterS) {
  if (m == NULL || m->status != SRC_ONLINE) return;
  uint64_t age = now >= m->lastOk ? now - m->lastOk : 0;
  if (m->lastOk == 0 || age > staleAfterS) m->status = SRC_STALE;
}

void printSensorData(sensorData d) {
  printf("Sensor Id:%d Name:%s\n", d.id, d.name);
  for (size_t i = 0; i < d.metricCount; i++) {
    Metric* m = &d.metrics[i];
    printf("  %s (%s): %g\n", m->name, m->unit, m->value);
  }
}

int sensorDataToString(sensorData d, char* buf, size_t bufSize) {
  if (buf == NULL || bufSize == 0) return 0;

  size_t used = (size_t)snprintf(buf, bufSize, "Sensor %d |", d.id);

  for (size_t i = 0; i < d.metricCount && used < bufSize - 1; i++) {
    Metric* m = &d.metrics[i];
    used += (size_t)snprintf(buf + used, bufSize - used, " %s(%s):%g",
                             m->name, m->unit, m->value);
  }

  return (int)used;
}
