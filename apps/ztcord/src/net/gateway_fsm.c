#include "gateway_fsm.h"

#include <stdio.h>
#include <string.h>
#include "util.h"

void gw_fsm_init(GatewayFsm* fsm, double now) {
	if (!fsm) {
		return;
	}
	memset(fsm, 0, sizeof *fsm);
	fsm->state = GW_STATE_DISCONNECTED;
	fsm->reconnect_at = now;
	fsm->seq = -1;
}

void gw_fsm_connect(GatewayFsm* fsm) {
	if (fsm) {
		fsm->state = GW_STATE_CONNECTING;
	}
}

GwAction gw_fsm_hello(GatewayFsm* fsm, int heartbeat_interval_ms, double now, double jitter) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	fsm->heartbeat_interval_ms = heartbeat_interval_ms > 0 ? heartbeat_interval_ms : 41250;
	if (jitter < 0) {
		jitter = 0;
	}
	if (jitter > 1) {
		jitter = 1;
	}
	fsm->state = GW_STATE_HELLO;
	fsm->last_heartbeat_at = now;
	fsm->next_heartbeat_at = now + (double)fsm->heartbeat_interval_ms * jitter / 1000.0;
	fsm->awaiting_ack = false;
	fsm->got_ack = false;
	if (fsm->can_resume && fsm->session_id[0] && fsm->seq >= 0) {
		fsm->state = GW_STATE_RESUMING;
		return GW_ACTION_RESUME;
	}
	fsm->state = GW_STATE_IDENTIFYING;
	return GW_ACTION_IDENTIFY;
}

GwAction gw_fsm_ready(GatewayFsm* fsm, const char* session_id, const char* resume_url, double now) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	fsm->state = GW_STATE_READY;
	fsm->can_resume = true;
	fsm->attempts = 0;
	fsm->backoff_ms = 0;
	fsm->awaiting_ack = false;
	fsm->got_ack = false;
	str_copy(fsm->session_id, sizeof fsm->session_id, session_id);
	str_copy(fsm->resume_url, sizeof fsm->resume_url, resume_url);
	if (fsm->next_heartbeat_at <= now) {
		fsm->next_heartbeat_at = now + (double)fsm->heartbeat_interval_ms / 1000.0;
	}
	return GW_ACTION_NONE;
}

GwAction gw_fsm_resumed(GatewayFsm* fsm, double now) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	fsm->state = GW_STATE_READY;
	fsm->attempts = 0;
	fsm->backoff_ms = 0;
	fsm->awaiting_ack = false;
	fsm->got_ack = false;
	if (fsm->next_heartbeat_at <= now) {
		fsm->next_heartbeat_at = now + (double)fsm->heartbeat_interval_ms / 1000.0;
	}
	return GW_ACTION_NONE;
}

GwAction gw_fsm_ack(GatewayFsm* fsm, double now) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	fsm->got_ack = true;
	fsm->awaiting_ack = false;
	if (fsm->state == GW_STATE_READY || fsm->state == GW_STATE_RESUMING) {
		fsm->next_heartbeat_at = now + (double)fsm->heartbeat_interval_ms / 1000.0;
	}
	return GW_ACTION_NONE;
}

GwAction gw_fsm_dispatch(GatewayFsm* fsm, int64_t seq) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	if (seq >= 0) {
		fsm->seq = seq;
	}
	return GW_ACTION_NONE;
}

static double clamp_double(double value, double min, double max) {
	return value < min ? min : (value > max ? max : value);
}

GwAction gw_fsm_close(GatewayFsm* fsm, int code, double now, double jitter) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	switch (code) {
		case 4004: /* authentication failed */
		case 4010: /* invalid shard */
		case 4011: /* sharding required */
		case 4012: /* invalid API version */
		case 4013: /* invalid intents */
		case 4014: /* disallowed intents */
			fsm->state = GW_STATE_CLOSED;
			fsm->can_resume = false;
			return GW_ACTION_STOP;
		case 4007: /* invalid sequence: identify again */
		case 4009: /* session timed out */
			fsm->can_resume = false;
			break;
		default:
			break;
	}
	fsm->attempts++;
	if (fsm->attempts > 8) {
		fsm->attempts = 8;
	}
	const int base = 1000 << (fsm->attempts - 1);
	const double jitter_ms = clamp_double(jitter, 0, 1) * 1000.0;
	fsm->backoff_ms = (int)(base > 30000 ? 30000 : base);
	fsm->reconnect_at = now + (double)fsm->backoff_ms / 1000.0 + jitter_ms / 1000.0;
	fsm->state = GW_STATE_RECONNECTING;
	fsm->awaiting_ack = false;
	return GW_ACTION_RECONNECT;
}

GwAction gw_fsm_tick(GatewayFsm* fsm, double now) {
	if (!fsm) {
		return GW_ACTION_NONE;
	}
	if (fsm->state == GW_STATE_RECONNECTING) {
		if (now >= fsm->reconnect_at) {
			fsm->state = GW_STATE_CONNECTING;
			return GW_ACTION_OPEN;
		}
		return GW_ACTION_NONE;
	}
	if (fsm->state != GW_STATE_READY && fsm->state != GW_STATE_RESUMING && fsm->state != GW_STATE_IDENTIFYING) {
		return GW_ACTION_NONE;
	}
	if (fsm->awaiting_ack && now >= fsm->ack_deadline) {
		/* The gateway went away without closing the socket: zombie connection. */
		fsm->state = GW_STATE_RECONNECTING;
		fsm->attempts++;
		const int base = 1000 << (fsm->attempts - 1);
		fsm->backoff_ms = base > 30000 ? 30000 : base;
		fsm->reconnect_at = now + (double)fsm->backoff_ms / 1000.0;
		fsm->awaiting_ack = false;
		return GW_ACTION_RECONNECT;
	}
	if (fsm->state != GW_STATE_IDENTIFYING && now >= fsm->next_heartbeat_at) {
		fsm->last_heartbeat_at = now;
		fsm->awaiting_ack = true;
		fsm->ack_deadline = now + (double)fsm->heartbeat_interval_ms / 1000.0;
		fsm->next_heartbeat_at = now + (double)fsm->heartbeat_interval_ms / 1000.0;
		return GW_ACTION_HEARTBEAT;
	}
	return GW_ACTION_NONE;
}

double gw_fsm_next_heartbeat_in(const GatewayFsm* fsm, double now) {
	if (!fsm) {
		return 0;
	}
	if (fsm->state == GW_STATE_RECONNECTING) {
		return fsm->reconnect_at > now ? fsm->reconnect_at - now : 0;
	}
	return fsm->next_heartbeat_at > now ? fsm->next_heartbeat_at - now : 0;
}

const char* gw_fsm_state_name(GwState state) {
	switch (state) {
		case GW_STATE_DISCONNECTED:
			return "disconnected";
		case GW_STATE_CONNECTING:
			return "connecting";
		case GW_STATE_HELLO:
			return "hello";
		case GW_STATE_IDENTIFYING:
			return "identifying";
		case GW_STATE_READY:
			return "ready";
		case GW_STATE_RESUMING:
			return "resuming";
		case GW_STATE_RECONNECTING:
			return "reconnecting";
		case GW_STATE_CLOSED:
			return "closed";
	}
	return "unknown";
}
