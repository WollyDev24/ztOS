// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ZTCONNECT_DAEMON_TLS_H
#define ZTCONNECT_DAEMON_TLS_H

#include <jansson.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <stdbool.h>
#include <stdint.h>

#include "ipc.h"

struct ztc_tls {
	char config_dir[512];
	char trusted_dir[544];
	char cert_path[544];
	char key_path[544];
	char config_path[544];
	char devices_path[544];
	char notify_apps_path[544];

	char device_id[64];
	char device_name[64];
	bool notify_forward;
	char hosts[ZTC_MAX_HOSTS][128];
	int n_hosts;

	X509 *local_cert;
	EVP_PKEY *local_key;
	SSL_CTX *server_ctx;
	SSL_CTX *client_ctx;
};

/* Initialize config directory, load or generate deviceId/cert/key, and build OpenSSL contexts. */
bool ztc_tls_init(struct ztc_tls *tls, const char *config_dir, const char *override_name);
void ztc_tls_cleanup(struct ztc_tls *tls);

/* Save config.json (deviceId, deviceName, hosts, notify_forward). */
bool ztc_tls_save_config(const struct ztc_tls *tls);

/* Add/remove direct host entries (persisted in config.json). */
bool ztc_tls_add_host(struct ztc_tls *tls, const char *host);
bool ztc_tls_remove_host(struct ztc_tls *tls, const char *host);

/* Trusted peer certificate storage & pinning (trusted/<deviceId>.pem). */
bool ztc_tls_is_trusted(const struct ztc_tls *tls, const char *device_id);
X509 *ztc_tls_load_trusted_cert(const struct ztc_tls *tls, const char *device_id);
bool ztc_tls_save_trusted_cert(const struct ztc_tls *tls, const char *device_id, X509 *cert);
bool ztc_tls_remove_trusted_cert(const struct ztc_tls *tls, const char *device_id);
bool ztc_tls_certs_equal(X509 *a, X509 *b);

/* Verify post-handshake peer cert (requires cert; pins against trusted/<deviceId>.pem if paired). */
bool ztc_tls_verify_peer(const struct ztc_tls *tls, SSL *ssl, const char *device_id, X509 **out_peer);

/* Compute KDE Connect v8 8-char uppercase hex pairing verification key. */
bool ztc_verification_key(X509 *local, X509 *peer, int64_t timestamp, char out[16]);

/* Load/save devices.json for persisting paired device metadata. */
json_t *ztc_tls_load_devices_json(const struct ztc_tls *tls);
bool ztc_tls_save_devices_json(const struct ztc_tls *tls, json_t *root);

#endif
