#pragma once
#include "rotor.h"
#include <stdbool.h>

void        web_server_init(RotorState *rotor);
void        web_server_poll(void);
const char *web_server_ip(void);
bool        web_server_online(void);
