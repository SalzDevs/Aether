#ifndef SOURCE_H
#define SOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SOURCE_ID_MAX 64
#define SOURCE_NAME_MAX 64
#define SOURCE_URL_MAX 512
#define SOURCE_PATH_MAX 256
#define ERROR_MSG_MAX 256
#define MAX_SOURCE_HEADERS 8
#define HEADER_NAME_MAX 128
#define HEADER_VALUE_MAX 256

// After how many seconds without a fresh reading an online metric
// is considered stale.
// After how many seconds without a fresh reading an online metric
// is considered stale.
#define DEFAULT_STALE_AFTER_S 30

// Must equal METRIC_NAME_MAX (sensor/sensor.h); kept literal here so
// source.h stays includable without pulling in the sensor model.
#define READING_METRIC_MAX 32

// Liveness of one metric binding.
typedef enum {
  SRC_ONLINE,  // fresh readings are arriving on schedule
  SRC_STALE,   // no fresh reading within the threshold; last good kept
  SRC_OFFLINE, // no good reading ever arrived and no error recorded
  SRC_ERROR    // the last poll failed; Metric.lastError has the reason
} SourceStatus;

// Worst-first ordering: Error > Offline > Stale > Online.
// (Offline outranks Stale: never-had-data beats aging data.)
int sourceSeverity(SourceStatus s);

// The worse of two statuses.
SourceStatus worseStatus(SourceStatus a, SourceStatus b);

// A remote HTTP endpoint polled for metric values.
typedef struct {
  char id[SOURCE_ID_MAX];
  char name[SOURCE_NAME_MAX];
  char url[SOURCE_URL_MAX];
  uint32_t pollIntervalS;
  uint32_t timeoutS;
  char headerNames[MAX_SOURCE_HEADERS][HEADER_NAME_MAX];
  char headerValues[MAX_SOURCE_HEADERS][HEADER_VALUE_MAX];
  size_t headerCount;
} HttpSource;

// Minimal validation: non-empty id, http(s) URL, positive intervals,
// well-formed headers. On failure returns false with a reason in errOut.
bool validateHttpSource(const HttpSource* s, char* errOut, size_t errSize);

// One validated measurement from a data source.
typedef struct {
  char source[SOURCE_ID_MAX];
  char metric[READING_METRIC_MAX];
  float value;
  uint64_t fetchedAt; // unix seconds
} Reading;

// Whole seconds since the Unix epoch.
uint64_t unixSecs(void);

#endif
