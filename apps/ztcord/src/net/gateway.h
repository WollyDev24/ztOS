#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gateway_fsm.h"

typedef struct Gateway Gateway;
typedef void (*GatewayEventCallback)(const char* json, size_t len, void* user_data);
typedef void (*GatewayStateCallback)(GwState state, int close_code, void* user_data);

/* Starts the gateway on its own thread. The callbacks run on that thread and
 * must only queue work; nothing in zrnui is thread-safe. */
Gateway* gateway_start(const char* token, GatewayEventCallback on_event,
                       GatewayStateCallback on_state, void* user_data);
void gateway_stop(Gateway* gateway);
bool gateway_send(Gateway* gateway, const char* json);
void gateway_set_status(Gateway* gateway, const char* status);
GwState gateway_state(const Gateway* gateway);
