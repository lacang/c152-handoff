#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace orbit {
enum class Link : uint8_t { USB, Starting, NoRadio, Joining, NoAP, AuthFail, Waiting, Securing, Online, BadKey };
struct Provision {
    char ssid[33]{};
    char password[64]{};
    char host[16]{};
    uint8_t key[32]{};
};
inline bool validHost(const char* host){
    int a,b,c,d; char extra;
    if(std::strlen(host)>15||std::sscanf(host,"%d.%d.%d.%d%c",&a,&b,&c,&d,&extra)!=4)return false;
    if(a<1||a>223||a==127||b<0||b>255||c<0||c>255||d<0||d>255)return false;
    char canonical[20];
    std::snprintf(canonical,sizeof(canonical),"%d.%d.%d.%d",a,b,c,d);
    return !std::strcmp(canonical,host);
}
inline int nibble(char c){
    if(c>='0'&&c<='9')return c-'0';
    if(c>='a'&&c<='f')return c-'a'+10;
    return -1;
}
inline bool decode(const char* s,void *out,size_t lo,size_t hi,bool binary=false){
    size_t n=std::strlen(s);
    if((n&1)||n<2*lo||n>2*hi)return false;
    for(size_t i=0;i<n;i+=2){
        int a=nibble(s[i]),b=nibble(s[i+1]);
        if(a<0||b<0||(!binary&&!(a|b)))return false;
        static_cast<uint8_t*>(out)[i/2]=uint8_t((a<<4)|b);
    }
    return true;
}
// Only the physical USB handler calls this function. No network reconfiguration.
inline bool parseProvision(char* fields,Provision &cfg){
    char *rest=nullptr;
    char *ssid=strtok_r(fields," ",&rest),*pass=strtok_r(nullptr," ",&rest);
    char *host=strtok_r(nullptr," ",&rest),*key=strtok_r(nullptr," ",&rest);
    if(!ssid||!pass||!host||!key||strtok_r(nullptr," ",&rest)||!validHost(host))return false;
    cfg={};
    std::strcpy(cfg.host,host);
    return decode(ssid,cfg.ssid,1,32)&&decode(pass,cfg.password,8,63)&&decode(key,cfg.key,32,32,true);
}
}
