#ifndef Z80SBC_CHAT_H
#define Z80SBC_CHAT_H

#include "io_service.h"

/* Chat talks only to an Ollama server: plain HTTP to CHAT_SERVER_IP on
 * Z80_CHAT_PORT, using its OpenAI-compatible API. */
enum {
  Z80_CHAT_REQUEST_MAX = 8192,
  Z80_CHAT_RESPONSE_BYTES = 4096,
  Z80_CHAT_PORT = 11434,
  Z80_CHAT_MODELS_MAX = 16,
  Z80_CHAT_MODEL_NAME_MAX = 64,
  /* FAILED replaces EOF once error text is drained: the turn did not
   * complete and the text is a diagnostic, not an assistant reply. */
  Z80_CHAT_EOF = 0, Z80_CHAT_WAITING = 1, Z80_CHAT_DATA_READY = 2,
  Z80_CHAT_FAILED = 3,
};

typedef enum {
  Z80_CHAT_MODELS_IDLE,
  Z80_CHAT_MODELS_WAITING,
  Z80_CHAT_MODELS_READY,
  Z80_CHAT_MODELS_FAILED,
} z80_chat_models_state_t;

/* Transport: connect to address:Z80_CHAT_PORT, send header then body, feed
 * received bytes to z80_chat_receive, report peer close with
 * z80_chat_closed and failures with z80_chat_error. Strings stay immutable
 * until cancel or completion. */
typedef bool (*z80_chat_start_t)(const char *address, const char *header,
                                 size_t header_length, const char *body,
                                 size_t body_length, uint32_t timeout_ms);

/* Core 1 only. The existing service mailbox is the sole core-0 boundary. */
void z80_chat_init(z80_chat_start_t start, void (*cancel)(void));
io_service_error_t z80_chat_service(const uint8_t *request, size_t length,
                                   io_service_result_t *result);
size_t z80_chat_receive(const uint8_t *data, size_t length);
void z80_chat_closed(void);
bool z80_chat_active(void);
void z80_chat_error(const char *message);
void z80_chat_network_poll(bool online, uint32_t generation);
/* Stage 10 orchestration hook; implementation owns all lwIP resources. */
void z80_chat_network_service(bool online, uint32_t generation);

/* Setup wizard: lists the server's models with GET /v1/models. One request
 * (chat or model list) runs at a time. */
void z80_chat_models_start(const char *address);
void z80_chat_models_cancel(void);
z80_chat_models_state_t z80_chat_models_state(void);
size_t z80_chat_model_count(void);
const char *z80_chat_model(size_t index);
bool z80_chat_models_truncated(void);
const char *z80_chat_models_error(void);

#endif
