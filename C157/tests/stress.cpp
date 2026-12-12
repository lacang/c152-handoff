#include "orbit.h"
#include <cassert>
#include <cstdio>
#include <string>
#include <random>
using namespace orbit;
static uint16_t frame[side*side], wallpaper[side*side];
static App app;
static uint32_t ms=0xffffe800u;
void send(std::string line){
    for(char c:line)app.receive(c);
    app.receive('\n');
}
int main(){
    std::mt19937 rng(245);
    assert(app.init(frame,wallpaper,[](Out op,int i){if(op==Out::Hello||op==Out::Applied)assert(i>0&&i<=99999999);else assert(i>=0&&i<capacity);}));
    for(int k=0;k<750;k++){
        if(k==270)send("O1 8 0,9,11,200,2 6,0,0,0,10 1,1,3,4,5 4,0,0,2,0 3,0,1,0,9 2,1,1,1,8 5,0,0,0,3 0,999,999,99999,6");
        if(k==400)send("S1 1 2,1,1,4,8");
        if(k==620)send("O1 OFF");
        if(k%8==0){
            std::string buf="O1 1 ";
            for(int i=rng()%600;i>0;i--)buf.push_back(char(rng()%256));
            send(buf);
        }
        int x=rng()%480,y=rng()%480;
        app.tick(ms+=37,true,x,y);
        if(k%4==0)app.tick(ms+=530,true,x,y);
        if(k%5==0)app.tick(ms+=80,true,rng()%480,rng()%480);
        app.tick(ms+=110,false,0,0);
    }
    puts("PASS 750 deterministic touch sequences, timer wraparound, mixed live and malformed protocol frames under AddressSanitizer and UBSan.");
}
