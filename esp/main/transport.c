#include "lab.h"
#include "lab_config.h"
#include <ngtcp2/ngtcp2_crypto_wolfssl.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern const unsigned char ca_start[] asm("_binary_ca_crt_start");
extern const unsigned char ca_end[] asm("_binary_ca_crt_end");
Link link_state = {.fd = -1};
NetworkContext_t network;

static int would_block(int rc) {
    int err = wolfSSL_get_error(link_state.ssl, rc);
    return err == WOLFSSL_ERROR_WANT_READ || err == WOLFSSL_ERROR_WANT_WRITE;
}

void bench_close(void) {
    if (link_state.quic) quic_free();
    if (link_state.ssl) wolfSSL_free(link_state.ssl);
    if (link_state.ctx) wolfSSL_CTX_free(link_state.ctx);
    if (link_state.fd >= 0) close(link_state.fd);
    link_state = (Link){.fd = -1};
}

int bench_connect(bool quic, int64_t *elapsed) {
    Link *s = &link_state;
    network.quic = s->quic = quic;
    s->ctx = wolfSSL_CTX_new(wolfTLSv1_3_client_method());
    if (!s->ctx) return -1;
    if (quic && ngtcp2_crypto_wolfssl_configure_client_context(s->ctx)) return -1;
    wolfSSL_CTX_set_verify(s->ctx, WOLFSSL_VERIFY_PEER, NULL);
    if (wolfSSL_CTX_load_verify_buffer(s->ctx, ca_start, ca_end-ca_start, WOLFSSL_FILETYPE_PEM) != WOLFSSL_SUCCESS ||
        wolfSSL_CTX_set_cipher_list(s->ctx, "TLS13-AES128-GCM-SHA256") != WOLFSSL_SUCCESS) return -1;
    s->ssl = wolfSSL_new(s->ctx);
    if (!s->ssl || wolfSSL_check_domain_name(s->ssl,"emqx.local") != WOLFSSL_SUCCESS ||
        wolfSSL_UseSNI(s->ssl,WOLFSSL_SNI_HOST_NAME,"emqx.local",10) != WOLFSSL_SUCCESS) return -1;
    if (quic) {
        char alpn[] = "mqtt";
        if (wolfSSL_UseALPN(s->ssl, alpn, 4, WOLFSSL_ALPN_FAILED_ON_MISMATCH) != WOLFSSL_SUCCESS) return -1;
    }
    wolfSSL_set_connect_state(s->ssl);
    s->peer = (struct sockaddr_in){.sin_family=AF_INET, .sin_port=htons(quic?14567:8883)};
    inet_pton(AF_INET, LAB_BROKER, &s->peer.sin_addr);
    int64_t start = NOW();
    s->fd = socket(AF_INET,quic?SOCK_DGRAM:SOCK_STREAM,0);
    if (s->fd<0 || fcntl(s->fd,F_SETFL,O_NONBLOCK)<0) return -1;
    if (connect(s->fd,(struct sockaddr *)&s->peer,sizeof(s->peer))<0) {
        if (quic || errno != EINPROGRESS) return -1;
        fd_set wf; FD_ZERO(&wf); FD_SET(s->fd,&wf);
        struct timeval timeout={.tv_sec=10};
        int n=select(s->fd+1,NULL,&wf,NULL,&timeout);
        int err=0; socklen_t len=sizeof(err);
        if (n==0) return -2;
        if (n<0 || getsockopt(s->fd,SOL_SOCKET,SO_ERROR,&err,&len) || err) return -1;
    }
    if (quic) {
        if (quic_init()) return -1;
    } else if (wolfSSL_set_fd(s->ssl,s->fd) != WOLFSSL_SUCCESS) return -1;
    while (!s->handshake_end) {
        if (NOW()-start >= TIMEOUT_US) return -2;
        if (quic) {
            if (quic_pump()) return -1;
        } else {
            int rc=wolfSSL_connect(s->ssl);
            if (rc==WOLFSSL_SUCCESS) s->handshake_end=NOW();
            else if (!would_block(rc)) return -1;
        }
        if (!s->handshake_end) vTaskDelay(1);
    }
    *elapsed=s->handshake_end-start;
    if (quic) {
        const unsigned char *proto=NULL; unsigned int len=0;
        wolfSSL_get0_alpn_selected(s->ssl,&proto,&len);
        if (len!=4 || memcmp(proto,"mqtt",4)) return -1;
    }
    return 0;
}

int bench_pump(void) { return network.quic ? quic_pump() : 0; }

int32_t bench_send(NetworkContext_t *ctx,const void *buf,size_t len) {
    if (ctx->quic) return quic_put(buf,len);
    int n=wolfSSL_write(link_state.ssl,buf,len);
    return n>0 ? n : (would_block(n)?0:-1);
}
int32_t bench_recv(NetworkContext_t *ctx,void *buf,size_t len) {
    if (ctx->quic) return quic_get(buf,len);
    int n=wolfSSL_read(link_state.ssl,buf,len);
    return n>0 ? n : (would_block(n)?0:-1);
}
