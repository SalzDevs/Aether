#include "config.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yaml.h>

#define INITIAL_SENSOR_CAPACITY 8

// Intermediate representation of one metric entry in the YAML file
typedef struct {
  char name[METRIC_NAME_MAX];
  char unit[METRIC_UNIT_MAX];
  float value;
  char source[SOURCE_ID_MAX];
  char path[SOURCE_PATH_MAX];
} MetricSpec;

// Intermediate representation of one sensor entry in the YAML file
typedef struct {
  int id;
  bool hasId;
  char name[SENSOR_NAME_MAX];
  MetricSpec metrics[MAX_METRICS];
  size_t metricCount;
} SensorSpec;

static bool expectEvent(yaml_parser_t* parser, yaml_event_type_t type) {
  yaml_event_t event;
  if (!yaml_parser_parse(parser, &event)) return false;
  bool ok = event.type == type;
  yaml_event_delete(&event);
  return ok;
}

static bool readScalarInto(yaml_parser_t* parser, char* out, size_t outSize);
static bool readBool(yaml_parser_t* parser, bool* out) {
  char buf[64];
  if (!readScalarInto(parser, buf, sizeof(buf))) return false;
  if (strcmp(buf, "true") == 0 || strcmp(buf, "1") == 0)       *out = true;
  else if (strcmp(buf, "false") == 0 || strcmp(buf, "0") == 0) *out = false;
  else return false;   // not a recognized boolean -> caller treats as parse error
  return true;
}

// Reads the current scalar value into out (truncating safely).
static bool readScalarInto(yaml_parser_t* parser, char* out, size_t outSize) {
  yaml_event_t event;
  if (!yaml_parser_parse(parser, &event)) return false;
  bool ok = event.type == YAML_SCALAR_EVENT;
  if (ok) snprintf(out, outSize, "%s", (const char*)event.data.scalar.value);
  yaml_event_delete(&event);
  return ok;
}

static bool readFloat(yaml_parser_t* parser, float* out) {
  char buf[64];
  if (!readScalarInto(parser, buf, sizeof(buf))) return false;
  *out = strtof(buf, NULL);
  return true;
}

static bool readInt(yaml_parser_t* parser, int* out) {
  char buf[64];
  if (!readScalarInto(parser, buf, sizeof(buf))) return false;
  *out = (int)strtol(buf, NULL, 10);
  return true;
}

// Consumes and discards one complete node: either a scalar or a whole
// mapping/sequence block. Used to tolerate unknown keys.
static bool skipNode(yaml_parser_t* parser) {
  yaml_event_t event;
  if (!yaml_parser_parse(parser, &event)) return false;

  if (event.type == YAML_SCALAR_EVENT) {
    yaml_event_delete(&event);
    return true;
  }

  int depth = 0;
  while (depth > 0 ||
         event.type == YAML_MAPPING_START_EVENT ||
         event.type == YAML_SEQUENCE_START_EVENT) {
    if (event.type == YAML_MAPPING_START_EVENT ||
        event.type == YAML_SEQUENCE_START_EVENT) {
      depth++;
    } else if (event.type == YAML_MAPPING_END_EVENT ||
               event.type == YAML_SEQUENCE_END_EVENT) {
      depth--;
    } else if (event.type != YAML_SCALAR_EVENT) {
      yaml_event_delete(&event);
      return false;
    }
    yaml_event_delete(&event);
    if (depth == 0) return true;
    if (!yaml_parser_parse(parser, &event)) return false;
  }

  yaml_event_delete(&event);
  return false;
}

