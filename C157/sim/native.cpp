#include <M5GFX.h>
#include <lgfx/v1/platforms/sdl/Panel_sdl.hpp>
#include <cstdio>
#include <cstdlib>
#include "orbit.h"
#include <fcntl.h>
#include <unistd.h>
static orbit::App app;
static uint16_t frame[480*480],wall[480*480];
static M5GFX screen;
static bool wireless=false;
static uint32_t lastNetworkRx=0;
void setup() {
    // Stock SDL panel / touch transport. CoreP4X has no 480x480 preset in 0.3.1.
    static lgfx::Panel_sdl panel;
    static lgfx::Touch_sdl touch;
    auto cfg=panel.config();
    cfg.panel_width=cfg.panel_height=cfg.memory_width=cfg.memory_height=480;
    cfg.bus_shared=false;
    panel.config(cfg);
    panel.setWindowTitle("M5CoreP4X | Orbit - M5GFX SDL");
    auto tc=touch.config();
    tc.x_min=tc.y_min=0;tc.x_max=tc.y_max=479;tc.bus_shared=false;
    touch.config(tc);
    panel.touch(&touch);
    if (!screen.init(&panel) || screen.width()!=480 || screen.height()!=480) std::abort();
    printf("M5GFX 0.3.1 | Panel_sdl | driver=%s | %dx%d\n",SDL_GetCurrentVideoDriver(),screen.width(),screen.height());fflush(stdout);
    fcntl(STDIN_FILENO,F_SETFL,fcntl(STDIN_FILENO,F_GETFL)|O_NONBLOCK);
    screen.setSwapBytes(true);
    if(!app.init(frame,wall,[](orbit::Out o,int id){
        char line[48];orbit::formatReply(line,sizeof(line),o,id);
        std::fputs(line,stdout);
        fflush(stdout);
    }))std::abort();
    wireless=std::getenv("ORBIT_WIFI")!=nullptr;
    if(wireless)app.network(orbit::Link::Waiting);
}
void loop() {
    char data[512];
    auto n=read(STDIN_FILENO,data,sizeof(data));
    if(wireless){
        // The TLS test peer forwards input only while a session exists.
        if(n>0)lastNetworkRx=SDL_GetTicks();
        bool recent=lastNetworkRx&&SDL_GetTicks()-lastNetworkRx<5500;
        app.network(recent?orbit::Link::Online:orbit::Link::Waiting);
    }
    for(ssize_t i=0;i<n;i++)app.receive(data[i]);
    int32_t x=0,y=0;
    bool down=screen.getTouch(&x,&y);
    if(app.tick(SDL_GetTicks(),down,x,y)){
        screen.pushImage(0,0,480,480,frame);
        app.trace();
    }
    SDL_Delay(9);
}
