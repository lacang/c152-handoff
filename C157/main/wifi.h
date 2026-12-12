#pragma once
#include "wire.h"
namespace orbit::net {
bool begin();
Link state();
bool paired();
bool save(const Provision* cfg);
bool pop(char* dst);
void send(const char* line);
}