// Parses the body of one metric mapping. The MAPPING_START event must have
// been consumed by the caller.
static bool parseMetricBody(yaml_parser_t* parser, MetricSpec* metric) {
  memset(metric, 0, sizeof(*metric));

  yaml_event_t event;
  while (true) {
    if (!yaml_parser_parse(parser, &event)) return false;

    if (event.type == YAML_MAPPING_END_EVENT) {
      yaml_event_delete(&event);
      return true;
    }
    if (event.type != YAML_SCALAR_EVENT) {
      yaml_event_delete(&event);
      return false;
    }
    char key[32];
    snprintf(key, sizeof(key), "%s", (const char*)event.data.scalar.value);
    yaml_event_delete(&event);

    if (strcmp(key, "name") == 0) {
      if (!readScalarInto(parser, metric->name, sizeof(metric->name))) return false;
    } else if (strcmp(key, "unit") == 0) {
      if (!readScalarInto(parser, metric->unit, sizeof(metric->unit))) return false;
    } else if (strcmp(key, "value") == 0) {
      if (!readFloat(parser, &metric->value)) return false;
    } else if (strcmp(key, "source") == 0) {
      if (!readScalarInto(parser, metric->source, sizeof(metric->source))) return false;
    } else if (strcmp(key, "path") == 0) {
      if (!readScalarInto(parser, metric->path, sizeof(metric->path))) return false;
    } else {
      if (!skipNode(parser)) return false;
    }
  }
}

// Parses the body of one sensor mapping. The MAPPING_START event must have
// been consumed by the caller.
static bool parseSensorBody(yaml_parser_t* parser, SensorSpec* spec) {
  memset(spec, 0, sizeof(*spec));
  spec->hasId = false;

  yaml_event_t event;
  while (true) {
    if (!yaml_parser_parse(parser, &event)) return false;

    if (event.type == YAML_MAPPING_END_EVENT) {
      yaml_event_delete(&event);
      return true;
    }
    if (event.type != YAML_SCALAR_EVENT) {
      yaml_event_delete(&event);
      return false;
    }
    char key[32];
    snprintf(key, sizeof(key), "%s", (const char*)event.data.scalar.value);
    yaml_event_delete(&event);

    if (strcmp(key, "id") == 0) {
      int id;
      if (!readInt(parser, &id)) return false;
      spec->id = id;
      spec->hasId = true;
    } else if (strcmp(key, "name") == 0) {
      if (!readScalarInto(parser, spec->name, sizeof(spec->name))) return false;
    } else if (strcmp(key, "metrics") == 0) {
      if (!expectEvent(parser, YAML_SEQUENCE_START_EVENT)) return false;

      while (true) {
        if (!yaml_parser_parse(parser, &event)) return false;
        if (event.type == YAML_SEQUENCE_END_EVENT) {
          yaml_event_delete(&event);
          break;
        }
        if (event.type != YAML_MAPPING_START_EVENT) {
          yaml_event_delete(&event);
          return false;
        }
        yaml_event_delete(&event);

        MetricSpec metric;
        if (!parseMetricBody(parser, &metric)) return false;
        if (spec->metricCount < MAX_METRICS) {
          spec->metrics[spec->metricCount++] = metric;
        }
        // metrics beyond MAX_METRICS are parsed and dropped
      }
    } else {
      if (!skipNode(parser)) return false;
    }
  }
}

static char g_error[512];

const char* ConfigError(void) {
  return g_error;
}

static void setError(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vsnprintf(g_error, sizeof(g_error), fmt, args);
  va_end(args);
}

// One metric's binding to a source, resolved by LoadRegistry.
typedef struct {
  int sensorId;
  char metric[METRIC_NAME_MAX];
  char source[SOURCE_ID_MAX];
  char path[SOURCE_PATH_MAX];
} Binding;

