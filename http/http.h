#ifndef HTTP_H
#define HTTP_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../sensor/sensor.h"
#include "../source/source.h"

// Refuse bodies larger than this; sources are small JSON documents.
#define MAX_BODY_BYTES (1024 * 1024)

// One metric to extract from a source payload.
typedef struct {
  char name[METRIC_NAME_MAX];
  char path[SOURCE_PATH_MAX];
} MetricBinding;

// One successfully extracted measurement.
typedef struct {
  char name[METRIC_NAME_MAX];
  float value;
} MetricSample;

// One extraction or fetch problem. hasMetric=false marks a source-wide
// failure (network, timeout, non-2xx, malformed body); otherwise metric
// names the metric whose path was missing or not numeric.
typedef struct {
  bool hasMetric;
  char metric[METRIC_NAME_MAX];
  char reason[ERROR_MSG_MAX];
} MetricFailure;

// Everything one poll produced. Arrays are heap-allocated; release with
// freePollOutcome. queuePush takes ownership (moves the arrays).
typedef struct {
  char source[SOURCE_ID_MAX];
  uint64_t fetchedAt;
  MetricSample* samples;
  size_t sampleCount;
  MetricFailure* failures;
  size_t failureCount;
} PollOutcome;

void freePollOutcome(PollOutcome* o);

// Resolves a dot-separated path (numeric segments index arrays) against
// a parsed JSON document. Returns true with the number in *out when the
// resolved value is numeric.
struct cJSON;
bool extractMetricValue(const struct cJSON* doc, const char* path, double* out);

// Polls once and extracts every bound metric. Never fabricates values:
// failures are reported, not filled in.
PollOutcome pollOnce(const HttpSource* source,
                     const MetricBinding* bindings, size_t bindingCount);

// Poll delay with exponential backoff on consecutive empty outcomes:
// interval * 2^n (n capped at 5), capped at 300 s total.
uint64_t backoffDelay(uint32_t pollIntervalS, unsigned consecutiveEmpty);

// Thread-safe FIFO of outcomes from workers to the main thread.
typedef struct OutcomeNode {
  PollOutcome outcome;
  struct OutcomeNode* next;
} OutcomeNode;

typedef struct {
  pthread_mutex_t lock;
  OutcomeNode* head;
  OutcomeNode* tail;
} OutcomeQueue;

void queueInit(OutcomeQueue* q);
void queueDestroy(OutcomeQueue* q); // frees any undrained outcomes
bool queuePush(OutcomeQueue* q, PollOutcome* outcome); // takes ownership
bool queueTryPop(OutcomeQueue* q, PollOutcome* out);   // moves ownership out

// Spawns a worker that polls `source` forever, pushing each outcome to
// `queue`. The worker is detached; it exits when the process does.
// Returns true on success.
bool spawnPoller(const HttpSource* source,
                 const MetricBinding* bindings, size_t bindingCount,
                 OutcomeQueue* queue);

#endif
