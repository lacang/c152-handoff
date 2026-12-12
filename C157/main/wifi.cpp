#include "wifi.h"
#include <atomic>
#include <cstring>
#include "esp_wifi.h"
#include "esp_wifi_remote.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_tls.h"
#include "esp_hosted.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "lwip/sockets.h"
namespace orbit::net {
namespace {
static_assert(CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE==42 && CONFIG_ESP_HOSTED_SDIO_PIN_CLK==43 &&
              CONFIG_ESP_HOSTED_SDIO_PIN_CMD==44 && CONFIG_ESP_HOSTED_SDIO_PIN_D0==45 &&
              CONFIG_ESP_HOSTED_SDIO_PIN_D1==46 && CONFIG_ESP_HOSTED_SDIO_PIN_D2==47 &&
              CONFIG_ESP_HOSTED_SDIO_PIN_D3==48, "CoreP4X A172 requires SDIO on GPIO42-48");
std::atomic<Link> stage{Link::USB};
std::atomic<bool> gotIP{false};
QueueHandle_t incoming=nullptr,outgoing=nullptr;
Provision cfg;
constexpr int port=8732;
struct Rx { char data[440]; };
struct Tx { char data[48]; };
void waitMs(int ms){vTaskDelay(pdMS_TO_TICKS(ms));}
void netEvent(void*,esp_event_base_t base,int32_t id,void* data){
    if(base==IP_EVENT){
        if(id==IP_EVENT_STA_GOT_IP)gotIP=true;
        if(id==IP_EVENT_STA_LOST_IP)gotIP=false;
    }else if(id==WIFI_EVENT_STA_DISCONNECTED){
        gotIP=false;
        int reason=data?static_cast<wifi_event_sta_disconnected_t*>(data)->reason:0;
        stage=(reason==WIFI_REASON_AUTH_FAIL||reason==WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT||
               reason==WIFI_REASON_HANDSHAKE_TIMEOUT)?Link::AuthFail:Link::NoAP;
    }
}
bool initRadio(){
    if(esp_netif_init()!=ESP_OK)return false;
    auto e=esp_event_loop_create_default();
    if(e!=ESP_OK&&e!=ESP_ERR_INVALID_STATE)return false;
    if(!esp_netif_create_default_wifi_sta()||esp_hosted_init()!=ESP_OK)return false;
    wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
    if(esp_wifi_init(&init)!=ESP_OK)return false;
    if(esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,netEvent,nullptr)!=ESP_OK ||
       esp_event_handler_register(WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,netEvent,nullptr)!=ESP_OK ||
       esp_event_handler_register(WIFI_REMOTE_EVENT,WIFI_EVENT_STA_DISCONNECTED,netEvent,nullptr)!=ESP_OK)return false;
    wifi_config_t wc={};
    std::memcpy(wc.sta.ssid,cfg.ssid,std::strlen(cfg.ssid));
    std::memcpy(wc.sta.password,cfg.password,std::strlen(cfg.password));
    wc.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable=true;
    bool ok=esp_wifi_set_storage(WIFI_STORAGE_RAM)==ESP_OK&&esp_wifi_set_mode(WIFI_MODE_STA)==ESP_OK&&
            esp_wifi_set_config(WIFI_IF_STA,&wc)==ESP_OK&&esp_wifi_start()==ESP_OK;
    explicit_bzero(&wc,sizeof(wc));
    return ok;
}
bool pump(esp_tls_t* tls){
    int fd=-1;
    if(esp_tls_get_conn_sockfd(tls,&fd)!=ESP_OK||fd<0||fd>=FD_SETSIZE)return false;
    xQueueReset(outgoing);
    stage=Link::Online;
    Rx line{}; size_t used=0; bool bad=false;
    char chunk[512]; int64_t last=esp_timer_get_time();
    while(gotIP&&esp_timer_get_time()-last<12000000){
        Tx tx;
        while(xQueueReceive(outgoing,&tx,0)==pdTRUE){
            size_t n=std::strlen(tx.data);
            for(size_t off=0;off<n;){
                auto wrote=esp_tls_conn_write(tls,tx.data+off,n-off);
                if(wrote<=0)return false;
                off+=size_t(wrote);
            }
        }
        if(esp_tls_get_bytes_avail(tls)<=0){
            timeval tv={0,40000};fd_set fds;FD_ZERO(&fds);FD_SET(fd,&fds);
            int ready=select(fd+1,&fds,nullptr,nullptr,&tv);
            if(ready<0)return false;
            if(!ready)continue;
        }
        auto n=esp_tls_conn_read(tls,chunk,sizeof(chunk));
        if(n<=0)return false;
        last=esp_timer_get_time();
        for(int i=0;i<n;i++){
            char c=chunk[i];
            if(c=='\n'){
                if(!bad&&used){
                    line.data[used]=0;
                    if(xQueueSend(incoming,&line,0)!=pdTRUE)return false;
                }
                bad=false;used=0;
            }else if(c!='\r'){
                if(c<32||c>126||used>=sizeof(line.data)-1)bad=true;
                else if(!bad)line.data[used++]=c;
            }
        }
    }
    return true;
}
void worker(void*){
    if(!initRadio()){stage=Link::NoRadio;vTaskDelete(nullptr);return;}
    explicit_bzero(cfg.password,sizeof(cfg.password));
    for(;;){
        if(!gotIP){
            stage=Link::Joining;
            esp_wifi_connect();
            for(int i=0;i<140&&!gotIP&&stage==Link::Joining;i++)waitMs(100);
            if(!gotIP){
                if(stage==Link::Joining)stage=Link::NoAP;
                waitMs(4500);continue;
            }
        }
        stage=Link::Waiting;
        esp_tls_t* tls=esp_tls_init();
        if(!tls){waitMs(3000);continue;}
        psk_hint_key_t psk={cfg.key,sizeof(cfg.key),"orbit-c157"};
        esp_tls_cfg_t settings={};
        settings.psk_hint_key=&psk;
        settings.timeout_ms=3500;
        settings.tls_version=ESP_TLS_VER_TLS_1_2;
        int connected=esp_tls_conn_new_sync(cfg.host,std::strlen(cfg.host),port,&settings,tls);
        if(connected==1)pump(tls);
        if(gotIP)stage=Link::Waiting;
        esp_tls_conn_destroy(tls);
        waitMs(2200);
    }
}
}
Link state(){return stage.load();}
bool paired(){return state()!=Link::USB;}
bool save(const Provision* value){
    nvs_handle_t n;
    if(nvs_open("orbitnet",NVS_READWRITE,&n)!=ESP_OK)return false;
    esp_err_t e=value?nvs_set_blob(n,"v1",value,sizeof(Provision)):nvs_erase_key(n,"v1");
    if(!value&&e==ESP_ERR_NVS_NOT_FOUND)e=ESP_OK;
    bool ok=(e==ESP_OK&&nvs_commit(n)==ESP_OK);nvs_close(n);return ok;
}
bool begin(){
    nvs_handle_t n;
    if(nvs_open("orbitnet",NVS_READONLY,&n)!=ESP_OK)return false;
    size_t len=sizeof(cfg);
    auto err=nvs_get_blob(n,"v1",&cfg,&len);nvs_close(n);
    if(err!=ESP_OK||len!=sizeof(cfg)||cfg.host[15]||cfg.ssid[32]||cfg.password[63]||
       !validHost(cfg.host)||!cfg.ssid[0]||std::strlen(cfg.password)<8)return false;
    incoming=xQueueCreate(8,sizeof(Rx));outgoing=xQueueCreate(8,sizeof(Tx));
    stage=Link::Starting;
    if(!incoming||!outgoing||xTaskCreate(worker,"orbit-wifi",14336,nullptr,4,nullptr)!=pdPASS)
        stage=Link::NoRadio;
    return true;
}
bool pop(char* dst){
    Rx line;
    if(!incoming||xQueueReceive(incoming,&line,0)!=pdTRUE)return false;
    std::strcpy(dst,line.data);return true;
}
void send(const char* line){
    if(stage!=Link::Online||!outgoing)return;
    Tx tx{};std::snprintf(tx.data,sizeof(tx.data),"%s",line);
    xQueueSend(outgoing,&tx,0);
}
}
