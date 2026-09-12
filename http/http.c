#include "http.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../third_party/civetweb/civetweb.h"
#include "../third_party/cjson/cJSON.h"

void freePollOutcome(PollOutcome* o) {
  if (o == NULL) return;
  free(o->samples);
  free(o->failures);
  o->samples = NULL;
  o->failures = NULL;
  o->sampleCount = 0;
  o->failureCount = 0;
}

// --- JSON path mapping -------------------------------------------------

bool extractMetricValue(const struct cJSON* doc, const char* path, double* out) {
  if (doc == NULL || path == NULL || path[0] == '\0' || out == NULL) {
    return false;
  }
  const cJSON* cur = doc;
  const char* seg = path;
  while (true) {
    const char* dot = strchr(seg, '.');
    size_t len = dot != NULL ? (size_t)(dot - seg) : strlen(seg);
    if (len == 0 || len >= 128) return false;

    char name[128];
    memcpy(name, seg, len);
    name[len] = '\0';

    if (cJSON_IsObject(cur)) {
      cur = cJSON_GetObjectItemCaseSensitive(cur, name);
      if (cur == NULL) return false;
    } else if (cJSON_IsArray(cur)) {
      char* end = NULL;
      unsigned long idx = strtoul(name, &end, 10);
      if (end == name || *end != '\0') return false;
      cur = cJSON_GetArrayItem(cur, (int)idx);
      if (cur == NULL) return false;
    } else {
      return false;
    }

    if (dot == NULL) break;
    seg = dot + 1;
  }
  if (!cJSON_IsNumber(cur)) return false;
  *out = cur->valuedouble;
  return true;
}

// --- URL ----------------------------------------------------------------

typedef struct {
  char host[256];
  int port;
  bool useSsl;
  char path[1024];
} ParsedUrl;

// Splits an http(s) URL into host, port and path. Returns false with a
// reason when the URL is malformed.
static bool parseUrl(const char* url, ParsedUrl* out, char* err, size_t errSize) {
  memset(out, 0, sizeof(*out));
  const char* rest = NULL;
  if (strncmp(url, "http://", 7) == 0) {
    rest = url + 7;
    out->port = 80;
    out->useSsl = false;
  } else if (strncmp(url, "https://", 8) == 0) {
    rest = url + 8;
    out->port = 443;
    out->useSsl = true;
  } else {
    snprintf(err, errSize, "unsupported url scheme");
    return false;
  }

  const char* slash = strchr(rest, '/');
  const char* colon = strchr(rest, ':');
  size_t hostLen;
  if (colon != NULL && (slash == NULL || colon < slash)) {
    hostLen = (size_t)(colon - rest);
    char* end = NULL;
    long port = strtol(colon + 1, &end, 10);
    if (end == colon + 1 || port <= 0 || port > 65535 ||
        (end != slash && *end != '\0')) {
      snprintf(err, errSize, "invalid port in url");
      return false;
    }
    out->port = (int)port;
  } else {
    hostLen = slash != NULL ? (size_t)(slash - rest) : strlen(rest);
  }
  if (hostLen == 0 || hostLen >= sizeof(out->host)) {
    snprintf(err, errSize, "invalid host in url");
    return false;
  }
  memcpy(out->host, rest, hostLen);
  out->host[hostLen] = '\0';

  snprintf(out->path, sizeof(out->path), "%s",
           slash != NULL && slash[0] != '\0' ? slash : "/");
  return true;
}

// --- Fetch ---------------------------------------------------------------

// Case-insensitive full-string equality (portable C99).
static bool headerNameIs(const char* a, const char* b) {
  while (*a != '\0' && *b != '\0') {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
    if (ca != cb) return false;
    a++;
    b++;
  }
  return *a == *b;
}

