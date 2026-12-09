#include "gateway.h"

#include <curl/curl.h>
#include <jansson.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "http.h"
#include "rest.h"
#include "util.h"

#define GW_INTENTS 38401 /* GUILDS | GUILD_MESSAGES | GUILD_MESSAGE_REACTIONS | DIRECT_MESSAGES | MESSAGE_CONTENT */

typedef struct Outgoing {
	char* text;
	struct Outgoing* next;
} Outgoing;

struct Gateway {
	char token[1024];
	char status[32];
	GatewayEventCallback on_event;
	GatewayStateCallback on_state;
	void* user_data;
	pthread_t thread;
	pthread_mutex_t lock;
	bool stop;
	bool started;
	GatewayFsm fsm;
	Outgoing* out_head;
	Outgoing* out_tail;
	GwState state;
	int close_code;
};

static void set_state(Gateway* gateway, GwState state, int close_code) {
	pthread_mutex_lock(&gateway->lock);
	gateway->state = state;
	gateway->close_code = close_code;
	pthread_mutex_unlock(&gateway->lock);
	if (gateway->on_state) {
		gateway->on_state(state, close_code, gateway->user_data);
	}
}

static bool is_stopping(Gateway* gateway) {
	pthread_mutex_lock(&gateway->lock);
	const bool stop = gateway->stop;
	pthread_mutex_unlock(&gateway->lock);
	return stop;
}

static void send_json(Gateway* gateway, json_t* payload) {
	char* text = json_dumps(payload, JSON_COMPACT);
	json_decref(payload);
	if (!text) {
		return;
	}
	Outgoing* item = calloc(1, sizeof *item);
	if (!item) {
		free(text);
		return;
	}
	item->text = text;
	pthread_mutex_lock(&gateway->lock);
	if (gateway->out_tail) {
		gateway->out_tail->next = item;
	} else {
		gateway->out_head = item;
	}
	gateway->out_tail = item;
	pthread_mutex_unlock(&gateway->lock);
}

static bool flush_outgoing(Gateway* gateway, CURL* curl) {
	for (;;) {
		pthread_mutex_lock(&gateway->lock);
		Outgoing* item = gateway->out_head;
		if (item) {
			gateway->out_head = item->next;
			if (!gateway->out_head) {
				gateway->out_tail = NULL;
			}
		}
		pthread_mutex_unlock(&gateway->lock);
		if (!item) {
			return true;
		}
		size_t sent = 0;
		const size_t len = strlen(item->text);
		const CURLcode code = curl_ws_send(curl, item->text, len, &sent, 0, CURLWS_TEXT);
		free(item->text);
		free(item);
		if (code != CURLE_OK) {
			return false;
		}
	}
}

static void handle_payload(Gateway* gateway, CURL* curl, const char* text, size_t len) {
	json_error_t error;
	json_t* root = json_loadb(text, len, 0, &error);
	if (!root) {
		return;
	}
	const json_t* op_value = json_object_get(root, "op");
	const int op = json_is_integer(op_value) ? (int)json_integer_value(op_value) : -1;
	const json_t* seq_value = json_object_get(root, "s");
	if (json_is_integer(seq_value)) {
		const int64_t seq = json_integer_value(seq_value);
		gw_fsm_dispatch(&gateway->fsm, seq);
	}
	const json_t* t = json_object_get(root, "t");
	const json_t* d = json_object_get(root, "d");
	if (op == 10 && json_is_object(d)) {
		const json_t* interval = json_object_get(d, "heartbeat_interval");
		const int heartbeat = json_is_integer(interval) ? (int)json_integer_value(interval) : 41250;
		const GwAction action = gw_fsm_hello(&gateway->fsm, heartbeat, monotonic_seconds(), (double)(now_ms() % 1000) / 1000.0);
		set_state(gateway, gateway->fsm.state, 0);
		if (action == GW_ACTION_RESUME) {
			json_t* payload = json_object();
			json_object_set_new(payload, "op", json_integer(6));
			json_t* data = json_object();
			json_object_set_new(data, "token", json_string(gateway->token));
			json_object_set_new(data, "session_id", json_string(gateway->fsm.session_id));
			json_object_set_new(data, "seq", json_integer(gateway->fsm.seq));
			json_object_set_new(payload, "d", data);
			send_json(gateway, payload);
		} else {
			json_t* payload = json_object();
			json_object_set_new(payload, "op", json_integer(2));
			json_t* data = json_object();
			json_object_set_new(data, "token", json_string(gateway->token));
			json_object_set_new(data, "intents", json_integer(GW_INTENTS));
			json_object_set_new(data, "capabilities", json_integer(16381));
			json_t* properties = json_object();
			json_object_set_new(properties, "os", json_string("linux"));
			json_object_set_new(properties, "browser", json_string("ztCord"));
			json_object_set_new(properties, "device", json_string("ztCord"));
			json_object_set_new(data, "properties", properties);
			json_t* presence = json_object();
			json_object_set_new(presence, "status", json_string(gateway->status[0] ? gateway->status : "online"));
			json_object_set_new(presence, "since", json_null());
			json_object_set_new(presence, "afk", json_false());
			json_object_set_new(data, "presence", presence);
			json_object_set_new(payload, "d", data);
			send_json(gateway, payload);
		}
	} else if (op == 11) {
		gw_fsm_ack(&gateway->fsm, monotonic_seconds());
	} else if (op == 1) {
		json_t* payload = json_object();
		json_object_set_new(payload, "op", json_integer(1));
		json_object_set_new(payload, "d", gateway->fsm.seq >= 0 ? json_integer(gateway->fsm.seq) : json_null());
		send_json(gateway, payload);
	} else if (op == 7) {
		/* Reconnect: close the socket and resume. */
		set_state(gateway, GW_STATE_RECONNECTING, 0);
		gw_fsm_close(&gateway->fsm, 1006, monotonic_seconds(), 0.1);
		curl_easy_setopt(curl, CURLOPT_URL, "");
	} else if (op == 9) {
		const bool resumable = json_is_true(d);
		gateway->fsm.can_resume = resumable;
		if (!resumable) {
			gateway->fsm.session_id[0] = '\0';
			gateway->fsm.seq = -1;
		}
		gw_fsm_close(&gateway->fsm, 4009, monotonic_seconds(), 0.1);
		set_state(gateway, GW_STATE_RECONNECTING, 0);
	} else if (op == 0) {
		const char* name = json_is_string(t) ? json_string_value(t) : "";
		if (!strcmp(name, "READY") && json_is_object(d)) {
			const char* session = json_string_value(json_object_get(d, "session_id"));
			const char* resume = json_string_value(json_object_get(d, "resume_gateway_url"));
			gw_fsm_ready(&gateway->fsm, session, resume, monotonic_seconds());
			set_state(gateway, GW_STATE_READY, 0);
		} else if (!strcmp(name, "RESUMED")) {
			gw_fsm_resumed(&gateway->fsm, monotonic_seconds());
			set_state(gateway, GW_STATE_READY, 0);
		}
		if (gateway->on_event) {
			gateway->on_event(text, len, gateway->user_data);
		}
	}
	json_decref(root);
}

