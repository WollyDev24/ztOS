#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum GwState {
	GW_STATE_DISCONNECTED = 0,
	GW_STATE_CONNECTING,
	GW_STATE_HELLO,
	GW_STATE_IDENTIFYING,
	GW_STATE_READY,
	GW_STATE_RESUMING,
	GW_STATE_RECONNECTING,
	GW_STATE_CLOSED
} GwState;

typedef enum GwAction {
	GW_ACTION_NONE = 0,
	GW_ACTION_IDENTIFY,
	GW_ACTION_RESUME,
	GW_ACTION_HEARTBEAT,
	GW_ACTION_OPEN,
	GW_ACTION_RECONNECT,
	GW_ACTION_STOP
} GwAction;

typedef struct GatewayFsm {
	GwState state;
	int heartbeat_interval_ms;
	double next_heartbeat_at;
	double last_heartbeat_at;
	double ack_deadline;
	double reconnect_at;
	bool awaiting_ack;
	bool can_resume;
	bool got_ack;
	char session_id[160];
	char resume_url[512];
	int64_t seq;
	int attempts;
	int backoff_ms;
} GatewayFsm;

void gw_fsm_init(GatewayFsm* fsm, double now);
void gw_fsm_connect(GatewayFsm* fsm);
GwAction gw_fsm_hello(GatewayFsm* fsm, int heartbeat_interval_ms, double now, double jitter);
GwAction gw_fsm_ready(GatewayFsm* fsm, const char* session_id, const char* resume_url, double now);
GwAction gw_fsm_resumed(GatewayFsm* fsm, double now);
GwAction gw_fsm_ack(GatewayFsm* fsm, double now);
GwAction gw_fsm_dispatch(GatewayFsm* fsm, int64_t seq);
GwAction gw_fsm_close(GatewayFsm* fsm, int code, double now, double jitter);
GwAction gw_fsm_tick(GatewayFsm* fsm, double now);
double gw_fsm_next_heartbeat_in(const GatewayFsm* fsm, double now);
const char* gw_fsm_state_name(GwState state);
