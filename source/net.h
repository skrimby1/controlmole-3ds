// Talking to the Friends server (social.controlmole.app) from a worker
// thread, so Mole keeps moving while a request is out. One request runs at a
// time; the rest wait in a short queue and come back in order.
#pragma once
#include <stdbool.h>

#define NET_QUEUE 8

typedef struct {
  int kind;       // what the caller asked for (friends.c's Req)
  int arg;        // anything the caller wants back with it
  int status;     // HTTP status, 0 when the server couldn't be reached
  char* body;     // the reply, NUL-terminated (free() it), or NULL
} NetReply;

void netInit(void);
void netExit(void);
// The server, and the bearer token (or "" before signing up).
void netSetBase(const char* base);
void netSetToken(const char* token);
// Queues a request; [json] may be NULL. False when the queue is full.
bool netSend(int kind, int arg, const char* method, const char* path, const char* json);
// The next finished reply, if any.
bool netPoll(NetReply* out);
// Whether anything is queued or running.
bool netBusy(void);
