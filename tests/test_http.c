#include "../http/http.h"
#include "../source/source.h"
#include "../third_party/civetweb/civetweb.h"
#include "../third_party/cjson/cJSON.h"
#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// --- Mapping tests (no network) ----------------------------------------

static cJSON* make_doc(void) {
  return cJSON_Parse("{\"current\":{\"temperature_2m\":21.5,\"ok\":true,"
                     "\"label\":\"x\"},\"items\":[{\"value\":1.0},"
                     "{\"value\":2.5}]}");
}

static void test_resolve_path_objects_arrays_and_scalars(void) {
  cJSON* doc = make_doc();
  double v = 0.0;
  assert(extractMetricValue(doc, "current.temperature_2m", &v) && v == 21.5);
  assert(extractMetricValue(doc, "items.0.value", &v) && v == 1.0);
  assert(extractMetricValue(doc, "items.1.value", &v) && v == 2.5);
  cJSON_Delete(doc);
}

static void test_resolve_path_rejects_missing_and_non_numeric(void) {
  cJSON* doc = make_doc();
  double v = 0.0;
  assert(!extractMetricValue(doc, "current.missing", &v));
  assert(!extractMetricValue(doc, "current.ok", &v));    // bool
  assert(!extractMetricValue(doc, "current.label", &v)); // string
  assert(!extractMetricValue(doc, "items.9.value", &v)); // OOB
  assert(!extractMetricValue(doc, "items.x.value", &v)); // bad index
  assert(!extractMetricValue(doc, "current.temperature_2m.deeper", &v));
  assert(!extractMetricValue(doc, "", &v));
  assert(!extractMetricValue(doc, "current..temperature_2m", &v));
  assert(!extractMetricValue(NULL, "a", &v));
  cJSON_Delete(doc);
}

static void test_backoff_delay_doubles_and_caps(void) {
  assert(backoffDelay(10, 0) == 10);
  assert(backoffDelay(10, 1) == 20);
  assert(backoffDelay(10, 2) == 40);
  assert(backoffDelay(10, 5) == 300); // capped, not 320
  assert(backoffDelay(10, 99) == 300);
  assert(backoffDelay(0, 3) == 0);
  assert(backoffDelay(1000000, 5) == 300);
}

// --- Loopback mock server ----------------------------------------------
// Serves one canned HTTP response, then exits.

typedef struct {
  int listenFd;
  char status[64];
  char* body;
  size_t bodyLen;
  unsigned delayMs;
} MockArgs;

static void* mock_thread(void* arg) {
  MockArgs* m = arg;
  int fd = accept(m->listenFd, NULL, NULL);
  if (fd >= 0) {
    char req[4096];
    (void)recv(fd, req, sizeof(req) - 1, 0); // consume the request
    if (m->delayMs > 0) {
      struct timespec ts = { .tv_sec = m->delayMs / 1000,
                             .tv_nsec = (m->delayMs % 1000) * 1000000L };
      nanosleep(&ts, NULL);
    }
    char head[256];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %s\r\nContent-Type: application/json\r\n"
                     "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                     m->status, m->bodyLen);
    (void)send(fd, head, (size_t)n, 0);
    size_t sent = 0;
    while (sent < m->bodyLen) {
      ssize_t k = send(fd, m->body + sent, m->bodyLen - sent, 0);
      if (k <= 0) break;
      sent += (size_t)k;
    }
    close(fd);
  }
  close(m->listenFd);
  free(m->body);
  free(m);
  return NULL;
}

// Starts the mock; writes the base URL into urlOut. The server thread is
// detached and owns its heap-allocated args, since slow tests (timeout)
// may return before the server is done sending.
static void mock_server(const char* status, const char* body,
                        unsigned delayMs, char* urlOut, size_t urlSize) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  assert(fd >= 0);
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  assert(bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
  assert(listen(fd, 1) == 0);
  socklen_t len = sizeof(addr);
  assert(getsockname(fd, (struct sockaddr*)&addr, &len) == 0);

  MockArgs* args = malloc(sizeof(MockArgs));
  assert(args != NULL);
  args->listenFd = fd;
  snprintf(args->status, sizeof(args->status), "%s", status);
  args->body = malloc(strlen(body) + 1);
  assert(args->body != NULL);
  strcpy(args->body, body);
  args->bodyLen = strlen(body);
  args->delayMs = delayMs;
  snprintf(urlOut, urlSize, "http://127.0.0.1:%d/metrics.json",
           ntohs(addr.sin_port));
  pthread_t t;
  pthread_create(&t, NULL, mock_thread, args);
  pthread_detach(t);
}

static HttpSource make_source(const char* url, uint32_t timeoutS) {
  HttpSource s;
  memset(&s, 0, sizeof(s));
  snprintf(s.id, sizeof(s.id), "test");
  snprintf(s.name, sizeof(s.name), "Test");
  snprintf(s.url, sizeof(s.url), "%s", url);
  s.pollIntervalS = 60;
  s.timeoutS = timeoutS;
  return s;
}

