#include "wire.h"
#include <cassert>
#include <string>
#include <iostream>
using namespace orbit;
int main(){
    std::string secret(64,'3');
    for(auto msg:{"00 3031323334353637 10.0.0.4 ","41 303132 10.0.0.4 ",
                  "41 3031323334353637 127.0.0.1 ","41 3031323334353637 10.0.1.256 ",
                  "41 3031323334353637 192.168.1.4 x","41 zz3031323334353637 192.168.1.4 "}){
        auto fields=msg+secret;
        Provision cfg;
        assert(!parseProvision(fields.data(),cfg));
    }
    std::string line;
    while(std::getline(std::cin,line)){
        if(line.rfind("W1 PROBE ",0)==0)std::cout<<"W1 C157 2 "<<line.substr(9)<<" USB"<<std::endl;
        else if(line.rfind("W1 SET ",0)==0){
            Provision cfg;
            assert(parseProvision(line.data()+7,cfg));
            assert(std::string(cfg.host)=="192.168.1.6");
            assert(std::string(cfg.ssid)=="实验网络");
            for(int i=0;i<32;i++)assert(cfg.key[i]==i);
            assert(std::strlen(cfg.password)==23);
            std::cout<<"W1 SAVED"<<std::endl;
        }else if(line=="W1 CLEAR")std::cout<<"W1 CLEARED"<<std::endl;
    }
}