// Case-insensitive substring search (portable C99).
static bool containsToken(const char* haystack, const char* needle) {
  size_t nlen = strlen(needle);
  if (nlen == 0) return true;
  for (const char* p = haystack; *p != '\0'; p++) {
    size_t i = 0;
    while (i < nlen && p[i] != '\0') {
      char c = (p[i] >= 'A' && p[i] <= 'Z') ? (char)(p[i] + 32) : p[i];
      if (c != needle[i]) break;
      i++;
    }
    if (i == nlen) return true;
  }
  return false;
}

// GETs the source URL and returns the raw body (heap-allocated, *lenOut
// bytes). All failures come back as a short reason string.
static bool fetchBody(const HttpSource* s, char** bodyOut, size_t* lenOut,
                      char* err, size_t errSize) {
  *bodyOut = NULL;
  *lenOut = 0;

  ParsedUrl url;
  if (!parseUrl(s->url, &url, err, errSize)) return false;

  // Extra request headers configured for this source.
  char headerBlock[2048] = "";
  size_t headerUsed = 0;
  for (size_t i = 0; i < s->headerCount; i++) {
    int n = snprintf(headerBlock + headerUsed, sizeof(headerBlock) - headerUsed,
                     "%s: %s\r\n", s->headerNames[i], s->headerValues[i]);
    if (n < 0 || (size_t)n >= sizeof(headerBlock) - headerUsed) {
      snprintf(err, errSize, "headers too large");
      return false;
    }
    headerUsed += (size_t)n;
  }

  char ebuf[256] = "";
  // NOTE: mg_download() already consumes the response headers internally,
  // so the documented equivalent (connect + printf + get_response) is
  // spelled out here to keep control of the response timeout.
  struct mg_connection* conn =
      mg_connect_client(url.host, url.port, url.useSsl ? 1 : 0, ebuf, sizeof(ebuf));
  if (conn == NULL) {
    snprintf(err, errSize, "%s", ebuf[0] != '\0' ? ebuf : "connection failed");
    return false;
  }

  bool ok = false;
  mg_printf(conn, "GET %s HTTP/1.1\r\nHost: %s\r\n%sConnection: close\r\n\r\n",
            url.path, url.host, headerBlock);

  // Clamp so absurd configured timeouts cannot overflow the int ms API.
  long timeoutMs = s->timeoutS > (uint32_t)(INT_MAX / 1000)
      ? INT_MAX
      : (long)(s->timeoutS * 1000);
  if (mg_get_response(conn, ebuf, sizeof(ebuf), (int)timeoutMs) < 0) {
    snprintf(err, errSize, "%s", ebuf[0] != '\0' ? ebuf : "response timeout");
  } else {
    const struct mg_response_info* info = mg_get_response_info(conn);
    int status = info != NULL ? info->status_code : 0;
    if (status < 200 || status > 299) {
      snprintf(err, errSize, "http %d", status);
    } else if (info != NULL && info->content_length > (long long)MAX_BODY_BYTES) {
      snprintf(err, errSize, "body too large (%lld bytes)", info->content_length);
    } else {
      // Expected length when the server framing gives us one. Chunked
      // replies report a running count instead, so treat them like
      // close-delimited bodies and rely on the framing plus JSON parse.
      long long expected = -1;
      bool chunked = false;
      for (int i = 0; i < info->num_headers; i++) {
        if (headerNameIs(info->http_headers[i].name, "Transfer-Encoding") &&
            containsToken(info->http_headers[i].value, "chunked")) {
          chunked = true;
        }
      }
      if (!chunked && info->content_length >= 0) {
        expected = info->content_length;
      }
      // The server ends a close-delimited body by closing; some stacks
      // surface that close as a read error mid-body. Bytes already
      // received are still usable, so only a failure before any byte is
      // an error. A shortfall against a known length is truncation.
      size_t cap = MAX_BODY_BYTES + 1;
      size_t alloc = 8192;
      char* body = malloc(alloc);
      if (body == NULL) {
        snprintf(err, errSize, "out of memory");
      } else {
        size_t total = 0;
        while (total < cap) {
          if (total + 4096 > alloc) {
            alloc *= 2;
            char* grown = realloc(body, alloc);
            if (grown == NULL) {
              snprintf(err, errSize, "out of memory");
              free(body);
              body = NULL;
              break;
            }
            body = grown;
          }
          int n = mg_read(conn, body + total, 4096);
          if (n < 0) {
            if (total == 0) {
              snprintf(err, errSize, "body read failed");
              free(body);
              body = NULL;
            }
            // else: connection dropped mid-body; keep what arrived
            break;
          }
          if (n == 0) break; // EOF: server closed the connection
          total += (size_t)n;
        }
        if (body != NULL) {
          if (total > MAX_BODY_BYTES) {
            snprintf(err, errSize, "body too large (%zu bytes)", total);
            free(body);
          } else if (expected >= 0 && total < (size_t)expected) {
            snprintf(err, errSize, "body truncated (%zu of %lld bytes)",
                     total, expected);
            free(body);
          } else {
            *bodyOut = body;
            *lenOut = total;
            ok = true;
          }
        }
      }
    }
  }

  mg_close_connection(conn);
  return ok;
}