static bool fetch_gateway_url(const char* token, char* out, size_t cap, char* err, size_t err_cap) {
	HttpResponse response;
	http_response_init(&response);
	const bool ok = http_request("GET", DISCORD_API "/gateway", token, NULL, NULL, NULL, &response);
	if (!ok) {
		snprintf(err, err_cap, "%s", response.error[0] ? response.error : "no gateway");
		http_response_free(&response);
		return false;
	}
	json_t* root = json_loadb(response.body ? response.body : "", response.body_len, 0, NULL);
	http_response_free(&response);
	if (!root) {
		snprintf(err, err_cap, "invalid gateway payload");
		return false;
	}
	const char* url = json_string_value(json_object_get(root, "url"));
	const bool found = url && *url;
	if (found) {
		snprintf(out, cap, "%s/?v=10&encoding=json", url);
	}
	json_decref(root);
	return found;
}

static bool connect_socket(Gateway* gateway, const char* url, CURL** out) {
	CURL* curl = curl_easy_init();
	if (!curl) {
		return false;
	}
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 2L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "ztCord/" ZTCORD_VERSION);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 20L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
	const CURLcode code = curl_easy_perform(curl);
	if (code != CURLE_OK) {
		curl_easy_cleanup(curl);
		return false;
	}
	*out = curl;
	return true;
}

static void run_session(Gateway* gateway) {
	char url[1024];
	char err[256] = "";
	if (gateway->fsm.can_resume && gateway->fsm.resume_url[0]) {
		snprintf(url, sizeof url, "%s/?v=10&encoding=json", gateway->fsm.resume_url);
	} else if (!fetch_gateway_url(gateway->token, url, sizeof url, err, sizeof err)) {
		gw_fsm_close(&gateway->fsm, 1006, monotonic_seconds(), 0.2);
		set_state(gateway, GW_STATE_RECONNECTING, 0);
		return;
	}
	set_state(gateway, GW_STATE_CONNECTING, 0);
	CURL* curl = NULL;
	if (!connect_socket(gateway, url, &curl)) {
		gw_fsm_close(&gateway->fsm, 1006, monotonic_seconds(), 0.2);
		set_state(gateway, GW_STATE_RECONNECTING, 0);
		return;
	}
	curl_socket_t socket = CURL_SOCKET_BAD;
	curl_easy_getinfo(curl, CURLINFO_ACTIVESOCKET, &socket);
	char buffer[65536];
	bool open = true;
	while (open && !is_stopping(gateway)) {
		struct pollfd pfd = {.fd = socket, .events = POLLIN, .revents = 0};
		const int ready = poll(&pfd, 1, 50);
		if (ready > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
			break;
		}
		if (ready > 0 && (pfd.revents & POLLIN)) {
			for (;;) {
				size_t received = 0;
				const struct curl_ws_frame* meta = NULL;
				const CURLcode code = curl_ws_recv(curl, buffer, sizeof buffer - 1, &received, &meta);
				if (code == CURLE_AGAIN) {
					break;
				}
				if (code != CURLE_OK) {
					open = false;
					break;
				}
				if (!meta || (meta->flags & CURLWS_CLOSE)) {
					open = false;
					break;
				}
				if ((meta->flags & CURLWS_TEXT) && received > 0) {
					buffer[received] = '\0';
					handle_payload(gateway, curl, buffer, received);
				}
			}
		}
		if (!open) {
			break;
		}
		if (!flush_outgoing(gateway, curl)) {
			break;
		}
		const GwAction action = gw_fsm_tick(&gateway->fsm, monotonic_seconds());
		if (action == GW_ACTION_HEARTBEAT) {
			json_t* payload = json_object();
			json_object_set_new(payload, "op", json_integer(1));
			json_object_set_new(payload, "d", gateway->fsm.seq >= 0 ? json_integer(gateway->fsm.seq) : json_null());
			send_json(gateway, payload);
			flush_outgoing(gateway, curl);
		} else if (action == GW_ACTION_RECONNECT) {
			break;
		}
		if (gateway->fsm.state == GW_STATE_RECONNECTING || gateway->fsm.state == GW_STATE_CLOSED) {
			break;
		}
	}
	curl_easy_cleanup(curl);
	if (!is_stopping(gateway) && gateway->fsm.state != GW_STATE_CLOSED) {
		if (gateway->fsm.state != GW_STATE_RECONNECTING) {
			gw_fsm_close(&gateway->fsm, 1006, monotonic_seconds(), 0.2);
		}
		set_state(gateway, GW_STATE_RECONNECTING, 0);
	}
}

