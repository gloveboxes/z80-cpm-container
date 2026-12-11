#include "chat.h"
#include "chat_stream.h"
#include "ipv4_address.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cpm/dcc_io_adapter/host/PortDrivers/environment_io.h"

enum { CHAT_TIMEOUT_MS = 120000, MODELS_TIMEOUT_MS = 10000 };
enum { LIST_STATUS, LIST_HEADERS, LIST_BODY, LIST_NAME };

static z80_chat_start_t start_request;
static void (*cancel_request)(void);
static z80_chat_stream_t stream;
static char request[Z80_CHAT_REQUEST_MAX];
static char header[256], address[16];
static uint8_t response[Z80_CHAT_RESPONSE_BYTES];
static size_t request_length, head, tail, count, error_position;
static bool active, models_active, online;
static uint32_t network_generation;
static char error_text[160];

static z80_chat_models_state_t models_state;
static char models[Z80_CHAT_MODELS_MAX][Z80_CHAT_MODEL_NAME_MAX + 1];
static size_t model_count;
static bool truncated;
static char models_error[96];
static struct {
  unsigned phase;
  size_t length, match;
  bool skip;
  char status[16];
  char name[Z80_CHAT_MODEL_NAME_MAX + 1];
} list;

static void clear_response(void) {
  head = tail = count = error_position = 0;
  error_text[0] = '\0';
}

static void models_fail(const char *message) {
  snprintf(models_error, sizeof(models_error), "%s", message);
  models_state = Z80_CHAT_MODELS_FAILED;
  models_active = false;
}

static void chat_fail(const char *message) {
  if (!error_text[0]) {
    snprintf(error_text, sizeof(error_text), "\nChat: %s\n", message);
    printf("[chat] %s\n", message);
  }
  active = false;
}

void z80_chat_error(const char *message) {
  if (models_active)
    models_fail(message);
  else
    chat_fail(message);
}

static bool emit(uint8_t byte) {
  if (count == sizeof(response))
    return false;
  response[head] = byte;
  head = (head + 1) % sizeof(response);
  ++count;
  return true;
}

bool z80_chat_active(void) { return active || models_active; }

/* Streams the Ollama /v1/models list {"data":[{"id":"name",...},...]} without
 * buffering the body, so any number of installed models fits. */
static void list_feed(const uint8_t *data, size_t length) {
  static const char key[] = "\"id\":\"";
  for (size_t i = 0; i < length && models_active; ++i) {
    char c = (char)data[i];
    if (list.phase == LIST_STATUS) {
      if (c == '\n') {
        if (strncmp(list.status, "HTTP/1.", 7) ||
            strncmp(list.status + 8, " 200", 4)) {
          char message[64];
          snprintf(message, sizeof(message), "Ollama server replied HTTP %.3s",
                   list.status + 9);
          models_fail(message);
        }
        list.phase = LIST_HEADERS;
        list.length = 0;
      } else if (c != '\r' && list.length < sizeof(list.status) - 1) {
        list.status[list.length++] = c;
      }
    } else if (list.phase == LIST_HEADERS) {
      if (c == '\n') {
        if (!list.length)
          list.phase = LIST_BODY;
        list.length = 0;
      } else if (c != '\r') {
        ++list.length;
      }
    } else if (list.phase == LIST_BODY) {
      list.match = c == key[list.match] ? list.match + 1 : c == '"';
      if (list.match == sizeof(key) - 1) {
        list.phase = LIST_NAME;
        list.length = list.match = 0;
        list.skip = false;
      }
    } else if (c != '"') {
      if (c == '\\' || (unsigned char)c <= ' ' ||
          list.length == Z80_CHAT_MODEL_NAME_MAX)
        list.skip = true;
      else
        list.name[list.length++] = c;
    } else {
      if (!list.skip && list.length) {
        if (model_count < Z80_CHAT_MODELS_MAX) {
          memcpy(models[model_count], list.name, list.length);
          models[model_count++][list.length] = '\0';
        } else {
          truncated = true;
        }
      }
      list.phase = LIST_BODY;
    }
  }
}

size_t z80_chat_receive(const uint8_t *data, size_t length) {
  if (models_active) {
    list_feed(data, length);
    return length;
  }
  if (!active)
    return 0;
  size_t consumed = z80_chat_stream_feed(&stream, data, length, emit);
  if (stream.error)
    z80_chat_error(stream.error);
  else if (stream.done)
    active = false;
  return consumed;
}

void z80_chat_closed(void) {
  if (models_active) {
    if (list.phase == LIST_BODY) {
      models_active = false;
      models_state = Z80_CHAT_MODELS_READY;
    } else {
      models_fail("Invalid model list reply");
    }
  } else if (active) {
    z80_chat_error("Chat stream closed before [DONE]");
  }
}

void z80_chat_network_poll(bool connected, uint32_t generation) {
  if (z80_chat_active() && (!connected || generation != network_generation)) {
    cancel_request();
    z80_chat_error("Network disconnected or reconfigured");
  }
  online = connected;
  network_generation = generation;
  z80_chat_receive(NULL, 0);
}

void z80_chat_init(z80_chat_start_t start, void (*cancel)(void)) {
  start_request = start;
  cancel_request = cancel;
}

