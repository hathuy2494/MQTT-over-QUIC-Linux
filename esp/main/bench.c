#include "lab.h"
#include "lab_config.h"
#include <arpa/inet.h>
#include <unistd.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

static const char topic[]="quic4iot/espA/data";
static EventGroupHandle_t wifi;
static MQTTContext_t mqtt;
static uint8_t mqtt_buffer[2048];
static char current_run[21];
static bool subscribed;
static unsigned records,invalid,overflow;
typedef struct { int64_t time; int seq; int status; } Record;
static Record events[MAX_MESSAGES+16];

int emit(int fd,const char *fmt,...) {
    char buf[160]; va_list ap; va_start(ap,fmt);
    int n=vsnprintf(buf,sizeof(buf),fmt,ap); va_end(ap);
    if(n<0 || n>=sizeof(buf)) return -1;
    for(int pos=0;pos<n;) {
        int sent=send(fd,buf+pos,n-pos,0);
        if(sent<=0) return -1;
        pos+=sent;
    }
    return 0;
}

static void wifi_event(void *unused,esp_event_base_t base,int32_t id,void *data) {
    if(base==IP_EVENT) {
        ip_event_got_ip_t *ip=data;
        ESP_LOGI("bench","control TCP %s:%d",ip4addr_ntoa((const ip4_addr_t *)&ip->ip_info.ip),CONTROL_PORT);
        xEventGroupSetBits(wifi,1);
    } else if(id==WIFI_EVENT_STA_START || id==WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(wifi,1); esp_wifi_connect();
    }
}
static uint32_t millis(void) { return (uint32_t)(NOW()/1000); }
static void mqtt_event(MQTTContext_t *ctx,MQTTPacketInfo_t *pkt,MQTTDeserializedInfo_t *info) {
    int64_t stamp=NOW();
    if(pkt->type==MQTT_PACKET_TYPE_SUBACK && info->packetIdentifier==1) {
        uint8_t *codes; size_t count;
        subscribed=MQTT_GetSubAckStatusCodes(pkt,&codes,&count)==MQTTSuccess && count==1 && codes[0]==0;
        return;
    }
    if((pkt->type&0xf0)!=MQTT_PACKET_TYPE_PUBLISH) return;
    MQTTPublishInfo_t *p=info->pPublishInfo;
    if(!p || p->payloadLength!=PAYLOAD_SIZE || p->topicNameLength!=strlen(topic) ||
        memcmp(p->pTopicName,topic,strlen(topic))) { invalid++; return; }
    char body[PAYLOAD_SIZE+1],run[21]; unsigned seq;
    memcpy(body,p->pPayload,PAYLOAD_SIZE); body[PAYLOAD_SIZE]=0;
    if(sscanf(body,"{\"v\":1,\"run_id\":\"%20[A-Za-z0-9_]\",\"device_id\":\"espA\",\"seq\":%u",&run[0],&seq)!=2 ||
        strcmp(run,current_run) || !seq || seq>MAX_MESSAGES) { invalid++; return; }
    if(records==sizeof(events)/sizeof(events[0])) { overflow++; return; }
    events[records++]=(Record){stamp,(int)seq,0};
}

static int process(void) {
    if(bench_pump()) return -1;
    MQTTStatus_t status=MQTT_ProcessLoop(&mqtt);
    return (status==MQTTSuccess || status==MQTTNeedMoreBytes || status==MQTTNoDataAvailable)?0:-1;
}
static int start_mqtt(bool receiver) {
    if(network.quic) {
        int64_t until=NOW()+TIMEOUT_US;
        while(quic_open_stream()!=0) {
            if(NOW()>=until || bench_pump()) return -1;
            vTaskDelay(1);
        }
    }
    TransportInterface_t transport={.pNetworkContext=&network,.send=bench_send,.recv=bench_recv};
    MQTTFixedBuffer_t buffer={.pBuffer=mqtt_buffer,.size=sizeof(mqtt_buffer)};
    if(MQTT_Init(&mqtt,&transport,millis,mqtt_event,&buffer)!=MQTTSuccess) return -1;
    const char *id=receiver?"bench-esp-B":"bench-esp-A";
    MQTTConnectInfo_t ci={.cleanSession=true,.pClientIdentifier=id,.clientIdentifierLength=strlen(id),.keepAliveSeconds=30};
    bool present=false;
    if(MQTT_Connect(&mqtt,&ci,NULL,10000,&present)!=MQTTSuccess) return -1;
    if(!receiver) return 0;
    subscribed=false;
    MQTTSubscribeInfo_t sub={.qos=MQTTQoS0,.pTopicFilter=topic,.topicFilterLength=strlen(topic)};
    if(MQTT_Subscribe(&mqtt,&sub,1,1)!=MQTTSuccess) return -1;
    int64_t until=NOW()+TIMEOUT_US;
    while(!subscribed) {
        if(NOW()>=until || process()) return -1;
        vTaskDelay(1);
    }
    return 0;
}

