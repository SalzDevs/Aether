#include "source.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

int sourceSeverity(SourceStatus s) {
  switch (s) {
    case SRC_ONLINE:  return 0;
    case SRC_STALE:   return 1;
    case SRC_OFFLINE: return 2;
    case SRC_ERROR:   return 3;
  }
  return 0; // unreachable; keeps -Wall happy
}

SourceStatus worseStatus(SourceStatus a, SourceStatus b) {
  return sourceSeverity(b) > sourceSeverity(a) ? b : a;
}

static bool isTokenChar(unsigned char c) {
  if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
      (c >= 'a' && c <= 'z')) {
    return true;
  }
  switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
    case '+': case '-': case '.': case '^': case '_': case '`': case '|':
    case '~':
      return true;
    default:
      return false;
  }
}

bool validateHttpSource(const HttpSource* s, char* errOut, size_t errSize) {
  if (s == NULL) {
    snprintf(errOut, errSize, "source is NULL");
    return false;
  }
  if (s->id[0] == '\0') {
    snprintf(errOut, errSize, "source id must not be empty");
    return false;
  }
  if (strncmp(s->url, "http://", 7) != 0 &&
      strncmp(s->url, "https://", 8) != 0) {
    snprintf(errOut, errSize, "source '%s' has an invalid url", s->id);
    return false;
  }
  if (s->pollIntervalS == 0) {
    snprintf(errOut, errSize, "source '%s' needs pollIntervalS > 0", s->id);
    return false;
  }
  if (s->timeoutS == 0) {
    snprintf(errOut, errSize, "source '%s' needs timeoutS > 0", s->id);
    return false;
  }
  for (size_t i = 0; i < s->headerCount; i++) {
    const char* name = s->headerNames[i];
    const char* value = s->headerValues[i];
    if (name[0] == '\0') {
      snprintf(errOut, errSize, "source '%s' has an empty header name", s->id);
      return false;
    }
    for (const char* p = name; *p != '\0'; p++) {
      if (!isTokenChar((unsigned char)*p)) {
        snprintf(errOut, errSize, "source '%s' has an invalid header name: %s",
                 s->id, name);
        return false;
      }
    }
    for (const char* p = value; *p != '\0'; p++) {
      if (*p == '\r' || *p == '\n') {
        snprintf(errOut, errSize, "source '%s' has an invalid header value for %s",
                 s->id, name);
        return false;
      }
    }
  }
  return true;
}

uint64_t unixSecs(void) {
  time_t t = time(NULL);
  return t < 0 ? 0 : (uint64_t)t;
}