static sensorData* fileToSensorsEx(const char* fileName, size_t* count,
                                   const HttpSource* sources, size_t sourceCount,
                                   bool strict) {
  g_error[0] = '\0';

  FILE* fptr = fopen(fileName, "r");
  if (fptr == NULL) {
    setError("cannot open %s", fileName);
    return NULL;
  }

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser)) {
    fclose(fptr);
    return NULL;
  }
  yaml_parser_set_input_file(&parser, fptr);

  size_t capacity = INITIAL_SENSOR_CAPACITY;
  sensorData* sensors = malloc(capacity * sizeof(sensorData));
  size_t bindingCapacity = INITIAL_SENSOR_CAPACITY * 2;
  Binding* bindings = malloc(bindingCapacity * sizeof(Binding));
  size_t bindingCount = 0;
  *count = 0;
  bool ok = false;

  if (sensors == NULL || bindings == NULL) {
    free(sensors);
    free(bindings);
    setError("out of memory");
    return NULL;
  }

  do {
    if (!expectEvent(&parser, YAML_STREAM_START_EVENT)) break;
    if (!expectEvent(&parser, YAML_DOCUMENT_START_EVENT)) break;
    // root mapping: { sensors: [ ... ] }
    if (!expectEvent(&parser, YAML_MAPPING_START_EVENT)) break;

    // root mapping: tolerate unknown keys, act on "sensors"
    bool foundSensors = false;
    bool rootOk = true;
    while (true) {
      yaml_event_t event;
      if (!yaml_parser_parse(&parser, &event)) { rootOk = false; break; }
      if (event.type == YAML_MAPPING_END_EVENT) {
        yaml_event_delete(&event);
        break;
      }
      if (event.type != YAML_SCALAR_EVENT) {
        yaml_event_delete(&event);
        rootOk = false;
        break;
      }
      char rootKey[32];
      snprintf(rootKey, sizeof(rootKey), "%s",
               (const char*)event.data.scalar.value);
      yaml_event_delete(&event);

      if (strcmp(rootKey, "sensors") == 0 && !foundSensors) {
        if (!expectEvent(&parser, YAML_SEQUENCE_START_EVENT)) { rootOk = false; break; }

        bool sequenceOk = true;
        while (true) {
          yaml_event_t entry;
          if (!yaml_parser_parse(&parser, &entry)) { sequenceOk = false; break; }

          if (entry.type == YAML_SEQUENCE_END_EVENT) {
            yaml_event_delete(&entry);
            break;
          }
          if (entry.type != YAML_MAPPING_START_EVENT) {
            yaml_event_delete(&entry);
            sequenceOk = false;
            break;
          }
          yaml_event_delete(&entry);

          if (*count == capacity) {
            // grow dynamically: the registry has no hard sensor limit
            capacity *= 2;
            sensorData* grown = realloc(sensors, capacity * sizeof(sensorData));
            if (grown == NULL) { sequenceOk = false; break; }
            sensors = grown;
          }

          SensorSpec spec;
          if (!parseSensorBody(&parser, &spec)) {
            sequenceOk = false;
            break;
          }
          if (!spec.hasId) continue; // a sensor without an id is not usable

          sensorData* s = &sensors[*count];
          initSensorData(s);
          s->id = spec.id;
          snprintf(s->name, sizeof(s->name), "%s", spec.name);

          for (size_t i = 0; i < spec.metricCount; i++) {
            addMetric(s, spec.metrics[i].name, spec.metrics[i].unit,
                      spec.metrics[i].value);
            if (spec.metrics[i].source[0] == '\0') continue;
            if (spec.metrics[i].path[0] == '\0') {
              setError("metric '%s' names source '%s' but has no path",
                       spec.metrics[i].name, spec.metrics[i].source);
              sequenceOk = false;
              break;
            }
            if (bindingCount == bindingCapacity) {
              bindingCapacity *= 2;
              Binding* grown = realloc(bindings, bindingCapacity * sizeof(Binding));
              if (grown == NULL) { sequenceOk = false; break; }
              bindings = grown;
            }
            Binding* b = &bindings[bindingCount++];
            b->sensorId = spec.id;
            snprintf(b->metric, sizeof(b->metric), "%s", spec.metrics[i].name);
            snprintf(b->source, sizeof(b->source), "%s", spec.metrics[i].source);
            snprintf(b->path, sizeof(b->path), "%s", spec.metrics[i].path);
          }
          if (!sequenceOk) break;
          (*count)++;
        }

        if (!sequenceOk) { rootOk = false; break; }
        foundSensors = true;
      } else {
        if (!skipNode(&parser)) { rootOk = false; break; }
      }
    }

    if (!rootOk || !foundSensors) break;
    if (!expectEvent(&parser, YAML_DOCUMENT_END_EVENT)) break;
    if (!expectEvent(&parser, YAML_STREAM_END_EVENT)) break;

    ok = true;
  } while (false);

  yaml_parser_delete(&parser);
  fclose(fptr);

  if (!ok || *count == 0) {
    free(sensors);
    free(bindings);
    if (g_error[0] == '\0') {
      setError(!ok ? "invalid yaml" : "no usable sensors");
    }
    return NULL;
  }

  if (strict) {
    // Resolve every binding against the loaded sources. Unknown sources
    // are a loud error: silent misconfiguration would show stale seeds
    // as if they were live.
    for (size_t i = 0; i < bindingCount; i++) {
      const Binding* b = &bindings[i];
      bool known = false;
      for (size_t k = 0; k < sourceCount; k++) {
        if (strcmp(sources[k].id, b->source) == 0) { known = true; break; }
      }
      if (!known) {
        setError("metric '%s' references unknown source '%s'",
                 b->metric, b->source);
        free(sensors);
        free(bindings);
        return NULL;
      }
      sensorData* s = NULL;
      for (size_t k = 0; k < *count; k++) {
        if (sensors[k].id == b->sensorId) { s = &sensors[k]; break; }
      }
      if (s != NULL) {
        Metric* m = findMetric(s, b->metric);
        if (m != NULL) bindMetric(m, b->source, b->path);
      }
    }
  }

  free(bindings);
  return sensors;
}

