#include "../config/config.h"
#include "../sensor/sensor.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Returns a metric's value, failing the test if the metric is missing.
static float value_of(sensorData* s, const char* name) {
  Metric* m = findMetric(s, name);
  assert(m != NULL);
  return m->value;
}

static void test_file_to_sensors(void) {
  size_t count = 0;
  sensorData* sensors = NULL;
  bool ok = LoadSensorConfig("config/sensors.yaml", &count, &sensors);
  assert(ok);

  assert(sensors != NULL);
  assert(count == 5);

  assert(sensors[0].id == 1);
  assert(strcmp(sensors[0].name, "temperature_sensor") == 0);
  assert(value_of(&sensors[0], "temperature") == 22.5f);
  assert(value_of(&sensors[0], "humidity") == 45.0f);

  // Metrics carry units
  Metric* humidity = findMetric(&sensors[0], "humidity");
  assert(strcmp(humidity->unit, "%") == 0);

  Metric* pressure = findMetric(&sensors[1], "pressure");
  assert(pressure != NULL);
  assert(pressure->value == 1013.25f);
  assert(strcmp(pressure->unit, "hPa") == 0);

  assert(sensors[2].id == 3);
  assert(value_of(&sensors[2], "voltage") == 12.0f);
  assert(value_of(&sensors[2], "current") == 3.5f);

  assert(sensors[4].id == 5);
  assert(value_of(&sensors[4], "acceleration") == 9.81f);
  assert(value_of(&sensors[4], "frequency") == 50.0f);

  free(sensors);
}

static void test_many_sensors_grow_registry(void) {
  // The old parser silently dropped sensors past a hard cap (32).
  // Generate 40 and make sure every one of them is loaded.
  const char* path = "/tmp/aether_test_many.yaml";
  FILE* f = fopen(path, "w");
  assert(f != NULL);
  fprintf(f, "sensors:\n");
  for (int i = 1; i <= 40; i++) {
    fprintf(f,
        "  - id: %d\n"
        "    name: sensor_%d\n"
        "    metrics:\n"
        "      - name: value\n"
        "        unit: u\n"
        "        value: %d\n",
        i, i, i * 10);
  }
  fclose(f);

  size_t count = 0;
  sensorData* sensors = NULL;
  bool ok = LoadSensorConfig(path, &count, &sensors);
  assert(ok);
  assert(count == 40);
  assert(sensors[0].id == 1);
  assert(value_of(&sensors[0], "value") == 10.0f);
  assert(sensors[39].id == 40);
  assert(value_of(&sensors[39], "value") == 400.0f);

  free(sensors);
  remove(path);
}

// Writes a YAML string to a temp file and loads it.
static bool loadYamlString(const char* content, size_t* count, sensorData** out) {
  const char* path = "/tmp/aether_stress.yaml";
  FILE* f = fopen(path, "w");
  assert(f != NULL);
  fputs(content, f);
  fclose(f);
  return LoadSensorConfig(path, count, out);
}

static void test_stress_hundred_sensors(void) {
  char yaml[16384];
  int written = snprintf(yaml, sizeof(yaml), "sensors:\n");
  for (int i = 1; i <= 100; i++) {
    written += snprintf(yaml + written, sizeof(yaml) - (size_t)written,
        "  - id: %d\n"
        "    name: s%d\n"
        "    metrics:\n"
        "      - name: v\n"
        "        unit: u\n"
        "        value: %d\n", i, i, i);
  }
  assert(written > 0 && (size_t)written < sizeof(yaml));

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(loadYamlString(yaml, &count, &sensors));
  assert(count == 100);
  assert(sensors[0].id == 1);
  assert(sensors[99].id == 100);
  free(sensors);
}

static void test_stress_sensors_without_id_are_skipped(void) {
  const char* yaml =
      "sensors:\n"
      "  - name: no_id_here\n"
      "    metrics:\n"
      "      - name: v\n"
      "        unit: u\n"
        "        value: 1\n"
      "  - id: 7\n"
      "    name: valid\n"
      "    metrics:\n"
      "      - name: v\n"
      "        unit: u\n"
      "        value: 2\n";

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(loadYamlString(yaml, &count, &sensors));
  assert(count == 1); // the id-less entry is consumed and dropped
  assert(sensors[0].id == 7);
  free(sensors);
}

static void test_stress_sensor_without_metrics_is_accepted(void) {
  const char* yaml =
      "sensors:\n"
      "  - id: 1\n"
      "    name: bare_sensor\n";

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(loadYamlString(yaml, &count, &sensors));
  assert(count == 1);
  assert(sensors[0].metricCount == 0);
  free(sensors);
}

static void test_stress_long_names_are_truncated_safely(void) {
  const char* yaml =
      "sensors:\n"
      "  - id: 1\n"
      "    name: a_very_long_sensor_name_well_past_the_limit_for_testing\n"
      "    metrics:\n"
      "      - name: v\n"
      "        unit: u\n"
      "        value: 1\n";

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(loadYamlString(yaml, &count, &sensors));
  assert(count == 1);
  assert(strlen(sensors[0].name) == SENSOR_NAME_MAX - 1); // truncated, not overflowed
  free(sensors);
}