void z80_chat_models_start(const char *server) {
  memset(&list, 0, sizeof(list));
  model_count = 0;
  truncated = false;
  models_active = false;
  models_state = Z80_CHAT_MODELS_WAITING;
  if (!start_request)
    models_fail("Chat network unavailable");
  else if (active)
    models_fail("A chat request is running; try again");
  else if (!online)
    models_fail("Wi-Fi unavailable");
  else if (!z80_valid_ipv4(server))
    models_fail("Invalid IPv4 address");
  if (models_state == Z80_CHAT_MODELS_FAILED)
    return;
  strcpy(address, server);
  /* HTTP/1.0: the server closes after an unchunked body. */
  int used = snprintf(header, sizeof(header),
                      "GET /v1/models HTTP/1.0\r\nHost: %s:%u\r\n"
                      "Accept-Encoding: identity\r\n\r\n",
                      address, (unsigned)Z80_CHAT_PORT);
  models_active = true;
  if (!start_request(address, header, (size_t)used, NULL, 0,
                     MODELS_TIMEOUT_MS))
    models_fail("Cannot start HTTP request");
}

void z80_chat_models_cancel(void) {
  if (models_active)
    cancel_request();
  models_active = false;
  models_state = Z80_CHAT_MODELS_IDLE;
}

z80_chat_models_state_t z80_chat_models_state(void) { return models_state; }
size_t z80_chat_model_count(void) { return model_count; }
const char *z80_chat_model(size_t index) {
  return index < model_count ? models[index] : NULL;
}
bool z80_chat_models_truncated(void) { return truncated; }
const char *z80_chat_models_error(void) { return models_error; }

static bool load_address(void) {
  char text[256];
  if (environment_io_load_status() != 0) {
    z80_chat_error("Cannot read CHAT ENV settings");
    return false;
  }
  if (!environment_io_get("CHAT_SERVER_IP", text, sizeof(text)) || !text[0]) {
    z80_chat_error("Set the Ollama server: Ctrl-] c, then 3");
    return false;
  }
  if (!z80_valid_ipv4(text)) {
    z80_chat_error("Invalid CHAT_SERVER_IP; use an IPv4 address");
    return false;
  }
  strcpy(address, text);
  return true;
}

static uint8_t status(void) {
  if (count || error_text[error_position])
    return Z80_CHAT_DATA_READY;
  if (active)
    return Z80_CHAT_WAITING;
  return error_text[0] ? Z80_CHAT_FAILED : Z80_CHAT_EOF;
}

io_service_error_t z80_chat_service(const uint8_t *data, size_t length,
                                   io_service_result_t *result) {
  if (!start_request)
    return IO_SERVICE_UNAVAILABLE;
  if (!length)
    return IO_SERVICE_INVALID_LENGTH;
  uint8_t operation = data[0];
  if (operation > 5)
    return IO_SERVICE_UNKNOWN_OPERATION;
  if ((operation == 1 && length < 2) ||
      (operation == 5 ? length != 3 : operation != 1 && length != 1))
    return IO_SERVICE_INVALID_LENGTH;
  if (operation == 0) {
    /* CHATC11 resets the request before resetting the response, including
     * after its local buffer fills or its idle timeout expires. */
    if (!models_active)
      cancel_request();
    active = false;
    request_length = 0;
    request[0] = '\0';
  } else if (operation == 1) {
    if (active)
      return IO_SERVICE_BUSY_ERROR;
    if (length - 1 > sizeof(request) - 1 - request_length)
      return IO_SERVICE_CAPACITY;
    if (memchr(data + 1, 0, length - 1))
      return IO_SERVICE_INVALID_PARAMETER;
    memcpy(request + request_length, data + 1, length - 1);
    request_length += length - 1;
    request[request_length] = '\0';
  } else if (operation == 2) {
    if (!models_active)
      cancel_request();
    active = false;
    clear_response();
  } else if (operation == 3) {
    if (active)
      return IO_SERVICE_BUSY_ERROR;
    if (!request_length)
      return IO_SERVICE_INVALID_STATE;
    clear_response();
    z80_chat_stream_init(&stream);
    if (models_active)
      chat_fail("Chat setup is listing models; try again");
    else if (!online)
      z80_chat_error("Wi-Fi unavailable");
    else if (load_address()) {
      int used = snprintf(
          header, sizeof(header),
          "POST /v1/chat/completions HTTP/1.1\r\nHost: %s:%u\r\n"
          "Content-Type: application/json\r\nAccept: text/event-stream\r\n"
          "Accept-Encoding: identity\r\nConnection: close\r\n"
          "Content-Length: %u\r\n\r\n",
          address, (unsigned)Z80_CHAT_PORT, (unsigned)request_length);
      active = true;
      if (!start_request(address, header, (size_t)used, request,
                         request_length, CHAT_TIMEOUT_MS))
        z80_chat_error("Cannot start HTTP request");
    }
  } else {
    result->has_response = true;
    if (operation == 4) {
      result->data[0] = status();
      result->length = 1;
    } else {
      size_t maximum = data[1] | ((size_t)data[2] << 8);
      if (!maximum || maximum > IO_SERVICE_MAX_PAYLOAD - 3)
        return IO_SERVICE_INVALID_PARAMETER;
      size_t used = 0;
      while (used < maximum && count) {
        result->data[3 + used++] = response[tail];
        tail = (tail + 1) % sizeof(response);
        --count;
      }
      while (used < maximum && error_text[error_position])
        result->data[3 + used++] = (uint8_t)error_text[error_position++];
      result->data[0] = status();
      result->data[1] = (uint8_t)used;
      result->data[2] = (uint8_t)(used >> 8);
      result->length = used + 3;
    }
  }
  return IO_SERVICE_OK;
}