bool LoadSensorConfig(const char *fileName, size_t *count, sensorData **out) {
  sensorData *dt = fileToSensorsEx(fileName, count, NULL, 0, false);
  if (dt == NULL) return false;
  *out = dt;
  return true;
}

bool LoadSettings(const char* fileName, Settings* out) {
  // start from defaults so missing keys fall back gracefully
  *out = (Settings){ .theme = 0, .showSparklines = true,
                     .animateValues = true, .showIndicators = true };

  FILE* fptr = fopen(fileName, "r");
  if (fptr == NULL) return false;

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser)) { fclose(fptr); return false; }
  yaml_parser_set_input_file(&parser, fptr);

  bool ok = false;

  do {
    if (!expectEvent(&parser, YAML_STREAM_START_EVENT)) break;
    if (!expectEvent(&parser, YAML_DOCUMENT_START_EVENT)) break;
    if (!expectEvent(&parser, YAML_MAPPING_START_EVENT)) break;

    while (true) {
      yaml_event_t event;
      if (!yaml_parser_parse(&parser, &event)) break;
      if (event.type == YAML_MAPPING_END_EVENT) {
        yaml_event_delete(&event);
        break;
      }
      if (event.type != YAML_SCALAR_EVENT) {
        yaml_event_delete(&event);
        break;
      }
      char key[32];
      snprintf(key, sizeof(key), "%s", (const char*)event.data.scalar.value);
      yaml_event_delete(&event);

      if (strcmp(key, "theme") == 0) {
        if (!readInt(&parser, &out->theme)) break;
      } else if (strcmp(key, "trend_lines") == 0) {
        if (!readBool(&parser, &out->showSparklines)) break;
      } else if (strcmp(key, "animated_values") == 0) {
        if (!readBool(&parser, &out->animateValues)) break;
      } else if (strcmp(key, "change_indicators") == 0) {
        if (!readBool(&parser, &out->showIndicators)) break;
      } else {
        if (!skipNode(&parser)) break;   // tolerate unknown keys
      }
    }

    if (!expectEvent(&parser, YAML_DOCUMENT_END_EVENT)) break;
    if (!expectEvent(&parser, YAML_STREAM_END_EVENT)) break;
    ok = true;
  } while (false);

  yaml_parser_delete(&parser);
  fclose(fptr);

  return ok;
}