static void test_stress_unknown_keys_are_ignored(void) {
  const char* yaml =
      "version: 2\n"
      "sensors:\n"
      "  - id: 1\n"
      "    name: weird\n"
      "    location: basement\n"
      "    tags: [a, b]\n"
      "    metrics:\n"
      "      - name: v\n"
      "        unit: u\n"
      "        value: 1\n"
      "        calibration: 0.98\n";

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(loadYamlString(yaml, &count, &sensors));
  assert(count == 1);
  assert(value_of(&sensors[0], "v") == 1.0f);
  assert(findMetric(&sensors[0], "calibration") == NULL);
  free(sensors);
}

static void test_stress_malformed_yaml_fails_cleanly(void) {
  const char* yaml =
      "sensors:\n"
      "  - id: %%%not valid yaml at all[[[\n";

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(!loadYamlString(yaml, &count, &sensors));
  assert(sensors == NULL);
  assert(count == 0);
}

static void test_stress_header_only_yields_no_sensors(void) {
  const char* yaml = "sensors:\n";

  size_t count = 0;
  sensorData* sensors = NULL;
  assert(!loadYamlString(yaml, &count, &sensors));
  assert(sensors == NULL);
  assert(count == 0);
}

static void test_file_to_sensors_missing_file(void) {
  size_t count = 0;
  sensorData* sensors = NULL;
  bool ok = LoadSensorConfig("config/does_not_exist.yaml", &count, &sensors);

  assert(!ok);
  assert(sensors == NULL);
  assert(count == 0);
}

// Writes text to a temp file, returning the path. Rotates between two
// scratch buffers so two paths can be held at once.
static const char* writeTemp(const char* content, const char* name) {
  static char paths[2][256];
  static int next = 0;
  char* path = paths[next];
  next = 1 - next;
  snprintf(path, sizeof(paths[0]), "/tmp/%s", name);
  FILE* f = fopen(path, "w");
  assert(f != NULL);
  fputs(content, f);
  fclose(f);
  return path;
}

static const char* SOURCES_YAML =
    "sources:\n"
    "  - id: weather_api\n"
    "    name: Weather API\n"
    "    url: https://example.com/metrics.json\n"
    "    poll_interval_s: 10\n"
    "    timeout_s: 5\n"
    "    headers:\n"
    "      Authorization: Bearer TOKEN\n"
    "  - id: minimal\n"
    "    url: http://localhost:8080/m.json\n";

static void test_sources_parse_with_defaults(void) {
  const char* path = writeTemp(SOURCES_YAML, "aether_sources.yaml");

  size_t count = 0;
  HttpSource* sources = NULL;
  assert(LoadSources(path, &count, &sources));
  assert(count == 2);

  assert(strcmp(sources[0].id, "weather_api") == 0);
  assert(sources[0].pollIntervalS == 10);
  assert(sources[0].timeoutS == 5);
  assert(sources[0].headerCount == 1);
  assert(strcmp(sources[0].headerNames[0], "Authorization") == 0);
  assert(strcmp(sources[0].headerValues[0], "Bearer TOKEN") == 0);

  // absent intervals and headers fall back to defaults
  assert(sources[1].pollIntervalS == 60);
  assert(sources[1].timeoutS == 10);
  assert(sources[1].headerCount == 0);

  free(sources);
}

static void test_sources_reject_bad_entries(void) {
  size_t count = 0;
  HttpSource* sources = NULL;

  // missing url
  assert(!LoadSources(writeTemp("sources:\n  - id: x\n",
                                "aether_src_bad1.yaml"), &count, &sources));
  // non-http url
  assert(!LoadSources(writeTemp("sources:\n  - id: x\n    url: ftp://e.com/m\n",
                                "aether_src_bad2.yaml"), &count, &sources));
  // zero interval
  assert(!LoadSources(writeTemp("sources:\n  - id: x\n    url: http://e.com/m\n"
                                "    poll_interval_s: 0\n",
                                "aether_src_bad3.yaml"), &count, &sources));
  // duplicate ids
  assert(!LoadSources(writeTemp("sources:\n  - id: x\n    url: http://a.e/m\n"
                                "  - id: x\n    url: http://b.e/m\n",
                                "aether_src_bad4.yaml"), &count, &sources));
  // invalid header name
  assert(!LoadSources(writeTemp("sources:\n  - id: x\n    url: http://e.com/m\n"
                                "    headers:\n      'bad name': v\n",
                                "aether_src_bad5.yaml"), &count, &sources));
  // missing key and garbage
  assert(!LoadSources(writeTemp("other: 1\n", "aether_src_bad6.yaml"),
                      &count, &sources));
  assert(!LoadSources(writeTemp("sources:\n  - id: %%%\n",
                                "aether_src_bad7.yaml"), &count, &sources));
  // missing file
  assert(!LoadSources("config/does_not_exist.yaml", &count, &sources));
}

