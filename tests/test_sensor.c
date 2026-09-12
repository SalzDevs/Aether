#include "../sensor/sensor.h"
#include "../source/source.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

// Builds a sensor with a few generic metrics.
static sensorData make_default_sensor(void) {
  sensorData d;
  initSensorData(&d);
  addMetric(&d, "temperature", "C", 20.0f);
  addMetric(&d, "humidity", "%", 50.0f);
  return d;
}

static Reading make_reading(const char* metric, float value, uint64_t at) {
  Reading r;
  snprintf(r.source, sizeof(r.source), "s");
  snprintf(r.metric, sizeof(r.metric), "%s", metric);
  r.value = value;
  r.fetchedAt = at;
  return r;
}

static void sensor_init_test() {
  sensor s;
  initSensor(&s, 42);
  assert(s.id == 42);
}

static void sensor_data_init_test() {
  sensorData d;
  initSensorData(&d);
  assert(d.id == 0);
  assert(d.metricCount == 0);
}

static void test_add_metric_stores_name_unit_and_value(void) {
  sensorData d;
  initSensorData(&d);

  assert(addMetric(&d, "temperature", "C", 22.5f));
  assert(d.metricCount == 1);

  Metric* m = findMetric(&d, "temperature");
  assert(m != NULL);
  assert(strcmp(m->name, "temperature") == 0);
  assert(strcmp(m->unit, "C") == 0);
  assert(m->value == 22.5f);
}

static void test_add_metric_rejects_full_sensor(void) {
  sensorData d;
  initSensorData(&d);

  char name[8];
  for (int i = 0; i < MAX_METRICS; i++) {
    snprintf(name, sizeof(name), "m%d", i);
    assert(addMetric(&d, name, "", 1.0f));
  }
  assert(!addMetric(&d, "overflow", "", 1.0f));
  assert(d.metricCount == MAX_METRICS);
}

static void test_add_metric_rejects_empty_name(void) {
  sensorData d;
  initSensorData(&d);
  assert(!addMetric(&d, "", "", 1.0f));
  assert(!addMetric(&d, NULL, "", 1.0f));
  assert(d.metricCount == 0);
}

static void test_find_metric_missing_returns_null(void) {
  sensorData d;
  initSensorData(&d);
  addMetric(&d, "a", "", 1.0f);
  assert(findMetric(&d, "a") != NULL);
  assert(findMetric(&d, "b") == NULL);
}

static void test_new_metric_starts_unbound_and_offline(void) {
  sensorData d;
  initSensorData(&d);
  addMetric(&d, "temperature", "C", 20.0f);

  Metric* m = findMetric(&d, "temperature");
  assert(m->source[0] == '\0');
  assert(m->status == SRC_OFFLINE);
  assert(m->lastOk == 0);
  assert(m->lastError[0] == '\0');
}

static void test_bind_records_source_and_query(void) {
  sensorData d = make_default_sensor();
  bindMetric(findMetric(&d, "temperature"), "weather_api", "current.temperature");

  Metric* m = findMetric(&d, "temperature");
  assert(strcmp(m->source, "weather_api") == 0);
  assert(strcmp(m->path, "current.temperature") == 0);
  // binding alone does not change liveness
  assert(m->status == SRC_OFFLINE);
}

static void test_apply_reading_updates_value_and_goes_online(void) {
  sensorData d = make_default_sensor();

  Reading r = make_reading("temperature", 23.5f, 1700000000u);
  assert(applyReading(&d, &r));

  Metric* m = findMetric(&d, "temperature");
  assert(m->value == 23.5f);
  assert(m->status == SRC_ONLINE);
  assert(m->lastOk == 1700000000u);
  assert(m->lastError[0] == '\0');
  // untouched sibling keeps its value and stays offline
  Metric* h = findMetric(&d, "humidity");
  assert(h->value == 50.0f);
  assert(h->status == SRC_OFFLINE);
}

static void test_apply_reading_rejects_unknown_metric(void) {
  sensorData d = make_default_sensor();
  Reading r = make_reading("pressure", 1013.0f, 1700000000u);
  assert(!applyReading(&d, &r));
}