PollOutcome pollOnce(const HttpSource* source,
                     const MetricBinding* bindings, size_t bindingCount) {
  PollOutcome o;
  memset(&o, 0, sizeof(o));
  snprintf(o.source, sizeof(o.source), "%s", source->id);
  o.fetchedAt = unixSecs();

  char* body = NULL;
  size_t bodyLen = 0;
  char err[ERROR_MSG_MAX] = "";
  if (!fetchBody(source, &body, &bodyLen, err, sizeof(err))) {
    o.failures = malloc(sizeof(MetricFailure));
    if (o.failures != NULL) {
      o.failureCount = 1;
      o.failures[0].hasMetric = false;
      o.failures[0].metric[0] = '\0';
      snprintf(o.failures[0].reason, sizeof(o.failures[0].reason), "%s", err);
    }
    return o;
  }

  cJSON* doc = cJSON_ParseWithLength(body, bodyLen);
  free(body);
  if (doc == NULL) {
    o.failures = malloc(sizeof(MetricFailure));
    if (o.failures != NULL) {
      o.failureCount = 1;
      o.failures[0].hasMetric = false;
      o.failures[0].metric[0] = '\0';
      snprintf(o.failures[0].reason, sizeof(o.failures[0].reason),
               "invalid json");
    }
    return o;
  }

  for (size_t i = 0; i < bindingCount; i++) {
    double v = 0.0;
    if (extractMetricValue(doc, bindings[i].path, &v) &&
        isfinite(v) && isfinite((float)v)) {
      MetricSample* grown =
          realloc(o.samples, (o.sampleCount + 1) * sizeof(MetricSample));
      if (grown == NULL) break;
      o.samples = grown;
      snprintf(o.samples[o.sampleCount].name,
               sizeof(o.samples[o.sampleCount].name), "%s", bindings[i].name);
      o.samples[o.sampleCount].value = (float)v;
      o.sampleCount++;
    } else {
      MetricFailure* grown =
          realloc(o.failures, (o.failureCount + 1) * sizeof(MetricFailure));
      if (grown == NULL) break;
      o.failures = grown;
      o.failures[o.failureCount].hasMetric = true;
      snprintf(o.failures[o.failureCount].metric,
               sizeof(o.failures[o.failureCount].metric), "%s", bindings[i].name);
      snprintf(o.failures[o.failureCount].reason,
               sizeof(o.failures[o.failureCount].reason),
               "path '%s' missing or not a number", bindings[i].path);
      o.failureCount++;
    }
  }

  cJSON_Delete(doc);
  return o;
}