static const char* REGISTRY_YAML =
    "sensors:\n"
    "  - id: 1\n"
    "    name: weather_station\n"
    "    metrics:\n"
    "      - name: temperature\n"
    "        unit: C\n"
    "        value: 20.0\n"
    "        source: weather_api\n"
    "        path: current.temperature_2m\n"
    "      - name: note\n"
    "        unit: ''\n"
    "        value: 1.0\n";

static void test_load_registry_binds_metrics_to_sources(void) {
  const char* sensorsPath = writeTemp(REGISTRY_YAML, "aether_reg_sensors.yaml");
  const char* sourcesPath = writeTemp(SOURCES_YAML, "aether_reg_sources.yaml");

  size_t sensorCount = 0, sourceCount = 0;
  sensorData* sensors = NULL;
  HttpSource* sources = NULL;
  assert(LoadRegistry(sensorsPath, sourcesPath,
                      &sensorCount, &sensors, &sourceCount, &sources));
  assert(sourceCount == 2);
  assert(sensorCount == 1);

  Metric* t = findMetric(&sensors[0], "temperature");
  assert(strcmp(t->source, "weather_api") == 0);
  assert(strcmp(t->path, "current.temperature_2m") == 0);
  assert(t->value == 20.0f); // seed kept as initial display value

  // unbound metric stays offline with its seed
  Metric* n = findMetric(&sensors[0], "note");
  assert(n->source[0] == '\0');
  assert(n->status == SRC_OFFLINE);

  free(sensors);
  free(sources);
}

static void test_load_registry_rejects_unknown_source(void) {
  const char* sensorsPath = writeTemp("sensors:\n"
                                      "  - id: 1\n"
                                      "    name: s\n"
                                      "    metrics:\n"
                                      "      - name: v\n"
                                      "        source: nope\n"
                                      "        path: a.b\n",
                                      "aether_reg_unknown.yaml");
  const char* sourcesPath = writeTemp(SOURCES_YAML, "aether_reg_unknown_src.yaml");

  size_t sensorCount = 0, sourceCount = 0;
  sensorData* sensors = NULL;
  HttpSource* sources = NULL;
  assert(!LoadRegistry(sensorsPath, sourcesPath,
                       &sensorCount, &sensors, &sourceCount, &sources));
  assert(strstr(ConfigError(), "unknown source") != NULL);
}

static void test_load_registry_rejects_source_without_path(void) {
  const char* sensorsPath = writeTemp("sensors:\n"
                                      "  - id: 1\n"
                                      "    name: s\n"
                                      "    metrics:\n"
                                      "      - name: v\n"
                                      "        source: weather_api\n",
                                      "aether_reg_nopath.yaml");
  const char* sourcesPath = writeTemp(SOURCES_YAML, "aether_reg_nopath_src.yaml");

  size_t sensorCount = 0, sourceCount = 0;
  sensorData* sensors = NULL;
  HttpSource* sources = NULL;
  assert(!LoadRegistry(sensorsPath, sourcesPath,
                       &sensorCount, &sensors, &sourceCount, &sources));
  assert(strstr(ConfigError(), "no path") != NULL);
}

static void test_load_registry_seed_only_when_nothing_bound(void) {
  const char* sensorsPath = writeTemp("sensors:\n"
                                      "  - id: 1\n"
                                      "    name: bare\n"
                                      "    metrics:\n"
                                      "      - name: v\n"
                                      "        value: 3.0\n",
                                      "aether_reg_seed.yaml");

  size_t sensorCount = 0, sourceCount = 0;
  sensorData* sensors = NULL;
  HttpSource* sources = NULL;
  assert(LoadRegistry(sensorsPath, "config/does_not_exist.yaml",
                      &sensorCount, &sensors, &sourceCount, &sources));
  assert(sourceCount == 0);
  assert(findMetric(&sensors[0], "v")->value == 3.0f);

  free(sensors);
}

int main() {
  test_file_to_sensors();
  test_many_sensors_grow_registry();
  test_stress_hundred_sensors();
  test_stress_sensors_without_id_are_skipped();
  test_stress_sensor_without_metrics_is_accepted();
  test_stress_long_names_are_truncated_safely();
  test_stress_unknown_keys_are_ignored();
  test_stress_malformed_yaml_fails_cleanly();
  test_stress_header_only_yields_no_sensors();
  test_file_to_sensors_missing_file();
  test_sources_parse_with_defaults();
  test_sources_reject_bad_entries();
  test_load_registry_binds_metrics_to_sources();
  test_load_registry_rejects_unknown_source();
  test_load_registry_rejects_source_without_path();
  test_load_registry_seed_only_when_nothing_bound();
  printf("All config tests passed\n");
  return 0;
}