bool SaveSettings(const char* fileName, const Settings* s) {
  FILE* f = fopen(fileName, "w");
  if (f == NULL) return false;

  yaml_emitter_t emitter;
  if (!yaml_emitter_initialize(&emitter)) { fclose(f); return false; }
  yaml_emitter_set_output_file(&emitter, f);

  bool ok = true;
  yaml_event_t e;
  char buf[16];

  #define EMIT(ev) do { if (!yaml_emitter_emit(&emitter, &ev)) { ok = false; goto cleanup; } } while (0)

  yaml_stream_start_event_initialize(&e, YAML_UTF8_ENCODING);
  EMIT(e);

  yaml_document_start_event_initialize(&e, NULL, NULL, NULL, 0);
  EMIT(e);

  yaml_mapping_start_event_initialize(&e, NULL, NULL, 1, YAML_BLOCK_MAPPING_STYLE);
  EMIT(e);

  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)"theme", -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);
  snprintf(buf, sizeof(buf), "%d", s->theme);
  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)buf, -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);

  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)"trend_lines", -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);
  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)(s->showSparklines ? "true" : "false"), -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);

  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)"animated_values", -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);
  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)(s->animateValues ? "true" : "false"), -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);

  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)"change_indicators", -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);
  yaml_scalar_event_initialize(&e, NULL, NULL, (yaml_char_t*)(s->showIndicators ? "true" : "false"), -1, 1, 0, YAML_PLAIN_SCALAR_STYLE);
  EMIT(e);

  yaml_mapping_end_event_initialize(&e);
  EMIT(e);

  yaml_document_end_event_initialize(&e, 0);
  EMIT(e);

  yaml_stream_end_event_initialize(&e);
  EMIT(e);

  #undef EMIT

cleanup:
  yaml_emitter_flush(&emitter);
  yaml_emitter_delete(&emitter);
  fclose(f);
  return ok;
}

// ---------------------------------------------------------------------------
// Sources
// ---------------------------------------------------------------------------

static bool readULong(yaml_parser_t* parser, unsigned long* out) {
  char buf[64];
  if (!readScalarInto(parser, buf, sizeof(buf))) return false;
  if (buf[0] == '\0') return false;
  char* end = NULL;
  unsigned long v = strtoul(buf, &end, 10);
  if (end == buf || *end != '\0') return false;
  *out = v;
  return true;
}

// Intermediate representation of one source entry in the YAML file.
typedef struct {
  char id[SOURCE_ID_MAX];
  char name[SOURCE_NAME_MAX];
  char url[SOURCE_URL_MAX];
  unsigned long pollIntervalS;
  bool hasPollInterval;
  unsigned long timeoutS;
  bool hasTimeout;
  char headerNames[MAX_SOURCE_HEADERS][HEADER_NAME_MAX];
  char headerValues[MAX_SOURCE_HEADERS][HEADER_VALUE_MAX];
  size_t headerCount;
  bool tooManyHeaders;
} SourceSpec;

// Parses the body of a `headers:` mapping. MAPPING_START consumed by caller.
static bool parseHeadersBody(yaml_parser_t* parser, SourceSpec* spec) {
  yaml_event_t event;
  while (true) {
    if (!yaml_parser_parse(parser, &event)) return false;
    if (event.type == YAML_MAPPING_END_EVENT) {
      yaml_event_delete(&event);
      return true;
    }
    if (event.type != YAML_SCALAR_EVENT) {
      yaml_event_delete(&event);
      return false;
    }
    char name[HEADER_NAME_MAX];
    snprintf(name, sizeof(name), "%s", (const char*)event.data.scalar.value);
    yaml_event_delete(&event);

    char value[HEADER_VALUE_MAX];
    if (!readScalarInto(parser, value, sizeof(value))) return false;

    if (spec->headerCount < MAX_SOURCE_HEADERS) {
      snprintf(spec->headerNames[spec->headerCount], HEADER_NAME_MAX, "%s", name);
      snprintf(spec->headerValues[spec->headerCount], HEADER_VALUE_MAX, "%s", value);
      spec->headerCount++;
    } else {
      spec->tooManyHeaders = true;
    }
  }
}

