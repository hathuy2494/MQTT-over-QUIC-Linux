#include "lab.h"
#include "lab_config.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/time.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Host echoes t1 and returns Linux monotonic t2/t3 plus current Unix time
 * for certificate validation. Measurement timestamps never use wall time. */
int calibration(int control,const char *phase) {
    int fd=socket(AF_INET,SOCK_DGRAM,0);
    if(fd<0) return -1;
    struct sockaddr_in peer={.sin_family=AF_INET,.sin_port=htons(CLOCK_PORT)};
    inet_pton(AF_INET,LAB_BROKER,&peer.sin_addr);
    struct timeval wait={.tv_usec=250000};
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&wait,sizeof(wait));
    if(connect(fd,(struct sockaddr *)&peer,sizeof(peer))) { close(fd); return -1; }
    int good=0;
    for(int i=0;i<16;i++) {
        char msg[128]; long long t1=NOW(),echo,t2,t3,epoch;
        int n=snprintf(msg,sizeof(msg),"CLOCK %lld",t1);
        if(send(fd,msg,n,0)!=n) continue;
        n=recv(fd,msg,sizeof(msg)-1,0);
        long long t4=NOW();
        if(n<=0) continue;
        msg[n]=0;
        if(sscanf(msg,"%lld %lld %lld %lld",&echo,&t2,&t3,&epoch)!=4 || echo!=t1 || t3<t2 || t4-t1<t3-t2) continue;
        if(!good) { struct timeval utc={.tv_sec=epoch}; settimeofday(&utc,NULL); }
        if(emit(control,"SYNC,%s,%lld,%lld,%lld,%lld\n",phase,t1,t2,t3,t4)) break;
        good++;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    close(fd); return good>=3?0:-1;
}
