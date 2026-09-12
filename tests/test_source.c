#include "../source/source.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static HttpSource make_source(void) {
  HttpSource s;
  memset(&s, 0, sizeof(s));
  snprintf(s.id, sizeof(s.id), "weather_api");
  snprintf(s.name, sizeof(s.name), "Weather API");
  snprintf(s.url, sizeof(s.url), "https://example.com/metrics.json");
  s.pollIntervalS = 10;
  s.timeoutS = 5;
  return s;
}

static void test_validate_accepts_well_formed_source(void) {
  HttpSource s = make_source();
  char err[256] = "";
  assert(validateHttpSource(&s, err, sizeof(err)));
}

static void test_validate_rejects_bad_sources(void) {
  char err[256];
  HttpSource base = make_source();

  HttpSource bad = base;
  bad.id[0] = '\0';
  assert(!validateHttpSource(&bad, err, sizeof(err)));

  bad = base;
  snprintf(bad.url, sizeof(bad.url), "ftp://example.com/m.json");
  assert(!validateHttpSource(&bad, err, sizeof(err)));

  bad = base;
  bad.pollIntervalS = 0;
  assert(!validateHttpSource(&bad, err, sizeof(err)));

  bad = base;
  bad.timeoutS = 0;
  assert(!validateHttpSource(&bad, err, sizeof(err)));
}

static void test_severity_orders_worst_first(void) {
  assert(sourceSeverity(SRC_ERROR) > sourceSeverity(SRC_OFFLINE));
  assert(sourceSeverity(SRC_OFFLINE) > sourceSeverity(SRC_STALE));
  assert(sourceSeverity(SRC_STALE) > sourceSeverity(SRC_ONLINE));
}

static void test_worse_picks_the_more_severe(void) {
  assert(worseStatus(SRC_ONLINE, SRC_STALE) == SRC_STALE);
  assert(worseStatus(SRC_STALE, SRC_ONLINE) == SRC_STALE);
  assert(worseStatus(SRC_OFFLINE, SRC_ERROR) == SRC_ERROR);
  assert(worseStatus(SRC_ONLINE, SRC_ONLINE) == SRC_ONLINE);
}

static void test_unix_secs_is_plausible(void) {
  // must be past 2020-01-01
  assert(unixSecs() > 1577836800u);
}

int main(void) {
  test_validate_accepts_well_formed_source();
  test_validate_rejects_bad_sources();
  test_severity_orders_worst_first();
  test_worse_picks_the_more_severe();
  test_unix_secs_is_plausible();
  printf("All source tests passed\n");
  return 0;
}