static void test_apply_reading_rejects_non_finite_and_keeps_last_good(void) {
  sensorData d = make_default_sensor();
  Reading ok = make_reading("temperature", 23.5f, 100);
  assert(applyReading(&d, &ok));

  Reading nan = make_reading("temperature", NAN, 200);
  assert(!applyReading(&d, &nan));
  Reading inf = make_reading("temperature", INFINITY, 300);
  assert(!applyReading(&d, &inf));

  Metric* m = findMetric(&d, "temperature");
  assert(m->value == 23.5f); // last good value kept
  assert(m->lastOk == 100);
  assert(m->status == SRC_ERROR);
  assert(m->lastError[0] != '\0');

  // a later good reading recovers and clears the error
  Reading late = make_reading("temperature", 24.0f, 400);
  assert(applyReading(&d, &late));
  m = findMetric(&d, "temperature");
  assert(m->value == 24.0f);
  assert(m->status == SRC_ONLINE);
  assert(m->lastError[0] == '\0');
}

static void test_record_error_keeps_value_and_sets_reason(void) {
  sensorData d = make_default_sensor();
  recordMetricError(findMetric(&d, "temperature"), "connection refused");

  Metric* m = findMetric(&d, "temperature");
  assert(m->value == 20.0f);
  assert(m->status == SRC_ERROR);
  assert(strcmp(m->lastError, "connection refused") == 0);
}

static void test_refresh_ages_online_into_stale(void) {
  sensorData d = make_default_sensor();
  Reading r = make_reading("temperature", 23.5f, 1000);
  assert(applyReading(&d, &r));

  refreshMetricStatus(findMetric(&d, "temperature"),
                      1000 + DEFAULT_STALE_AFTER_S, DEFAULT_STALE_AFTER_S);
  assert(findMetric(&d, "temperature")->status == SRC_ONLINE);

  refreshMetricStatus(findMetric(&d, "temperature"),
                      1000 + DEFAULT_STALE_AFTER_S + 1, DEFAULT_STALE_AFTER_S);
  assert(findMetric(&d, "temperature")->status == SRC_STALE);

  // stale recovers on the next good reading
  Reading late = make_reading("temperature", 23.0f, 2000);
  assert(applyReading(&d, &late));
  assert(findMetric(&d, "temperature")->status == SRC_ONLINE);
}

static void test_refresh_leaves_error_and_offline_alone(void) {
  sensorData d = make_default_sensor();

  refreshMetricStatus(findMetric(&d, "temperature"), UINT64_MAX,
                      DEFAULT_STALE_AFTER_S);
  assert(findMetric(&d, "temperature")->status == SRC_OFFLINE);

  Metric* h = findMetric(&d, "humidity");
  recordMetricError(h, "timeout");
  refreshMetricStatus(h, UINT64_MAX, DEFAULT_STALE_AFTER_S);
  assert(findMetric(&d, "humidity")->status == SRC_ERROR);
}

static void test_to_string_contains_sensor_id_and_metrics(void) {
  sensorData d = make_default_sensor();
  d.id = 7;

  char buf[256];
  sensorDataToString(d, buf, sizeof(buf));

  assert(strstr(buf, "Sensor 7") != NULL);
  assert(strstr(buf, "temperature(C):20") != NULL);
  assert(strstr(buf, "humidity(%):50") != NULL);
}

static void test_to_string_truncates_safely(void) {
  sensorData d = make_default_sensor();

  char tiny[10];
  int len = sensorDataToString(d, tiny, sizeof(tiny));
  assert(len >= 0);
  assert(strlen(tiny) < sizeof(tiny)); // always null-terminated within bounds
}

int main() {
  sensor_init_test();
  sensor_data_init_test();
  test_add_metric_stores_name_unit_and_value();
  test_add_metric_rejects_full_sensor();
  test_add_metric_rejects_empty_name();
  test_find_metric_missing_returns_null();
  test_new_metric_starts_unbound_and_offline();
  test_bind_records_source_and_query();
  test_apply_reading_updates_value_and_goes_online();
  test_apply_reading_rejects_unknown_metric();
  test_apply_reading_rejects_non_finite_and_keeps_last_good();
  test_record_error_keeps_value_and_sets_reason();
  test_refresh_ages_online_into_stale();
  test_refresh_leaves_error_and_offline_alone();
  test_to_string_contains_sensor_id_and_metrics();
  test_to_string_truncates_safely();
  printf("All sensor tests passed\n");
  return 0;
}