uint64_t backoffDelay(uint32_t pollIntervalS, unsigned consecutiveEmpty) {
  // Anything above the cap stays at the cap; the shift below can never
  // overflow a uint64_t from there.
  if (pollIntervalS > 300) return 300;
  unsigned shift = consecutiveEmpty < 5 ? consecutiveEmpty : 5;
  uint64_t delay = (uint64_t)pollIntervalS << shift;
  return delay > 300 ? 300 : delay;
}

// --- Outcome queue ---------------------------------------------------------

void queueInit(OutcomeQueue* q) {
  pthread_mutex_init(&q->lock, NULL);
  q->head = NULL;
  q->tail = NULL;
}

void queueDestroy(OutcomeQueue* q) {
  OutcomeNode* n = q->head;
  while (n != NULL) {
    OutcomeNode* next = n->next;
    freePollOutcome(&n->outcome);
    free(n);
    n = next;
  }
  q->head = q->tail = NULL;
  pthread_mutex_destroy(&q->lock);
}

bool queuePush(OutcomeQueue* q, PollOutcome* outcome) {
  OutcomeNode* n = malloc(sizeof(OutcomeNode));
  if (n == NULL) return false;
  n->outcome = *outcome; // moves the heap arrays
  n->next = NULL;
  // caller must not free afterwards
  outcome->samples = NULL;
  outcome->failures = NULL;
  outcome->sampleCount = 0;
  outcome->failureCount = 0;

  pthread_mutex_lock(&q->lock);
  if (q->tail != NULL) q->tail->next = n;
  else q->head = n;
  q->tail = n;
  pthread_mutex_unlock(&q->lock);
  return true;
}

bool queueTryPop(OutcomeQueue* q, PollOutcome* out) {
  pthread_mutex_lock(&q->lock);
  OutcomeNode* n = q->head;
  if (n == NULL) {
    pthread_mutex_unlock(&q->lock);
    return false;
  }
  q->head = n->next;
  if (q->head == NULL) q->tail = NULL;
  pthread_mutex_unlock(&q->lock);

  *out = n->outcome; // moves the heap arrays out
  free(n);
  return true;
}

// --- Poll worker -------------------------------------------------------------

typedef struct {
  HttpSource source;
  MetricBinding* bindings;
  size_t bindingCount;
  OutcomeQueue* queue;
} PollerArgs;

static void* pollerMain(void* arg) {
  PollerArgs* args = arg;
  unsigned consecutiveEmpty = 0;
  while (true) {
    PollOutcome o = pollOnce(&args->source, args->bindings, args->bindingCount);
    bool empty = o.sampleCount == 0;
    if (empty) {
      if (consecutiveEmpty < 1000) consecutiveEmpty++;
    } else {
      consecutiveEmpty = 0;
    }
    if (!queuePush(args->queue, &o)) {
      freePollOutcome(&o);
    }
    unsigned long delay = (unsigned long)backoffDelay(args->source.pollIntervalS,
                                                       consecutiveEmpty);
    struct timespec ts = {
      .tv_sec = (time_t)delay,
      .tv_nsec = 0,
    };
    nanosleep(&ts, NULL);
  }
  return NULL; // unreachable; the worker exits with the process
}

bool spawnPoller(const HttpSource* source,
                 const MetricBinding* bindings, size_t bindingCount,
                 OutcomeQueue* queue) {
  PollerArgs* args = malloc(sizeof(PollerArgs));
  MetricBinding* owned =
      bindingCount > 0 ? malloc(bindingCount * sizeof(MetricBinding)) : NULL;
  if (args == NULL || (bindingCount > 0 && owned == NULL)) {
    free(args);
    free(owned);
    return false;
  }
  args->source = *source;
  memcpy(owned, bindings, bindingCount * sizeof(MetricBinding));
  args->bindings = owned;
  args->bindingCount = bindingCount;
  args->queue = queue;

  pthread_t thread;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  int rc = pthread_create(&thread, &attr, pollerMain, args);
  pthread_attr_destroy(&attr);
  if (rc != 0) {
    free(owned);
    free(args);
    return false;
  }
  return true;
}
