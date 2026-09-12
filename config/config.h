#ifndef CONFIG_H
#define CONFIG_H

#include <stddef.h>
#include <stdbool.h>
#include "../sensor/sensor.h"
#include "../source/source.h"

#define AETHER_SETTINGS_FILE "config/settings.yaml"
#define AETHER_SOURCES_FILE "config/sources.yaml"

typedef enum {
  CONFIG_OK,
  CONFIG_ERROR
} configStatus;

typedef struct {
  int theme;
  
  bool showSparklines;
  
  bool animateValues;

  bool showIndicators;
} Settings;

bool LoadSensorConfig(const char* fileName, size_t* count, sensorData **dt);

bool LoadSettings(const char* fileName, Settings* s);

bool SaveSettings(const char* fileName, const Settings* s);

// Loads data sources (see config/sources.yaml). Every source is validated
// and duplicate ids are rejected.
bool LoadSources(const char* fileName, size_t* count, HttpSource** out);

// Loads sensors and sources, resolving each metric's source binding.
// A metric naming an unknown source, or naming a source without a path,
// is a loud error. A missing sources file means seed-only mode; a
// malformed one is fatal. Metrics without a `source` stay unbound
// (SRC_OFFLINE) and keep their configured `value` as initial display.
bool LoadRegistry(const char* sensorsFile, const char* sourcesFile,
                  size_t* sensorCount, sensorData** sensors,
                  size_t* sourceCount, HttpSource** sources);

// Human-readable reason for the most recent config failure.
const char* ConfigError(void);

#endif
