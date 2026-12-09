#include <stdio.h>
#include <string.h>

#include "gateway_fsm.h"

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		return 1; \
	} \
} while (0)

int main(void) {
	GatewayFsm fsm;
	gw_fsm_init(&fsm, 0.0);
	CHECK(fsm.state == GW_STATE_DISCONNECTED);
	CHECK(strcmp(gw_fsm_state_name(fsm.state), "disconnected") == 0);

	gw_fsm_connect(&fsm);
	CHECK(fsm.state == GW_STATE_CONNECTING);
	CHECK(gw_fsm_hello(&fsm, 1000, 10.0, 0.5) == GW_ACTION_IDENTIFY);
	CHECK(fsm.state == GW_STATE_IDENTIFYING);
	CHECK(fsm.next_heartbeat_at > 10.0);

	CHECK(gw_fsm_ready(&fsm, "session", "wss://resume", 10.5) == GW_ACTION_NONE);
	CHECK(fsm.state == GW_STATE_READY);
	CHECK(fsm.can_resume);
	CHECK(strcmp(fsm.session_id, "session") == 0);
	CHECK(gw_fsm_dispatch(&fsm, 7) == GW_ACTION_NONE);
	CHECK(fsm.seq == 7);

	const double beat = fsm.next_heartbeat_at;
	CHECK(gw_fsm_tick(&fsm, beat - 0.1) == GW_ACTION_NONE);
	CHECK(gw_fsm_tick(&fsm, beat + 0.1) == GW_ACTION_HEARTBEAT);
	CHECK(fsm.awaiting_ack);
	CHECK(gw_fsm_tick(&fsm, beat + 0.2) == GW_ACTION_NONE);
	CHECK(gw_fsm_ack(&fsm, beat + 0.3) == GW_ACTION_NONE);
	CHECK(!fsm.awaiting_ack);

	/* A missed ACK is a zombie: reconnect with exponential backoff. */
	GatewayFsm zombie;
	gw_fsm_init(&zombie, 0.0);
	gw_fsm_connect(&zombie);
	gw_fsm_hello(&zombie, 1000, 0.0, 0.0);
	gw_fsm_ready(&zombie, "s2", "wss://r2", 0.0);
	CHECK(gw_fsm_tick(&zombie, 1.1) == GW_ACTION_HEARTBEAT);
	CHECK(zombie.awaiting_ack);
	const double deadline = zombie.ack_deadline;
	CHECK(gw_fsm_tick(&zombie, deadline + 1.0) == GW_ACTION_RECONNECT);
	CHECK(zombie.state == GW_STATE_RECONNECTING);
	CHECK(zombie.backoff_ms > 0);
	CHECK(gw_fsm_tick(&zombie, zombie.reconnect_at - 0.1) == GW_ACTION_NONE);
	CHECK(gw_fsm_tick(&zombie, zombie.reconnect_at + 0.1) == GW_ACTION_OPEN);

	/* 4004 is fatal. */
	GatewayFsm fatal;
	gw_fsm_init(&fatal, 0.0);
	CHECK(gw_fsm_close(&fatal, 4004, 1.0, 0.0) == GW_ACTION_STOP);
	CHECK(fatal.state == GW_STATE_CLOSED);
	CHECK(!fatal.can_resume);

	/* 4007 identifies again, with resume disabled. */
	GatewayFsm invalid;
	gw_fsm_init(&invalid, 0.0);
	invalid.can_resume = true;
	CHECK(gw_fsm_close(&invalid, 4007, 1.0, 0.2) == GW_ACTION_RECONNECT);
	CHECK(!invalid.can_resume);
	CHECK(invalid.backoff_ms == 1000);

	/* With a session, HELLO resumes instead of identifying. */
	GatewayFsm resume;
	gw_fsm_init(&resume, 0.0);
	gw_fsm_connect(&resume);
	gw_fsm_hello(&resume, 1000, 0.0, 0.0);
	gw_fsm_ready(&resume, "s", "wss://r", 0.0);
	gw_fsm_dispatch(&resume, 3);
	CHECK(gw_fsm_hello(&resume, 1000, 5.0, 0.0) == GW_ACTION_RESUME);
	CHECK(resume.state == GW_STATE_RESUMING);
	CHECK(gw_fsm_resumed(&resume, 6.0) == GW_ACTION_NONE);
	CHECK(resume.state == GW_STATE_READY);
	return 0;
}
