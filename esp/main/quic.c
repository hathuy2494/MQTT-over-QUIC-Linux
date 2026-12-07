/* Single-task ngtcp2 client. Stream bytes remain stable until acknowledged. */
#include "lab.h"
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_wolfssl.h>
#include "esp_random.h"
#include <unistd.h>
#include <errno.h>
#include <string.h>

static ngtcp2_conn *conn;
static ngtcp2_crypto_conn_ref ref;
static ngtcp2_path path;
static struct sockaddr_in local;
static int64_t stream;
static uint8_t tx[8192], rx[4096], wire[1500];
static uint64_t queued, written, acked;
static size_t buffered;

static ngtcp2_tstamp tick(void) { return (ngtcp2_tstamp)NOW()*1000; }
static ngtcp2_conn *get_conn(ngtcp2_crypto_conn_ref *r) { (void)r; return conn; }
static void random_bytes(uint8_t *p,size_t n,const ngtcp2_rand_ctx *r) { (void)r; esp_fill_random(p,n); }
static int new_id(ngtcp2_conn *c,ngtcp2_cid *id,uint8_t *token,size_t len,void *u) {
    esp_fill_random(id->data,len); id->datalen=len;
    esp_fill_random(token,NGTCP2_STATELESS_RESET_TOKENLEN); return 0;
}
static int handshake(ngtcp2_conn *c, void *u) { link_state.handshake_end=NOW(); return 0; }
static int on_ack(ngtcp2_conn *c,int64_t id,uint64_t offset,uint64_t len,void *u,void *su) {
    if(id!=stream || offset!=acked) return NGTCP2_ERR_CALLBACK_FAILURE;
    acked+=len; return 0;
}
static int on_data(ngtcp2_conn *c,uint32_t flags,int64_t id,uint64_t off,const uint8_t *data,size_t len,void *u,void *su) {
    if(id!=stream || len>sizeof(rx)-buffered || (flags & NGTCP2_STREAM_DATA_FLAG_FIN)) return NGTCP2_ERR_CALLBACK_FAILURE;
    if(len) memcpy(rx+buffered,data,len);
    buffered+=len; return 0;
}
int quic_init(void) {
    Link *s=&link_state;
    socklen_t len=sizeof(local);
    if(getsockname(s->fd,(struct sockaddr *)&local,&len)) return -1;
    path=(ngtcp2_path){.local={(struct sockaddr *)&local,len},.remote={(struct sockaddr *)&s->peer,sizeof(s->peer)}};
    ngtcp2_callbacks cb={
        .client_initial=ngtcp2_crypto_client_initial_cb,.recv_crypto_data=ngtcp2_crypto_recv_crypto_data_cb,
        .encrypt=ngtcp2_crypto_encrypt_cb,.decrypt=ngtcp2_crypto_decrypt_cb,.hp_mask=ngtcp2_crypto_hp_mask_cb,
        .recv_retry=ngtcp2_crypto_recv_retry_cb,.handshake_completed=handshake,.recv_stream_data=on_data,
        .acked_stream_data_offset=on_ack,.rand=random_bytes,.get_new_connection_id=new_id,
        .update_key=ngtcp2_crypto_update_key_cb,.delete_crypto_aead_ctx=ngtcp2_crypto_delete_crypto_aead_ctx_cb,
        .delete_crypto_cipher_ctx=ngtcp2_crypto_delete_crypto_cipher_ctx_cb,.get_path_challenge_data=ngtcp2_crypto_get_path_challenge_data_cb,
        .version_negotiation=ngtcp2_crypto_version_negotiation_cb
    };
    ngtcp2_settings settings;
    ngtcp2_settings_default(&settings);
    settings.initial_ts=tick();
    settings.max_tx_udp_payload_size=1200;
    ngtcp2_transport_params params;
    ngtcp2_transport_params_default(&params);
    params.max_udp_payload_size=sizeof(wire);
    params.initial_max_stream_data_bidi_local=sizeof(rx);
    params.initial_max_data=sizeof(rx);
    ngtcp2_cid src={.datalen=8},dst={.datalen=NGTCP2_MIN_INITIAL_DCIDLEN};
    esp_fill_random(src.data,src.datalen); esp_fill_random(dst.data,dst.datalen);
    if(ngtcp2_conn_client_new(&conn,&dst,&src,&path,NGTCP2_PROTO_VER_V1,&cb,&settings,&params,NULL,NULL)) return -1;
    ref=(ngtcp2_crypto_conn_ref){.get_conn=get_conn};
    wolfSSL_set_app_data(s->ssl,&ref);
    ngtcp2_conn_set_tls_native_handle(conn,s->ssl);
    stream=-1; queued=written=acked=0; buffered=0;
    return 0;
}
int quic_open_stream(void) { return ngtcp2_conn_open_bidi_stream(conn,&stream,NULL); }

int quic_pump(void) {
    for(int i=0;i<16;i++) {
        int n=recv(link_state.fd,wire,sizeof(wire),MSG_DONTWAIT);
        if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) break;
        if(n<=0 || ngtcp2_conn_read_pkt(conn,&path,NULL,wire,n,tick())) return -1;
    }
    if(ngtcp2_conn_get_expiry(conn)<=tick() && ngtcp2_conn_handle_expiry(conn,tick())) return -1;
    for(int i=0;i<8;i++) {
        size_t pos=written%sizeof(tx);
        size_t len=queued-written;
        if(len>sizeof(tx)-pos) len=sizeof(tx)-pos;
        ngtcp2_ssize used=-1;
        ngtcp2_tstamp t=tick();
        ngtcp2_ssize n=ngtcp2_conn_write_stream(conn,NULL,NULL,wire,1200,&used,0,len?stream:-1,tx+pos,len,t);
        if(n==NGTCP2_ERR_STREAM_DATA_BLOCKED) n=ngtcp2_conn_write_pkt(conn,NULL,NULL,wire,1200,t);
        if(n<0) return -1;
        if(!n) break;
        if(send(link_state.fd,wire,n,0)!=n) return -1;
        if(used>0) written+=used;
        ngtcp2_conn_update_pkt_tx_time(conn,t);
    }
    return 0;
}
int quic_put(const void *data,size_t len) {
    if(quic_pump()) return -1;
    size_t room=sizeof(tx)-(queued-acked),pos=queued%sizeof(tx);
    if(len>room) len=room;
    if(len>sizeof(tx)-pos) len=sizeof(tx)-pos;
    memcpy(tx+pos,data,len); queued+=len;
    return quic_pump()?-1:(int)len;
}
int quic_get(void *data,size_t len) {
    if(quic_pump()) return -1;
    if(len>buffered) len=buffered;
    if(len) {
        memcpy(data,rx,len); buffered-=len; memmove(rx,rx+len,buffered);
        ngtcp2_conn_extend_max_stream_offset(conn,stream,len);
        ngtcp2_conn_extend_max_offset(conn,len);
    }
    return len;
}
void quic_free(void) {
    if(conn) {
        ngtcp2_ccerr err; ngtcp2_ccerr_default(&err);
        ngtcp2_ssize n=ngtcp2_conn_write_connection_close(conn,NULL,NULL,wire,1200,&err,tick());
        if(n>0) send(link_state.fd,wire,n,0);
        ngtcp2_conn_del(conn); conn=NULL;
    }
}
