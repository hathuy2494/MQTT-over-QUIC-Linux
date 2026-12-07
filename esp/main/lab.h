#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "esp_timer.h"
#include "core_mqtt.h"
#include <wolfssl/ssl.h>

#define CLOCK_PORT 7491
#define CONTROL_PORT 7490
#define TIMEOUT_US 10000000LL
#define MAX_MESSAGES 1000
#define PAYLOAD_SIZE 128
#define NOW() esp_timer_get_time()

struct NetworkContext { bool quic; };
typedef struct {
    int fd;
    WOLFSSL_CTX *ctx;
    WOLFSSL *ssl;
    struct sockaddr_in peer;
    int64_t handshake_end;
    bool quic;
} Link;
extern Link link_state;
extern NetworkContext_t network;
int bench_connect(bool quic, int64_t *elapsed);
int bench_pump(void);
void bench_close(void);
int32_t bench_send(NetworkContext_t *, const void *, size_t);
int32_t bench_recv(NetworkContext_t *, void *, size_t);
int quic_init(void);
int quic_pump(void);
int quic_open_stream(void);
int quic_put(const void *, size_t);
int quic_get(void *, size_t);
void quic_free(void);
int calibration(int control, const char *phase);
int emit(int fd, const char *fmt, ...) __attribute__((format(printf,2,3)));
