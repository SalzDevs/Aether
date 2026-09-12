#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "raylib.h"
#include "sensor/sensor.h"
#include "history/history.h"
#include "source/source.h"
#include "http/http.h"
#include "config/config.h"
#include "ui/dashboard.h"
#include "third_party/civetweb/civetweb.h"

#define HISTORY_CAPACITY 64

// Applies one poll outcome: samples update their metrics (pushing a new
// history entry per touched sensor), failures mark metrics without ever
// fabricating values.
static void applyOutcome(sensorData* sensors, sensorHistory* histories,
                         size_t sensorCount, const PollOutcome* o) {
  for (size_t i = 0; i < sensorCount; i++) {
    bool touched = false;
    for (size_t k = 0; k < o->sampleCount; k++) {
      Metric* m = findMetric(&sensors[i], o->samples[k].name);
      if (m == NULL || strcmp(m->source, o->source) != 0) continue;
      Reading r;
      snprintf(r.source, sizeof(r.source), "%s", o->source);
      snprintf(r.metric, sizeof(r.metric), "%s", o->samples[k].name);
      r.value = o->samples[k].value;
      r.fetchedAt = o->fetchedAt;
      if (applyReading(&sensors[i], &r)) touched = true;
    }
    for (size_t k = 0; k < o->failureCount; k++) {
      if (!o->failures[k].hasMetric) {
        // source-wide failure: every metric bound to this source
        for (size_t m = 0; m < sensors[i].metricCount; m++) {
          if (strcmp(sensors[i].metrics[m].source, o->source) == 0) {
            recordMetricError(&sensors[i].metrics[m], o->failures[k].reason);
          }
        }
      } else if (findMetric(&sensors[i], o->failures[k].metric) != NULL) {
        Metric* m = findMetric(&sensors[i], o->failures[k].metric);
        if (strcmp(m->source, o->source) == 0) {
          recordMetricError(m, o->failures[k].reason);
        }
      }
    }
    if (touched) pushSensorReading(&histories[i], sensors[i]);
  }
}

int main(void) {
  const int initialWidth = 800;
  const int initialHeight = 450;

  SetConfigFlags(FLAG_WINDOW_RESIZABLE);
  InitWindow(initialWidth, initialHeight, "Aether");
  Image icon = LoadImage("logo.png");
  if (icon.data == NULL) {
    const char *dir = GetApplicationDirectory();
    char path[512];
    snprintf(path, sizeof(path), "%s/logo.png", dir);
    icon = LoadImage(path);
  }
  if (icon.data != NULL) {
    SetWindowIcon(icon);
    UnloadImage(icon);
  } else {
    TraceLog(LOG_WARNING, "AETHER: logo.png not found for window icon");
  }
  SetWindowMinSize(480, 320);
  SetTargetFPS(60);

  mg_init_library(MG_FEATURES_DEFAULT | MG_FEATURES_TLS); // civetweb (SSL, sockets)

  // Load the registry and bind metrics to their sources. A missing
  // sources file means seed-only mode; a malformed one is fatal.
  size_t sensorCount = 0;
  sensorData* sensors = NULL;
  size_t sourceCount = 0;
  HttpSource* sources = NULL;
  if (!LoadRegistry("config/sensors.yaml", AETHER_SOURCES_FILE,
                    &sensorCount, &sensors, &sourceCount, &sources)) {
    fprintf(stderr, "AETHER: %s\n", ConfigError());
    return 1;
  }

  InitDashboard(sensors, sensorCount);
  InitSettings(AETHER_SETTINGS_FILE);
  // One reading history per sensor, seeded with the config snapshot
  sensorHistory* histories = malloc(sensorCount * sizeof(sensorHistory));
  for (size_t i = 0; i < sensorCount; i++) {
    initSensorHistory(&histories[i], HISTORY_CAPACITY);
    pushSensorReading(&histories[i], sensors[i]);
  }

  // One poll worker per source with at least one bound metric. Workers
  // push outcomes over a queue; the loop below applies them, so slow or
  // dead endpoints can never freeze rendering.
  OutcomeQueue queue;
  queueInit(&queue);
  for (size_t i = 0; i < sourceCount; i++) {
    MetricBinding* bindings = NULL;
    size_t bindingCount = 0;
    for (size_t s = 0; s < sensorCount; s++) {
      for (size_t m = 0; m < sensors[s].metricCount; m++) {
        const Metric* metric = &sensors[s].metrics[m];
        if (metric->source[0] == '\0' || metric->path[0] == '\0') continue;
        if (strcmp(metric->source, sources[i].id) != 0) continue;
        MetricBinding* grown =
            realloc(bindings, (bindingCount + 1) * sizeof(MetricBinding));
        if (grown == NULL) {
          fprintf(stderr, "AETHER: out of memory\n");
          free(bindings);
          return 1;
        }
        bindings = grown;
        snprintf(bindings[bindingCount].name,
                 sizeof(bindings[bindingCount].name), "%s", metric->name);
        snprintf(bindings[bindingCount].path,
                 sizeof(bindings[bindingCount].path), "%s", metric->path);
        bindingCount++;
      }
    }
    if (bindingCount == 0) {
      fprintf(stderr, "AETHER: source '%s' has no bound metrics, not polling\n",
              sources[i].id);
      continue;
    }
    if (!spawnPoller(&sources[i], bindings, bindingCount, &queue)) {
      fprintf(stderr, "AETHER: cannot poll source '%s'\n", sources[i].id);
    }
    free(bindings);
  }

  while (!WindowShouldClose()) {
    // Drain every outcome produced since the last frame.
    PollOutcome o;
    while (queueTryPop(&queue, &o)) {
      applyOutcome(sensors, histories, sensorCount, &o);
      freePollOutcome(&o);
    }
    // Age online metrics into stale when their source goes quiet.
    uint64_t now = unixSecs();
    for (size_t i = 0; i < sensorCount; i++) {
      for (size_t m = 0; m < sensors[i].metricCount; m++) {
        refreshMetricStatus(&sensors[i].metrics[m], now, DEFAULT_STALE_AFTER_S);
      }
    }

    DrawDashboard(sensors, sensorCount, histories,
                  GetScreenWidth(), GetScreenHeight());
  }

  for (size_t i = 0; i < sensorCount; i++) {
    destroySensorHistory(&histories[i]);
  }
  free(histories);
  free(sensors);
  free(sources);
  queueDestroy(&queue);
  UnloadDashboard();
  CloseWindow();
  return 0;
}
