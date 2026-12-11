#include <algorithm>
#include <cassert>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../../stage10_websocket_terminal/chat_network.cpp"
extern "C" {
#include "../../cpm/dcc_io_adapter/host/PortDrivers/environment_io.h"
}

static unsigned test_locks, test_writes, test_flushes, test_aborts, test_frees;
static size_t test_credited;
static bool test_allocate = true, test_aton = true;
static uint8_t test_env_error;
static uint64_t test_now;
static err_t test_write_result = ERR_OK, test_flush_result = ERR_OK;
static err_t test_connect_result = ERR_OK;
static std::string test_wire, test_host;
static uint16_t test_port;
static altcp_pcb test_pcb;
static std::map<std::string, std::string> test_env = {
    {"CHAT_SERVER_IP", "192.168.1.26"},
};

void cyw43_arch_lwip_begin() { assert(test_locks++ == 0); }
void cyw43_arch_lwip_end() { assert(test_locks-- == 1); }
uint64_t time_us_64() { return test_now; }
absolute_time_t make_timeout_time_ms(uint32_t ms) { return test_now + ms * 1000ull; }
bool time_reached(absolute_time_t t) { return test_now >= t; }
int environment_io_load_status() { return (int8_t)test_env_error; }
bool environment_io_get(const char *key, char *out, size_t capacity) {
  auto found = test_env.find(key);
  if (found == test_env.end()) { out[0] = '\0'; return false; }
  assert(found->second.size() < capacity);
  strcpy(out, found->second.c_str());
  return true;
}
int ipaddr_aton(const char *text, ip_addr_t *ip) {
  test_host = text;
  ip->address = 1;
  return test_aton;
}
altcp_pcb *altcp_tcp_new_ip_type(u8_t type) {
  assert(test_locks && type == IPADDR_TYPE_V4);
  test_pcb = {};
  return test_allocate ? &test_pcb : nullptr;
}
void altcp_arg(altcp_pcb *p, void *arg) { p->arg = arg; }
void altcp_recv(altcp_pcb *p, err_t (*fn)(void *, altcp_pcb *, pbuf *, err_t)) { p->recv = fn; }
void altcp_err(altcp_pcb *p, void (*fn)(void *, err_t)) { p->error = fn; }
void altcp_sent(altcp_pcb *p, err_t (*fn)(void *, altcp_pcb *, u16_t)) { p->sent = fn; }
void altcp_poll(altcp_pcb *p, err_t (*fn)(void *, altcp_pcb *), u8_t) { p->poll = fn; }
void altcp_abort(altcp_pcb *p) {
  assert(test_locks && p == &test_pcb && !p->arg && !p->recv && !p->error &&
         !p->sent && !p->poll);
  ++test_aborts;
}
err_t altcp_connect(altcp_pcb *p, const ip_addr_t *, u16_t port,
                    err_t (*fn)(void *, altcp_pcb *, err_t)) {
  assert(test_locks && p == &test_pcb);
  test_port = port;
  p->connected = fn;
  return test_connect_result;
}
err_t altcp_write(altcp_pcb *, const void *data, u16_t n, u8_t flags) {
  assert(test_locks && n <= WORK_BYTES && flags == TCP_WRITE_FLAG_COPY);
  ++test_writes;
  if (test_write_result == ERR_OK)
    test_wire.append(static_cast<const char *>(data), n);
  return test_write_result;
}
err_t altcp_output(altcp_pcb *) { assert(test_locks); ++test_flushes; return test_flush_result; }
void altcp_recved(altcp_pcb *, u16_t n) { assert(test_locks); test_credited += n; }
u16_t pbuf_copy_partial(const pbuf *p, void *dst, u16_t n, u16_t offset) {
  assert(offset + n <= p->tot_len);
  auto *out = static_cast<char *>(dst);
  size_t remaining = n;
  for (; p && remaining; p = p->next) {
    size_t length = p->tot_len - (p->next ? p->next->tot_len : 0);
    if (offset >= length) { offset -= length; continue; }
    size_t take = std::min(remaining, length - offset);
    memcpy(out, static_cast<const char *>(p->payload) + offset, take);
    out += take; remaining -= take; offset = 0;
  }
  assert(!remaining);
  return n;
}
u8_t pbuf_free(pbuf *p) {
  assert(test_locks);
  u8_t n = 0;
  for (; p; p = p->next) { ++test_frees; ++n; }
  return n;
}
void pbuf_cat(pbuf *head, pbuf *tail) {
  assert(test_locks && head && tail);
  for (;;) {
    head->tot_len += tail->tot_len;
    if (!head->next) { head->next = tail; break; }
    head = head->next;
  }
}
pbuf *pbuf_free_header(pbuf *p, u16_t n) {
  assert(test_locks && n <= p->tot_len);
  while (p && n) {
    size_t length = p->tot_len - (p->next ? p->next->tot_len : 0);
    if (n < length) {
      p->payload = static_cast<const char *>(p->payload) + n;
      p->tot_len -= n;
      return p;
    }
    n -= length;
    pbuf *next = p->next;
    p->next = nullptr;
    pbuf_free(p);
    p = next;
  }
  return p;
}
static io_service_result_t test_reply;
static void operation(uint8_t op, const std::string &data = {}) {
  std::vector<uint8_t> request(1, op);
  request.insert(request.end(), data.begin(), data.end());
  test_reply = {};
  assert(z80_chat_service(request.data(), request.size(), &test_reply) == IO_SERVICE_OK);
}
static void service() { z80_chat_network_service(true, 7); }
static std::string drain() {
  std::string text;
  for (;;) {
    operation(5, std::string("\0\1", 2));
    size_t n = test_reply.data[1] | (static_cast<size_t>(test_reply.data[2]) << 8);
    assert(test_reply.length == n + 3 && n <= 256);
    text.append(reinterpret_cast<char *>(test_reply.data + 3), n);
    if (!n) break;
  }
  return text;
}
static void request(const std::string &json = "{\"stream\":true}") {
  operation(2);
  operation(0);
  operation(1, json);
  test_wire.clear();
  operation(3);
}
static void handshake() {
  cyw43_arch_lwip_begin();
  assert(test_pcb.connected(test_pcb.arg, &test_pcb, ERR_OK) == ERR_OK);
  cyw43_arch_lwip_end();
  service();
}
static err_t receive_buffer(pbuf *p) {
  cyw43_arch_lwip_begin();
  err_t result = test_pcb.recv(test_pcb.arg, &test_pcb, p, ERR_OK);
  cyw43_arch_lwip_end();
  return result;
}
static void fragment(const std::string &text) {
  pbuf p = {text.data(), static_cast<u16_t>(text.size())};
  assert(receive_buffer(&p) == ERR_OK);
  for (unsigned i = 0; pending && i < 100; ++i) service();
  assert(!pending);
}
static void expect_error(const char *text) {
  service();
  assert(!z80_chat_active() && !client && !pending);
  assert(drain().find(text) != std::string::npos);
  assert(test_reply.data[0] == Z80_CHAT_FAILED);
}
static const std::string test_headers =
    "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n";
