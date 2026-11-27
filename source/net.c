#include "net.h"

#include <3ds.h>
#include <curl/curl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOC_SIZE 0x100000

typedef struct {
  int kind, arg;
  char method[8];
  char path[160];
  char* json;
} Job;

static u32* socBuf;
static bool socOn;
static Thread worker;
static LightLock lock;
static LightEvent wake;
static volatile bool quit;
static char base[96] = "https://social.controlmole.app";
static char token[96];

static Job jobs[NET_QUEUE];
static int jobHead, jobCount;
static NetReply replies[NET_QUEUE];
static int repHead, repCount;
static volatile bool running;

void netSetBase(const char* b) {
  LightLock_Lock(&lock);
  snprintf(base, sizeof base, "%s", b);
  int n = strlen(base);
  while (n && base[n - 1] == '/') base[--n] = 0;
  LightLock_Unlock(&lock);
}

void netSetToken(const char* t) {
  LightLock_Lock(&lock);
  snprintf(token, sizeof token, "%s", t ? t : "");
  LightLock_Unlock(&lock);
}

typedef struct {
  char* data;
  size_t len;
} Buf;

static size_t gather(char* p, size_t size, size_t n, void* user) {
  Buf* b = user;
  size_t add = size * n;
  if (b->len + add > 256 * 1024) return 0;  // nothing we ask for is this big
  char* d = realloc(b->data, b->len + add + 1);
  if (!d) return 0;
  memcpy(d + b->len, p, add);
  b->data = d, b->len += add, d[b->len] = 0;
  return add;
}

static void run(const Job* j, NetReply* r) {
  char url[300], auth[128];
  LightLock_Lock(&lock);
  snprintf(url, sizeof url, "%s%s", base, j->path);
  snprintf(auth, sizeof auth, "Authorization: Bearer %s", token);
  LightLock_Unlock(&lock);

  r->kind = j->kind, r->arg = j->arg, r->status = 0, r->body = NULL;
  CURL* c = curl_easy_init();
  if (!c) return;
  Buf b = {0};
  struct curl_slist* h = NULL;
  h = curl_slist_append(h, "Content-Type: application/json");
  h = curl_slist_append(h, "Accept: application/json");
  h = curl_slist_append(h, auth);
  curl_easy_setopt(c, CURLOPT_URL, url);
  curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, j->method);
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
  curl_easy_setopt(c, CURLOPT_USERAGENT, "ControlMole-3DS");
  curl_easy_setopt(c, CURLOPT_CAINFO, "romfs:/cacert.pem");
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, gather);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
  if (j->json) curl_easy_setopt(c, CURLOPT_POSTFIELDS, j->json);
  else if (strcmp(j->method, "GET")) curl_easy_setopt(c, CURLOPT_POSTFIELDS, "");
  if (curl_easy_perform(c) == CURLE_OK) {
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    r->status = (int)code;
    r->body = b.data, b.data = NULL;
  }
  free(b.data);
  curl_slist_free_all(h);
  curl_easy_cleanup(c);
}

static void loop(void* unused) {
  while (!quit) {
    LightEvent_Wait(&wake);
    for (;;) {
      Job j;
      LightLock_Lock(&lock);
      bool have = jobCount > 0 && repCount < NET_QUEUE;
      if (have) {
        j = jobs[jobHead];
        jobHead = (jobHead + 1) % NET_QUEUE, jobCount--;
        running = true;
      }
      LightLock_Unlock(&lock);
      if (!have || quit) break;
      NetReply r;
      run(&j, &r);
      free(j.json);
      LightLock_Lock(&lock);
      replies[(repHead + repCount) % NET_QUEUE] = r;
      repCount++;
      running = false;
      LightLock_Unlock(&lock);
    }
  }
}

void netInit(void) {
  LightLock_Init(&lock);
  LightEvent_Init(&wake, RESET_ONESHOT);
  socBuf = memalign(0x1000, SOC_SIZE);
  if (socBuf && R_SUCCEEDED(socInit(socBuf, SOC_SIZE))) socOn = true;
  curl_global_init(CURL_GLOBAL_DEFAULT);
  s32 prio = 0x30;
  svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
  worker = threadCreate(loop, NULL, 64 * 1024, prio + 1, -2, false);
}

void netExit(void) {
  quit = true;
  if (worker) {
    LightEvent_Signal(&wake);
    threadJoin(worker, 30ULL * 1000 * 1000 * 1000);
    threadFree(worker);
    worker = NULL;
  }
  curl_global_cleanup();
  for (; jobCount; jobCount--, jobHead = (jobHead + 1) % NET_QUEUE) free(jobs[jobHead].json);
  for (; repCount; repCount--, repHead = (repHead + 1) % NET_QUEUE) free(replies[repHead].body);
  if (socOn) socExit();
  free(socBuf);
}

bool netSend(int kind, int arg, const char* method, const char* path, const char* json) {
  if (!worker) return false;
  LightLock_Lock(&lock);
  bool ok = jobCount < NET_QUEUE;
  if (ok) {
    Job* j = &jobs[(jobHead + jobCount) % NET_QUEUE];
    j->kind = kind, j->arg = arg;
    snprintf(j->method, sizeof j->method, "%s", method);
    snprintf(j->path, sizeof j->path, "%s", path);
    j->json = json ? strdup(json) : NULL;
    jobCount++;
  }
  LightLock_Unlock(&lock);
  if (ok) LightEvent_Signal(&wake);
  return ok;
}

bool netPoll(NetReply* out) {
  LightLock_Lock(&lock);
  bool have = repCount > 0;
  if (have) {
    *out = replies[repHead];
    repHead = (repHead + 1) % NET_QUEUE, repCount--;
  }
  LightLock_Unlock(&lock);
  if (have) LightEvent_Signal(&wake);  // room again for a waiting job
  return have;
}

bool netBusy(void) {
  LightLock_Lock(&lock);
  bool b = jobCount > 0 || repCount > 0 || running;
  LightLock_Unlock(&lock);
  return b;
}