// Parses the body of one source mapping. MAPPING_START consumed by caller.
static bool parseSourceBody(yaml_parser_t* parser, SourceSpec* spec) {
  memset(spec, 0, sizeof(*spec));

  yaml_event_t event;
  while (true) {
    if (!yaml_parser_parse(parser, &event)) return false;

    if (event.type == YAML_MAPPING_END_EVENT) {
      yaml_event_delete(&event);
      return true;
    }
    if (event.type != YAML_SCALAR_EVENT) {
      yaml_event_delete(&event);
      return false;
    }
    char key[32];
    snprintf(key, sizeof(key), "%s", (const char*)event.data.scalar.value);
    yaml_event_delete(&event);

    if (strcmp(key, "id") == 0) {
      if (!readScalarInto(parser, spec->id, sizeof(spec->id))) return false;
    } else if (strcmp(key, "name") == 0) {
      if (!readScalarInto(parser, spec->name, sizeof(spec->name))) return false;
    } else if (strcmp(key, "url") == 0) {
      if (!readScalarInto(parser, spec->url, sizeof(spec->url))) return false;
    } else if (strcmp(key, "poll_interval_s") == 0) {
      if (!readULong(parser, &spec->pollIntervalS)) return false;
      spec->hasPollInterval = true;
    } else if (strcmp(key, "timeout_s") == 0) {
      if (!readULong(parser, &spec->timeoutS)) return false;
      spec->hasTimeout = true;
    } else if (strcmp(key, "headers") == 0) {
      if (!expectEvent(parser, YAML_MAPPING_START_EVENT)) return false;
      if (!parseHeadersBody(parser, spec)) return false;
    } else {
      if (!skipNode(parser)) return false;
    }
  }
}

#define INITIAL_SOURCE_CAPACITY 4