static std::string event(const std::string &text) {
  return "data: {\"choices\":[{\"delta\":{\"content\":\"" + text + "\"}}]}\n\n";
}

int main() {
  service();
  request(std::string(8191, 'x'));
  assert(test_host == "192.168.1.26" && test_port == 11434);
  test_write_result = ERR_MEM;
  handshake();
  assert(test_wire.empty() && test_writes == 1);
  test_write_result = ERR_OK;
  test_flush_result = ERR_MEM;
  for (unsigned i = 0; i < 30; ++i) {
    size_t previous = test_wire.size();
    unsigned writes_before = test_writes;
    service();
    assert(test_wire.size() - previous <= WORK_BYTES && test_writes - writes_before <= 1);
  }
  size_t separator = test_wire.find("\r\n\r\n");
  assert(separator != std::string::npos);
  assert(test_wire.substr(separator + 4) == std::string(8191, 'x'));
  assert(test_wire.find("Content-Length: 8191\r\n") != std::string::npos);
  assert(test_wire.find("POST /v1/chat/completions HTTP/1.1\r\n"
                        "Host: 192.168.1.26:11434\r\n") == 0);
  assert(test_wire.find("Authorization") == std::string::npos);
  size_t accepted = test_wire.size();
  service();
  assert(test_wire.size() == accepted && test_flushes > 30);
  test_flush_result = ERR_OK;
  fragment(test_headers.substr(0, 20));
  fragment(test_headers.substr(20) + event("Hello\\n"));
  assert(drain() == "Hello\n");
  fragment("data: [DONE]\n\n");
  assert(!z80_chat_active() && !client && test_locks == 0);
  assert(drain().empty() && test_reply.data[0] == Z80_CHAT_EOF);

  /* Stop consuming CP/M output while more chains arrive: every chain is
   * accepted and queued, credit returns only as bytes are consumed and
   * nothing is lost. */
  request();
  handshake();
  fragment(test_headers);
  for (unsigned i = 0; i < 4; ++i) fragment(event(std::string(1000, 'a')));
  std::string fifth = event(std::string(1000, 'b'));
  std::string sixth = event("last") + "data: [DONE]\n\n";
  pbuf p1 = {fifth.data(), static_cast<u16_t>(fifth.size())};
  pbuf p2 = {sixth.data(), static_cast<u16_t>(sixth.size())};
  assert(receive_buffer(&p1) == ERR_OK);
  for (unsigned i = 0; i < 5; ++i) service();
  assert(pending);
  assert(receive_buffer(&p2) == ERR_OK);
  receive_buffer(nullptr);
  size_t credit = test_credited;
  for (unsigned i = 0; i < 5; ++i) service();
  assert(test_credited == credit && z80_chat_active());
  std::string text;
  for (unsigned i = 0; i < 100 && z80_chat_active(); ++i) { text += drain(); service(); }
  text += drain();
  assert(text == std::string(4000, 'a') + std::string(1000, 'b') + "last");
  assert(!z80_chat_active() && !client && !pending);

  request();
  handshake();
  fragment(test_headers);
  fragment(event(std::string(2048, 'x')));
  fragment(event(std::string(2048, 'y')));
  test_now += 120000 * 1000ull;
  service();
  text = drain();
  assert(text.find(std::string(2048, 'x') + std::string(2048, 'y')) == 0);
  assert(text.substr(4096) == "\nChat: Ollama server timed out (120 seconds)\n");
  assert(test_reply.data[0] == Z80_CHAT_FAILED);
  assert(!z80_chat_active() && !client);

  request();
  handshake();
  fragment(test_headers + event("partial"));
  receive_buffer(nullptr);
  expect_error("closed before [DONE]");
  request();
  handshake();
  fragment("HTTP/1.1 404 Not Found\r\n\r\n");
  assert(drain().find("Model not found on the Ollama server") != std::string::npos && !client);

  test_aton = false;
  request();
  expect_error("Cannot start HTTP request");
  test_aton = true;
  test_connect_result = ERR_ABRT;
  request();
  expect_error("connection start failed");
  test_connect_result = ERR_OK;
  request();
  cyw43_arch_lwip_begin();
  test_pcb.connected(test_pcb.arg, &test_pcb, ERR_ABRT);
  cyw43_arch_lwip_end();
  expect_error("Cannot connect to the Ollama server");
  request();
  test_write_result = ERR_ABRT;
  handshake();
  expect_error("request write failed");
  test_write_result = ERR_OK;
  request();
  test_flush_result = ERR_ABRT;
  handshake();
  expect_error("request flush failed");
  test_flush_result = ERR_OK;
  request();
  handshake();
  fragment(std::string(RECEIVE_MAX + 1, 'x'));
  expect_error("exceeds 32768");
  request();
  handshake();
  fragment(test_headers);
  size_t credited_before = test_credited;
  std::string padding(RECEIVE_MAX, '\n');
  pbuf padding_pbuf = {padding.data(), static_cast<u16_t>(padding.size())};
  assert(receive_buffer(&padding_pbuf) == ERR_OK && test_credited == credited_before);
  service();
  assert(test_credited - credited_before == WORK_BYTES && pending);
  for (unsigned i = 1; i < RECEIVE_MAX / WORK_BYTES; ++i) service();
  assert(!pending);
  assert(test_credited - credited_before == RECEIVE_MAX && z80_chat_active());
  fragment("data: [DONE]\n\n");
  assert(!z80_chat_active() && !client);
  request();
  handshake();
  std::string final_response = test_headers + event("before FIN") + "data: [DONE]\n\n";
  pbuf final_pbuf = {final_response.data(), static_cast<u16_t>(final_response.size())};
  receive_buffer(&final_pbuf);
  receive_buffer(nullptr);
  service();
  assert(!z80_chat_active() && drain() == "before FIN" && !client);

  request();
  handshake();
  z80_chat_network_service(false, 8);
  assert(!z80_chat_active() && !client && drain().find("disconnected") != std::string::npos);
  service();
  test_allocate = false;
  request();
  expect_error("allocation failed");
  test_allocate = true;
  request();
  handshake();
  auto old_error = test_pcb.error;
  void *old_arg = test_pcb.arg;
  cyw43_arch_lwip_begin();
  old_error(old_arg, ERR_ABRT);  // lwIP has already freed the PCB.
  cyw43_arch_lwip_end();
  unsigned aborts_before = test_aborts;
  expect_error("Cannot connect to the Ollama server");
  assert(test_aborts == aborts_before);
  request();
  cyw43_arch_lwip_begin();
  old_error(old_arg, ERR_ABRT);
  cyw43_arch_lwip_end();
  assert(client);
  operation(2);

  test_env.erase("CHAT_SERVER_IP");
  request();
  expect_error("Set the Ollama server");
  for (const char *ip : {"ollama.local", "192.168.1", "192.168.1.256", "1.2.3.4 "}) {
    test_env["CHAT_SERVER_IP"] = ip;
    request();
    expect_error("Invalid CHAT_SERVER_IP");
  }
  test_env_error = 254;
  request();
  expect_error("Cannot read CHAT ENV");
  test_env_error = 0;
  test_env["CHAT_SERVER_IP"] = "192.168.1.26";
  request();
  handshake();
  fragment(test_headers + event(std::string(1000, 'x')));
  operation(0);
  assert(!z80_chat_active() && !client);
  operation(2);
  assert(drain().empty());
  operation(1, "{}");
  operation(3);
  assert(z80_chat_active());
  operation(2);
  assert(test_locks == 0);

  /* A failed turn ends FAILED, not EOF, so CHATC11 keeps it out of history;
   * the next turn starts clean. */
  z80_chat_network_poll(false, 7);
  request();
  assert(drain() == "\nChat: Wi-Fi unavailable\n");
  assert(test_reply.data[0] == Z80_CHAT_FAILED);
  operation(2);
  operation(4);
  assert(test_reply.data[0] == Z80_CHAT_EOF);
  z80_chat_network_poll(true, 7);

  /* Model listing: HTTP/1.0 GET, streamed id parse, READY on server close. */
  test_wire.clear();
  z80_chat_models_start("10.0.0.5");
  assert(z80_chat_active() && z80_chat_models_state() == Z80_CHAT_MODELS_WAITING);
  assert(test_host == "10.0.0.5" && test_port == 11434);
  handshake();
  service();
  assert(test_wire == "GET /v1/models HTTP/1.0\r\nHost: 10.0.0.5:11434\r\n"
                      "Accept-Encoding: identity\r\n\r\n");
  operation(2);  // CHATC11 response reset must not cancel the fetch.
  operation(1, "{}");
  operation(3);
  assert(drain().find("listing models") != std::string::npos);
  assert(test_reply.data[0] == Z80_CHAT_FAILED);
  std::string list = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n"
      "{\"object\":\"list\",\"data\":[{\"id\":\"llama3.2:latest\",\"object\":\"model\"},"
      "{\"id\":\"bad\\\"name\"},{\"id\":\"" + std::string(65, 'n') + "\"},"
      "{\"id\":\"qwen3:8b\"}]}";
  fragment(list.substr(0, 9));
  fragment(list.substr(9, 50));
  fragment(list.substr(59));
  assert(z80_chat_active());
  receive_buffer(nullptr);
  service();
  assert(!z80_chat_active() && !client);
  assert(z80_chat_models_state() == Z80_CHAT_MODELS_READY);
  assert(z80_chat_model_count() == 2 && !z80_chat_models_truncated());
  assert(std::string(z80_chat_model(0)) == "llama3.2:latest");
  assert(std::string(z80_chat_model(1)) == "qwen3:8b" && !z80_chat_model(2));

  std::string many = "HTTP/1.0 200 OK\r\n\r\n{\"data\":[";
  for (unsigned i = 0; i < Z80_CHAT_MODELS_MAX + 2; ++i)
    many += "{\"id\":\"m" + std::to_string(i) + "\"},";
  z80_chat_models_start("10.0.0.5");
  handshake();
  fragment(many + "]}");
  receive_buffer(nullptr);
  service();
  assert(z80_chat_models_state() == Z80_CHAT_MODELS_READY);
  assert(z80_chat_model_count() == Z80_CHAT_MODELS_MAX && z80_chat_models_truncated());

  z80_chat_models_start("10.0.0.5");
  handshake();
  fragment("HTTP/1.1 404 Not Found\r\n\r\n");
  assert(z80_chat_models_state() == Z80_CHAT_MODELS_FAILED && !z80_chat_active());
  assert(std::string(z80_chat_models_error()) == "Ollama server replied HTTP 404");
  service();
  assert(!client);

  z80_chat_models_start("10.0.0.5");
  handshake();
  fragment("HTTP/1.1 200 OK\r\n");
  receive_buffer(nullptr);
  service();
  assert(std::string(z80_chat_models_error()) == "Invalid model list reply");

  z80_chat_models_start("10.0.0.5");
  test_now += 10000 * 1000ull;
  service();
  assert(std::string(z80_chat_models_error()) == "Ollama server timed out (10 seconds)");
  assert(!client);

  z80_chat_models_start("10.0.0.5");
  z80_chat_models_cancel();
  assert(!z80_chat_active() && z80_chat_models_state() == Z80_CHAT_MODELS_IDLE);
  service();
  assert(!client);
  z80_chat_models_start("10.0.0.256");
  assert(std::string(z80_chat_models_error()) == "Invalid IPv4 address");
  z80_chat_network_poll(false, 7);
  z80_chat_models_start("10.0.0.5");
  assert(std::string(z80_chat_models_error()) == "Wi-Fi unavailable");
  z80_chat_network_poll(true, 7);
  request();
  z80_chat_models_start("10.0.0.5");
  assert(std::string(z80_chat_models_error()) == "A chat request is running; try again");
  operation(2);
  z80_chat_models_start("10.0.0.5");
  z80_chat_network_poll(true, 8);
  assert(z80_chat_models_state() == Z80_CHAT_MODELS_FAILED && !z80_chat_active());
  service();
  assert(!client && test_locks == 0);
  puts("PASS: actual Ollama CHAT worker/HTTP client, model listing, bounded writes, TCP backpressure and cancellation");
}