static int publish_run(unsigned count) {
    int64_t due=NOW();
    for(unsigned i=1;i<=count;i++,due+=100000) {
        while(NOW()<due) { if(process()) return -1; vTaskDelay(1); }
        char data[PAYLOAD_SIZE+1];
        int n=snprintf(data,sizeof(data),"{\"v\":1,\"run_id\":\"%s\",\"device_id\":\"espA\",\"seq\":%u,\"ts_us\":%lld,\"temp\":25.0,\"pad\":\"",current_run,i,(long long)NOW());
        if(n<0 || n>PAYLOAD_SIZE-2) return -1;
        memset(data+n,'x',PAYLOAD_SIZE-2-n); memcpy(data+PAYLOAD_SIZE-2,"\"}",2);
        MQTTPublishInfo_t pub={.qos=MQTTQoS0,.pTopicName=topic,.topicNameLength=strlen(topic),.pPayload=data,.payloadLength=PAYLOAD_SIZE};
        int64_t stamp=NOW();
        MQTTStatus_t status=MQTT_Publish(&mqtt,&pub,0);
        events[records++]=(Record){stamp,(int)i,status};
        if(status!=MQTTSuccess) return -1;
    }
    return 0;
}
static int listen_until_stop(int fd) {
    int64_t expiry=NOW()+240000000;
    while(NOW()<expiry) {
        char c;
        int n=recv(fd,&c,1,MSG_DONTWAIT);
        if(n==1) return c=='!'?0:-1;
        if(!n || (n<0 && errno!=EWOULDBLOCK && errno!=EAGAIN) || process()) return -1;
        vTaskDelay(1);
    }
    return -1;
}

static int run(int fd) {
    char line[96],mode[5],proto[6]; unsigned count; size_t n=0;
    while(n+1<sizeof(line)) {
        if(recv(fd,line+n,1,0)!=1) return -1;
        if(line[n]=='\n') break;
        n++;
    }
    line[n]=0;
    if(sscanf(line,"%4s %5s %20[A-Za-z0-9_] %u",mode,proto,current_run,&count)!=4 ||
       (!count || count>MAX_MESSAGES) || (strcmp(proto,"quic") && strcmp(proto,"tls"))) return -1;
    bool quic=!strcmp(proto,"quic"), receiver=!strcmp(mode,"SUB");
    if(strcmp(mode,"S1") && strcmp(mode,"PUB") && !receiver) return -1;
    if(calibration(fd,"pre")) return -1;
    if(!strcmp(mode,"S1")) {
        for(unsigned i=1;i<=count;i++) {
            int64_t duration=0; int rc=bench_connect(quic,&duration);
            bench_close();
            if(emit(fd,"HS,%u,%lld,%s\n",i,(long long)(rc?-1:duration),rc==-2?"timeout":rc?"error":"ok")) return -1;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        return 0;
    }
    records=invalid=overflow=0;
    int64_t duration=0;
    if(bench_connect(quic,&duration) || start_mqtt(receiver)) return -1;
    if(emit(fd,"READY\n")) return -1;
    int rc=receiver?listen_until_stop(fd):publish_run(count);
    if(!receiver && !rc) {
        if(emit(fd,"SENT\n")) rc=-1;
        else rc=listen_until_stop(fd);
    }
    for(unsigned i=0;i<records;i++)
        if(emit(fd,"%s,%d,%lld,%d\n",receiver?"RX":"TX",events[i].seq,(long long)events[i].time,events[i].status)) return -1;
    emit(fd,"COUNTERS,%u,%u\n",invalid,overflow);
    if(calibration(fd,"post") || overflow) rc=-1;
    return rc;
}
void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi=xEventGroupCreate();
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,ESP_EVENT_ANY_ID,wifi_event,NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,IP_EVENT_STA_GOT_IP,wifi_event,NULL));
    wifi_config_t cfg={.sta={.ssid=LAB_SSID,.password=LAB_WIFI_PASS}};
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA,&cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    xEventGroupWaitBits(wifi,1,pdFALSE,pdTRUE,portMAX_DELAY);
    wolfSSL_Init();
    int listener=socket(AF_INET,SOCK_STREAM,0);
    struct sockaddr_in addr={.sin_family=AF_INET,.sin_port=htons(CONTROL_PORT),.sin_addr={.s_addr=htonl(INADDR_ANY)}};
    if(listener<0 || bind(listener,(struct sockaddr *)&addr,sizeof(addr)) || listen(listener,1)) abort();
    while(true) {
        int fd=accept(listener,NULL,NULL);
        if(fd<0) { vTaskDelay(10); continue; }
        struct timeval t={.tv_sec=15};
        setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&t,sizeof(t)); setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&t,sizeof(t));
        int rc=run(fd); bench_close();
        emit(fd,"%s\n",rc?"ERROR":"DONE"); close(fd);
    }
}