bool LoadSources(const char* fileName, size_t* count, HttpSource** out) {
  g_error[0] = '\0';
  *count = 0;
  *out = NULL;

  FILE* fptr = fopen(fileName, "r");
  if (fptr == NULL) {
    setError("cannot open %s", fileName);
    return false;
  }

  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser)) {
    fclose(fptr);
    setError("cannot open %s", fileName);
    return false;
  }
  yaml_parser_set_input_file(&parser, fptr);

  size_t capacity = INITIAL_SOURCE_CAPACITY;
  HttpSource* sources = malloc(capacity * sizeof(HttpSource));
  bool ok = false;

  if (sources == NULL) {
    setError("out of memory");
    yaml_parser_delete(&parser);
    fclose(fptr);
    return false;
  }

  do {
    if (!expectEvent(&parser, YAML_STREAM_START_EVENT)) break;
    if (!expectEvent(&parser, YAML_DOCUMENT_START_EVENT)) break;
    if (!expectEvent(&parser, YAML_MAPPING_START_EVENT)) break;

    bool foundSources = false;
    bool rootOk = true;
    while (true) {
      yaml_event_t event;
      if (!yaml_parser_parse(&parser, &event)) { rootOk = false; break; }
      if (event.type == YAML_MAPPING_END_EVENT) {
        yaml_event_delete(&event);
        break;
      }
      if (event.type != YAML_SCALAR_EVENT) {
        yaml_event_delete(&event);
        rootOk = false;
        break;
      }
      char rootKey[32];
      snprintf(rootKey, sizeof(rootKey), "%s",
               (const char*)event.data.scalar.value);
      yaml_event_delete(&event);

      if (strcmp(rootKey, "sources") == 0 && !foundSources) {
        if (!expectEvent(&parser, YAML_SEQUENCE_START_EVENT)) { rootOk = false; break; }

        bool sequenceOk = true;
        while (true) {
          yaml_event_t entry;
          if (!yaml_parser_parse(&parser, &entry)) { sequenceOk = false; break; }

          if (entry.type == YAML_SEQUENCE_END_EVENT) {
            yaml_event_delete(&entry);
            break;
          }
          if (entry.type != YAML_MAPPING_START_EVENT) {
            yaml_event_delete(&entry);
            sequenceOk = false;
            break;
          }
          yaml_event_delete(&entry);

          if (*count == capacity) {
            capacity *= 2;
            HttpSource* grown = realloc(sources, capacity * sizeof(HttpSource));
            if (grown == NULL) { sequenceOk = false; break; }
            sources = grown;
          }

          SourceSpec spec;
          if (!parseSourceBody(&parser, &spec)) {
            sequenceOk = false;
            break;
          }
          if (spec.tooManyHeaders) {
            setError("source '%s' has too many headers (max %d)",
                     spec.id, MAX_SOURCE_HEADERS);
            sequenceOk = false;
            break;
          }

          HttpSource* s = &sources[*count];
          memset(s, 0, sizeof(*s));
          snprintf(s->id, sizeof(s->id), "%s", spec.id);
          snprintf(s->name, sizeof(s->name), "%s", spec.name);
          snprintf(s->url, sizeof(s->url), "%s", spec.url);
          s->pollIntervalS = spec.hasPollInterval ? (uint32_t)spec.pollIntervalS : 60;
          s->timeoutS = spec.hasTimeout ? (uint32_t)spec.timeoutS : 10;
          for (size_t i = 0; i < spec.headerCount; i++) {
            snprintf(s->headerNames[i], HEADER_NAME_MAX, "%s", spec.headerNames[i]);
            snprintf(s->headerValues[i], HEADER_VALUE_MAX, "%s", spec.headerValues[i]);
          }
          s->headerCount = spec.headerCount;

          char reason[ERROR_MSG_MAX];
          if (!validateHttpSource(s, reason, sizeof(reason))) {
            setError("%s", reason);
            sequenceOk = false;
            break;
          }
          for (size_t i = 0; i < *count; i++) {
            if (strcmp(sources[i].id, s->id) == 0) {
              setError("duplicate source id '%s'", s->id);
              sequenceOk = false;
              break;
            }
          }
          if (!sequenceOk) break;
          (*count)++;
        }

        if (!sequenceOk) { rootOk = false; break; }
        foundSources = true;
      } else {
        if (!skipNode(&parser)) { rootOk = false; break; }
      }
    }

    if (!rootOk || !foundSources) break;
    if (!expectEvent(&parser, YAML_DOCUMENT_END_EVENT)) break;
    if (!expectEvent(&parser, YAML_STREAM_END_EVENT)) break;

    ok = true;
  } while (false);

  yaml_parser_delete(&parser);
  fclose(fptr);

  if (!ok) {
    free(sources);
    if (g_error[0] == '\0') setError("invalid yaml");
    return false;
  }

  *out = sources;
  return true;
}

bool LoadRegistry(const char* sensorsFile, const char* sourcesFile,
                  size_t* sensorCount, sensorData** sensors,
                  size_t* sourceCount, HttpSource** sources) {
  g_error[0] = '\0';
  *sensorCount = 0;
  *sensors = NULL;
  *sourceCount = 0;
  *sources = NULL;

  // A missing sources file means seed-only mode, not failure.
  FILE* probe = fopen(sourcesFile, "r");
  if (probe != NULL) {
    fclose(probe);
    if (!LoadSources(sourcesFile, sourceCount, sources)) return false;
  }

  sensorData* s = fileToSensorsEx(sensorsFile, sensorCount,
                                  *sources, *sourceCount, true);
  if (s == NULL) {
    free(*sources);
    *sources = NULL;
    *sourceCount = 0;
    return false;
  }
  *sensors = s;
  return true;
}