static void* gateway_main(void* argument) {
	Gateway* gateway = argument;
	while (!is_stopping(gateway)) {
		if (gateway->fsm.state == GW_STATE_RECONNECTING) {
			const double wait = gateway->fsm.reconnect_at - monotonic_seconds();
			if (wait > 0) {
				const int chunks = (int)(wait * 10.0) + 1;
				for (int i = 0; i < chunks && !is_stopping(gateway); i++) {
					usleep(100000);
				}
			}
		}
		if (is_stopping(gateway)) {
			break;
		}
		run_session(gateway);
		if (gateway->fsm.state == GW_STATE_CLOSED) {
			break;
		}
	}
	set_state(gateway, GW_STATE_CLOSED, 0);
	return NULL;
}

Gateway* gateway_start(const char* token, GatewayEventCallback on_event,
                       GatewayStateCallback on_state, void* user_data) {
	if (!token || !*token) {
		return NULL;
	}
	Gateway* gateway = calloc(1, sizeof *gateway);
	if (!gateway) {
		return NULL;
	}
	str_copy(gateway->token, sizeof gateway->token, token);
	str_copy(gateway->status, sizeof gateway->status, "online");
	gateway->on_event = on_event;
	gateway->on_state = on_state;
	gateway->user_data = user_data;
	pthread_mutex_init(&gateway->lock, NULL);
	gw_fsm_init(&gateway->fsm, monotonic_seconds());
	gw_fsm_connect(&gateway->fsm);
	gateway->state = GW_STATE_CONNECTING;
	if (pthread_create(&gateway->thread, NULL, gateway_main, gateway) != 0) {
		pthread_mutex_destroy(&gateway->lock);
		free(gateway);
		return NULL;
	}
	gateway->started = true;
	return gateway;
}

void gateway_stop(Gateway* gateway) {
	if (!gateway) {
		return;
	}
	pthread_mutex_lock(&gateway->lock);
	gateway->stop = true;
	pthread_mutex_unlock(&gateway->lock);
	if (gateway->started) {
		pthread_join(gateway->thread, NULL);
	}
	Outgoing* item = gateway->out_head;
	while (item) {
		Outgoing* next = item->next;
		free(item->text);
		free(item);
		item = next;
	}
	pthread_mutex_destroy(&gateway->lock);
	free(gateway);
}

bool gateway_send(Gateway* gateway, const char* json) {
	if (!gateway || !json) {
		return false;
	}
	Outgoing* item = calloc(1, sizeof *item);
	if (!item) {
		return false;
	}
	item->text = xstrdup(json);
	pthread_mutex_lock(&gateway->lock);
	if (gateway->out_tail) {
		gateway->out_tail->next = item;
	} else {
		gateway->out_head = item;
	}
	gateway->out_tail = item;
	pthread_mutex_unlock(&gateway->lock);
	return true;
}

void gateway_set_status(Gateway* gateway, const char* status) {
	if (!gateway || !status) {
		return;
	}
	str_copy(gateway->status, sizeof gateway->status, status);
	json_t* payload = json_object();
	json_object_set_new(payload, "op", json_integer(3));
	json_t* data = json_object();
	json_object_set_new(data, "status", json_string(status));
	json_object_set_new(data, "since", json_null());
	json_object_set_new(data, "afk", json_false());
	json_object_set_new(payload, "d", data);
	send_json(gateway, payload);
}

GwState gateway_state(const Gateway* gateway) {
	if (!gateway) {
		return GW_STATE_DISCONNECTED;
	}
	return gateway->state;
}