static void make_bindings(MetricBinding out[2]) {
  snprintf(out[0].name, sizeof(out[0].name), "temperature");
  snprintf(out[0].path, sizeof(out[0].path), "current.temperature_2m");
  snprintf(out[1].name, sizeof(out[1].name), "second");
  snprintf(out[1].path, sizeof(out[1].path), "items.1.value");
}

static void test_poll_once_extracts_bound_metrics(void) {
  char url[128];
  mock_server("200 OK",
              "{\"current\":{\"temperature_2m\":21.5},\"items\":[{},{\"value\":2.5}]}",
              0, url, sizeof(url));
  HttpSource src = make_source(url, 5);
  MetricBinding bindings[2];
  make_bindings(bindings);

  PollOutcome o = pollOnce(&src, bindings, 2);
  assert(strcmp(o.source, "test") == 0);
  assert(o.failureCount == 0);
  assert(o.sampleCount == 2);
  assert(strcmp(o.samples[0].name, "temperature") == 0);
  assert(o.samples[0].value == 21.5f);
  assert(strcmp(o.samples[1].name, "second") == 0);
  assert(o.samples[1].value == 2.5f);
  freePollOutcome(&o);
}

static void test_poll_once_reports_partial_failure(void) {
  char url[128];
  mock_server("200 OK", "{\"current\":{\"temperature_2m\":21.5}}",
              0, url, sizeof(url));
  HttpSource src = make_source(url, 5);
  MetricBinding bindings[2];
  make_bindings(bindings);

  PollOutcome o = pollOnce(&src, bindings, 2);
  assert(o.sampleCount == 1);
  assert(o.failureCount == 1);
  assert(o.failures[0].hasMetric);
  assert(strcmp(o.failures[0].metric, "second") == 0);
  freePollOutcome(&o);
}

static void test_poll_once_reports_http_error(void) {
  char url[128];
  mock_server("500 Internal Server Error", "boom",
              0, url, sizeof(url));
  HttpSource src = make_source(url, 5);
  MetricBinding bindings[2];
  make_bindings(bindings);

  PollOutcome o = pollOnce(&src, bindings, 2);
  assert(o.sampleCount == 0);
  assert(o.failureCount == 1);
  assert(!o.failures[0].hasMetric);
  assert(strstr(o.failures[0].reason, "500") != NULL);
  freePollOutcome(&o);
}

static void test_poll_once_reports_malformed_json(void) {
  char url[128];
  mock_server("200 OK", "not json{", 0, url, sizeof(url));
  HttpSource src = make_source(url, 5);
  MetricBinding bindings[2];
  make_bindings(bindings);

  PollOutcome o = pollOnce(&src, bindings, 2);
  assert(o.sampleCount == 0);
  assert(strstr(o.failures[0].reason, "invalid json") != NULL);
  freePollOutcome(&o);
}

static void test_poll_once_reports_timeout(void) {
  char url[128];
  mock_server("200 OK", "{}", 3000, url, sizeof(url));
  HttpSource src = make_source(url, 1);
  MetricBinding bindings[2];
  make_bindings(bindings);

  PollOutcome o = pollOnce(&src, bindings, 2);
  assert(o.sampleCount == 0);
  assert(o.failureCount == 1);
  assert(!o.failures[0].hasMetric);
  freePollOutcome(&o);
}

static void test_poll_once_reports_unreachable(void) {
  // port 9 (discard) is near-certainly closed on loopback
  HttpSource src = make_source("http://127.0.0.1:9/nope.json", 2);
  MetricBinding bindings[2];
  make_bindings(bindings);

  PollOutcome o = pollOnce(&src, bindings, 2);
  assert(o.sampleCount == 0);
  assert(o.failureCount == 1);
  freePollOutcome(&o);
}

static void test_queue_push_pop_fifo(void) {
  OutcomeQueue q;
  queueInit(&q);

  PollOutcome a;
  memset(&a, 0, sizeof(a));
  snprintf(a.source, sizeof(a.source), "first");
  PollOutcome b;
  memset(&b, 0, sizeof(b));
  snprintf(b.source, sizeof(b.source), "second");

  assert(queuePush(&q, &a));
  assert(queuePush(&q, &b));

  PollOutcome out;
  assert(queueTryPop(&q, &out));
  assert(strcmp(out.source, "first") == 0);
  freePollOutcome(&out);
  assert(queueTryPop(&q, &out));
  assert(strcmp(out.source, "second") == 0);
  freePollOutcome(&out);
  assert(!queueTryPop(&q, &out));

  queueDestroy(&q);
}

int main(void) {
  mg_init_library(MG_FEATURES_DEFAULT | MG_FEATURES_TLS); // civetweb (SSL, sockets)
  test_resolve_path_objects_arrays_and_scalars();
  test_resolve_path_rejects_missing_and_non_numeric();
  test_backoff_delay_doubles_and_caps();
  test_poll_once_extracts_bound_metrics();
  test_poll_once_reports_partial_failure();
  test_poll_once_reports_http_error();
  test_poll_once_reports_malformed_json();
  test_poll_once_reports_timeout();
  test_poll_once_reports_unreachable();
  test_queue_push_pop_fifo();
  printf("All http tests passed\n");
  mg_exit_library();
  return 0;
}
