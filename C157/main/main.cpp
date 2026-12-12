#include "orbit.h"
#include "wifi.h"
#include "esp_system.h"
#include <M5Unified.h>
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include <driver/usb_serial_jtag.h>
#include <cstdio>
namespace {
orbit::App app;
bool serialOK=false;
void request(orbit::Out what,int index) {

    char line[48];
    int n=orbit::formatReply(line,sizeof(line),what,index);
    if(orbit::net::paired())orbit::net::send(line);
    else if(serialOK&&n>0&&size_t(n)<sizeof(line))usb_serial_jtag_write_bytes(line,n,pdMS_TO_TICKS(2));
}
void answer(const char* text){
    usb_serial_jtag_write_bytes(text,std::strlen(text),pdMS_TO_TICKS(60));
}
void usbLine(char *line){
    if(!std::strncmp(line,"W1 PROBE ",9)){
        const char *n=line+9;
        if(!*n||std::strlen(n)>8||std::strspn(n,"0123456789")!=std::strlen(n))return;
        char msg[64];std::snprintf(msg,sizeof(msg),"W1 C157 2 %s %s\n",n,orbit::net::paired()?"LAN":"USB");
        answer(msg);return;
    }
    bool clear=!std::strcmp(line,"W1 CLEAR");
    if(clear||!std::strncmp(line,"W1 SET ",7)){
        orbit::Provision cfg;
        bool ok=(clear||orbit::parseProvision(line+7,cfg))&&orbit::net::save(clear?nullptr:&cfg);
        explicit_bzero(&cfg,sizeof(cfg));
        if(!ok){answer("W1 ERROR\n");return;}
        answer(clear?"W1 CLEARED\n":"W1 SAVED\n");
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(600));vTaskDelay(pdMS_TO_TICKS(250));esp_restart();
    }
    if(!orbit::net::paired()){
        for(char *p=line;*p;p++)app.receive(*p);
        app.receive('\n');
    }
}
void usbByte(char c){
    static char line[440];static size_t used=0;static bool bad=false;
    if(c=='\n'){
        if(!bad&&used){line[used]=0;usbLine(line);}
        explicit_bzero(line,sizeof(line));bad=false;used=0;
    }else if(c!='\r'){
        if(c<32||c>126||used>=sizeof(line)-1)bad=true;
        else if(!bad)line[used++]=c;
    }
}
}
extern "C" void app_main(){
    nvs_flash_init(); // No recovery via automatic erase.
    auto cfg=M5.config();
    cfg.external_display_value=0;
    cfg.output_power=false;
    cfg.internal_imu=false;
    cfg.internal_rtc=false;
    cfg.internal_mic=false;
    cfg.internal_spk=false;
    M5.begin(cfg);
    if(M5.getBoard()!=m5::board_t::board_M5CoreP4X ||
       M5.Display.width()!=480||M5.Display.height()!=480)return;
    auto mem=[](){return static_cast<uint16_t*>(heap_caps_malloc(480*480*2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));};
    auto frame=mem();
    if(!app.init(frame,mem(),request)){
        M5.Display.print("Orbit: PSRAM error");return;
    }
    M5.Display.setSwapBytes(true);
    M5.Display.setBrightness(156);
    usb_serial_jtag_driver_config_t usb={};
    usb.rx_buffer_size=2048;usb.tx_buffer_size=256;
    serialOK=usb_serial_jtag_driver_install(&usb)==ESP_OK;
    bool wireless=orbit::net::begin();
    if(!serialOK&&!wireless){
        M5.Display.fillScreen(0);
        M5.Display.setCursor(36,210);
        M5.Display.setTextSize(2);
        M5.Display.print("USB init failed. Reset C157.");
        return;
    }
    for(;;){
        char data[512];
        int n=serialOK?usb_serial_jtag_read_bytes(data,sizeof(data),0):0;
        for(int i=0;i<n;i++)usbByte(data[i]);
        if(n>0)explicit_bzero(data,n);
        app.network(orbit::net::state());
        for(int i=0;i<8&&orbit::net::pop(data);i++){
            for(char *p=data;*p;p++)app.receive(*p);
            app.receive('\n');
        }
        M5.update();
        auto &touch=M5.Touch.getDetail();
        bool pressed=M5.Touch.getCount()>0 && touch.isPressed();
        if(app.tick(uint32_t(esp_timer_get_time()/1000),pressed,touch.x,touch.y))
            M5.Display.pushImage(0,0,480,480,frame);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
