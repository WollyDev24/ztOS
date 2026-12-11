// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "daemon_tls.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool mkdir_p(const char *path, mode_t mode)
{
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s", path);
	size_t len = strlen(tmp);
	if (len == 0)
		return false;
	if (tmp[len - 1] == '/')
		tmp[len - 1] = 0;
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = 0;
			if (mkdir(tmp, mode) < 0 && errno != EEXIST)
				return false;
			*p = '/';
		}
	}
	return mkdir(tmp, mode) == 0 || errno == EEXIST;
}

static bool valid_device_id(const char *id)
{
	if (!id)
		return false;
	size_t len = strlen(id);
	if (len < 32 || len > 38)
		return false;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)id[i];
		if (!(isalnum(c) || c == '_' || c == '-'))
			return false;
	}
	return true;
}

static void generate_device_id(char out[64])
{
	unsigned char buf[16];
	if (RAND_bytes(buf, sizeof(buf)) != 1) {
		for (size_t i = 0; i < sizeof(buf); i++)
			buf[i] = (unsigned char)(rand() & 0xff);
	}
	for (size_t i = 0; i < sizeof(buf); i++)
		snprintf(out + i * 2, 3, "%02x", buf[i]);
	out[32] = 0;
}

static void default_device_name(char out[64])
{
	char host[128] = "ztOS";
	if (gethostname(host, sizeof(host) - 1) == 0 && host[0]) {
		host[sizeof(host) - 1] = 0;
		char *dot = strchr(host, '.');
		if (dot)
			*dot = 0;
	}
	ztc_sanitize_device_name(host, out, 64);
}

static bool write_json_atomic(const char *path, json_t *obj)
{
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	if (json_dump_file(obj, tmp, JSON_INDENT(2)) != 0)
		return false;
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

bool ztc_tls_save_config(const struct ztc_tls *tls)
{
	json_t *root = json_object();
	json_object_set_new(root, "deviceId", json_string(tls->device_id));
	json_object_set_new(root, "deviceName", json_string(tls->device_name));
	json_object_set_new(root, "notify_forward", json_boolean(tls->notify_forward));
	json_t *hosts = json_array();
	for (int i = 0; i < tls->n_hosts; i++)
		json_array_append_new(hosts, json_string(tls->hosts[i]));
	json_object_set_new(root, "hosts", hosts);
	bool ok = write_json_atomic(tls->config_path, root);
	json_decref(root);
	return ok;
}

bool ztc_tls_add_host(struct ztc_tls *tls, const char *host)
{
	if (!host || !host[0])
		return false;
	char clean[128];
	size_t o = 0;
	for (const char *p = host; *p && o + 1 < sizeof(clean); p++) {
		if (!isspace((unsigned char)*p))
			clean[o++] = *p;
	}
	clean[o] = 0;
	if (!clean[0])
		return false;
	for (int i = 0; i < tls->n_hosts; i++) {
		if (strcmp(tls->hosts[i], clean) == 0)
			return true;
	}
	if (tls->n_hosts >= ZTC_MAX_HOSTS)
		return false;
	ztc_strlcpy(tls->hosts[tls->n_hosts++], clean, sizeof(tls->hosts[0]));
	return ztc_tls_save_config(tls);
}

bool ztc_tls_remove_host(struct ztc_tls *tls, const char *host)
{
	if (!host || !host[0])
		return false;
	for (int i = 0; i < tls->n_hosts; i++) {
		if (strcmp(tls->hosts[i], host) == 0) {
			for (int j = i; j + 1 < tls->n_hosts; j++)
				ztc_strlcpy(tls->hosts[j], tls->hosts[j + 1], sizeof(tls->hosts[0]));
			tls->n_hosts--;
			return ztc_tls_save_config(tls);
		}
	}
	return false;
}

static bool load_or_create_cert(struct ztc_tls *tls)
{
	FILE *cf = fopen(tls->cert_path, "r");
	FILE *kf = fopen(tls->key_path, "r");
	if (cf && kf) {
		tls->local_cert = PEM_read_X509(cf, NULL, NULL, NULL);
		tls->local_key = PEM_read_PrivateKey(kf, NULL, NULL, NULL);
		fclose(cf);
		fclose(kf);
		if (tls->local_cert && tls->local_key)
			return true;
		X509_free(tls->local_cert);
		EVP_PKEY_free(tls->local_key);
		tls->local_cert = NULL;
		tls->local_key = NULL;
	} else {
		if (cf) fclose(cf);
		if (kf) fclose(kf);
	}

	EVP_PKEY *pkey = EVP_RSA_gen(2048);
	if (!pkey)
		return false;

	X509 *cert = X509_new();
	if (!cert) {
		EVP_PKEY_free(pkey);
		return false;
	}
	X509_set_version(cert, 2);

	uint64_t serial = 1;
	if (RAND_bytes((unsigned char *)&serial, sizeof(serial)) == 1)
		serial &= 0x7fffffffffffffffULL;
	if (serial == 0)
		serial = 1;
	ASN1_INTEGER_set_uint64(X509_get_serialNumber(cert), serial);

	X509_gmtime_adj(X509_getm_notBefore(cert), -86400L);
	X509_gmtime_adj(X509_getm_notAfter(cert), 10L * 365L * 86400L);
	X509_set_pubkey(cert, pkey);

	X509_NAME *name = X509_NAME_new();
	if (!name) {
		X509_free(cert);
		EVP_PKEY_free(pkey);
		return false;
	}
	X509_NAME_add_entry_by_txt(name, "O", MBSTRING_ASC, (const unsigned char *)"ztOS", -1, -1, 0);
	X509_NAME_add_entry_by_txt(name, "OU", MBSTRING_ASC, (const unsigned char *)"KDE Connect", -1, -1, 0);
	X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)tls->device_id, -1, -1, 0);
	X509_set_subject_name(cert, name);
	X509_set_issuer_name(cert, name);
	X509_NAME_free(name);

	if (X509_sign(cert, pkey, EVP_sha256()) <= 0) {
		X509_free(cert);
		EVP_PKEY_free(pkey);
		return false;
	}

	int kfd = open(tls->key_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (kfd < 0) {
		X509_free(cert);
		EVP_PKEY_free(pkey);
		return false;
	}
	FILE *out_kf = fdopen(kfd, "w");
	if (!out_kf || !PEM_write_PrivateKey(out_kf, pkey, NULL, NULL, 0, NULL, NULL)) {
		if (out_kf) fclose(out_kf); else close(kfd);
		X509_free(cert);
		EVP_PKEY_free(pkey);
		return false;
	}
	fclose(out_kf);

	FILE *out_cf = fopen(tls->cert_path, "w");
	if (!out_cf || !PEM_write_X509(out_cf, cert)) {
		if (out_cf) fclose(out_cf);
		X509_free(cert);
		EVP_PKEY_free(pkey);
		return false;
	}
	fclose(out_cf);

	tls->local_cert = cert;
	tls->local_key = pkey;
	return true;
}

static int verify_cb(int preverify_ok, X509_STORE_CTX *ctx)
{
	if (preverify_ok)
		return 1;
	int err = X509_STORE_CTX_get_error(ctx);
	switch (err) {
	case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
	case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
	case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
	case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
	case X509_V_ERR_CERT_UNTRUSTED:
		return 1;
	default:
		return 0;
	}
}

static SSL_CTX *make_ctx(const struct ztc_tls *tls, bool server)
{
	const SSL_METHOD *method = server ? TLS_server_method() : TLS_client_method();
	SSL_CTX *ctx = SSL_CTX_new(method);
	if (!ctx)
		return NULL;
	SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
	SSL_CTX_set_options(ctx, SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 | SSL_OP_NO_TICKET);
	SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
	if (SSL_CTX_use_certificate(ctx, tls->local_cert) != 1 ||
	    SSL_CTX_use_PrivateKey(ctx, tls->local_key) != 1 ||
	    SSL_CTX_check_private_key(ctx) != 1) {
		SSL_CTX_free(ctx);
		return NULL;
	}
	SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, verify_cb);
	SSL_CTX_set_verify_depth(ctx, 2);
	return ctx;
}

bool ztc_tls_init(struct ztc_tls *tls, const char *config_dir, const char *override_name)
{
	memset(tls, 0, sizeof(*tls));
	if (config_dir && config_dir[0]) {
		ztc_strlcpy(tls->config_dir, config_dir, sizeof(tls->config_dir));
	} else {
		const char *xdg = getenv("XDG_CONFIG_HOME");
		const char *home = getenv("HOME");
		if (xdg && xdg[0])
			snprintf(tls->config_dir, sizeof(tls->config_dir), "%s/ztconnect", xdg);
		else
			snprintf(tls->config_dir, sizeof(tls->config_dir), "%s/.config/ztconnect", home ? home : "/tmp");
	}
	snprintf(tls->trusted_dir, sizeof(tls->trusted_dir), "%s/trusted", tls->config_dir);
	snprintf(tls->cert_path, sizeof(tls->cert_path), "%s/cert.pem", tls->config_dir);
	snprintf(tls->key_path, sizeof(tls->key_path), "%s/key.pem", tls->config_dir);
	snprintf(tls->config_path, sizeof(tls->config_path), "%s/config.json", tls->config_dir);
	snprintf(tls->devices_path, sizeof(tls->devices_path), "%s/devices.json", tls->config_dir);
	snprintf(tls->notify_apps_path, sizeof(tls->notify_apps_path), "%s/notify_apps.json", tls->config_dir);

	if (!mkdir_p(tls->config_dir, 0700) || !mkdir_p(tls->trusted_dir, 0700))
		return false;

	tls->notify_forward = true;
	bool need_save = false;
	json_error_t jerr;
	json_t *cfg = json_load_file(tls->config_path, 0, &jerr);
	if (cfg && json_is_object(cfg)) {
		const char *id = json_string_value(json_object_get(cfg, "deviceId"));
		const char *name = json_string_value(json_object_get(cfg, "deviceName"));
		json_t *nf = json_object_get(cfg, "notify_forward");
		if (json_is_boolean(nf))
			tls->notify_forward = json_boolean_value(nf);
		if (valid_device_id(id)) {
			ztc_strlcpy(tls->device_id, id, sizeof(tls->device_id));
		} else {
			generate_device_id(tls->device_id);
			need_save = true;
		}
		if (name && name[0]) {
			ztc_sanitize_device_name(name, tls->device_name, sizeof(tls->device_name));
		} else {
			default_device_name(tls->device_name);
			need_save = true;
		}
		json_t *hosts = json_object_get(cfg, "hosts");
		if (json_is_array(hosts)) {
			size_t idx;
			json_t *val;
			json_array_foreach(hosts, idx, val) {
				const char *h = json_string_value(val);
				if (h && h[0] && tls->n_hosts < ZTC_MAX_HOSTS)
					ztc_strlcpy(tls->hosts[tls->n_hosts++], h, sizeof(tls->hosts[0]));
			}
		}
	} else {
		generate_device_id(tls->device_id);
		default_device_name(tls->device_name);
		need_save = true;
	}
	if (cfg)
		json_decref(cfg);

	if (override_name && override_name[0]) {
		ztc_sanitize_device_name(override_name, tls->device_name, sizeof(tls->device_name));
		need_save = true;
	}
	if (need_save)
		ztc_tls_save_config(tls);

	if (!load_or_create_cert(tls)) {
		ztc_tls_cleanup(tls);
		return false;
	}
	tls->server_ctx = make_ctx(tls, true);
	tls->client_ctx = make_ctx(tls, false);
	if (!tls->server_ctx || !tls->client_ctx) {
		ztc_tls_cleanup(tls);
		return false;
	}
	return true;
}

void ztc_tls_cleanup(struct ztc_tls *tls)
{
	if (tls->server_ctx)
		SSL_CTX_free(tls->server_ctx);
	if (tls->client_ctx)
		SSL_CTX_free(tls->client_ctx);
	if (tls->local_cert)
		X509_free(tls->local_cert);
	if (tls->local_key)
		EVP_PKEY_free(tls->local_key);
	tls->server_ctx = NULL;
	tls->client_ctx = NULL;
	tls->local_cert = NULL;
	tls->local_key = NULL;
}

static void trusted_path(const struct ztc_tls *tls, const char *device_id, char *out, size_t size)
{
	if (!valid_device_id(device_id)) {
		out[0] = 0;
		return;
	}
	snprintf(out, size, "%s/%s.pem", tls->trusted_dir, device_id);
}

bool ztc_tls_is_trusted(const struct ztc_tls *tls, const char *device_id)
{
	char path[620];
	trusted_path(tls, device_id, path, sizeof(path));
	return path[0] && access(path, R_OK) == 0;
}

X509 *ztc_tls_load_trusted_cert(const struct ztc_tls *tls, const char *device_id)
{
	char path[620];
	trusted_path(tls, device_id, path, sizeof(path));
	if (!path[0])
		return NULL;
	FILE *f = fopen(path, "r");
	if (!f)
		return NULL;
	X509 *cert = PEM_read_X509(f, NULL, NULL, NULL);
	fclose(f);
	return cert;
}

bool ztc_tls_save_trusted_cert(const struct ztc_tls *tls, const char *device_id, X509 *cert)
{
	if (!cert)
		return false;
	char path[620], tmp[630];
	trusted_path(tls, device_id, path, sizeof(path));
	if (!path[0])
		return false;
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f)
		return false;
	bool ok = PEM_write_X509(f, cert) == 1;
	fclose(f);
	if (!ok || rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

bool ztc_tls_remove_trusted_cert(const struct ztc_tls *tls, const char *device_id)
{
	char path[620];
	trusted_path(tls, device_id, path, sizeof(path));
	if (!path[0])
		return false;
	return unlink(path) == 0 || errno == ENOENT;
}

bool ztc_tls_certs_equal(X509 *a, X509 *b)
{
	if (!a || !b)
		return false;
	unsigned char *da = NULL, *db = NULL;
	int la = i2d_X509(a, &da);
	int lb = i2d_X509(b, &db);
	bool eq = la > 0 && la == lb && memcmp(da, db, (size_t)la) == 0;
	OPENSSL_free(da);
	OPENSSL_free(db);
	return eq;
}

bool ztc_tls_verify_peer(const struct ztc_tls *tls, SSL *ssl, const char *device_id, X509 **out_peer)
{
	X509 *peer = SSL_get1_peer_certificate(ssl);
	if (!peer)
		return false;
	if (ztc_tls_is_trusted(tls, device_id)) {
		X509 *pinned = ztc_tls_load_trusted_cert(tls, device_id);
		bool ok = pinned && ztc_tls_certs_equal(peer, pinned);
		X509_free(pinned);
		if (!ok) {
			X509_free(peer);
			return false;
		}
	}
	if (out_peer)
		*out_peer = peer;
	else
		X509_free(peer);
	return true;
}

bool ztc_verification_key(X509 *local, X509 *peer, int64_t timestamp, char out[16])
{
	if (!local || !peer)
		return false;
	const X509_PUBKEY *pa = X509_get_X509_PUBKEY(local);
	const X509_PUBKEY *pb = X509_get_X509_PUBKEY(peer);
	if (!pa || !pb)
		return false;

	unsigned char *da = NULL, *db = NULL;
	int la = i2d_X509_PUBKEY((X509_PUBKEY *)pa, &da);
	int lb = i2d_X509_PUBKEY((X509_PUBKEY *)pb, &db);
	if (la <= 0 || lb <= 0 || !da || !db) {
		OPENSSL_free(da);
		OPENSSL_free(db);
		return false;
	}

	/* Upstream KDE Connect PairingHandler::verificationKey sorts descending: if (a < b) swap(a, b) */
	int minl = la < lb ? la : lb;
	int cmp = memcmp(da, db, (size_t)minl);
	if (cmp == 0)
		cmp = (la < lb) ? -1 : (la > lb ? 1 : 0);

	const unsigned char *first = da, *second = db;
	int lfirst = la, lsecond = lb;
	if (cmp < 0) {
		first = db;
		lfirst = lb;
		second = da;
		lsecond = la;
	}

	char ts_buf[32];
	int ts_len = snprintf(ts_buf, sizeof(ts_buf), "%lld", (long long)timestamp);

	EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
	unsigned char digest[EVP_MAX_MD_SIZE];
	unsigned int dlen = 0;
	bool ok = mdctx &&
		EVP_DigestInit_ex(mdctx, EVP_sha256(), NULL) == 1 &&
		EVP_DigestUpdate(mdctx, first, (size_t)lfirst) == 1 &&
		EVP_DigestUpdate(mdctx, second, (size_t)lsecond) == 1 &&
		EVP_DigestUpdate(mdctx, ts_buf, (size_t)ts_len) == 1 &&
		EVP_DigestFinal_ex(mdctx, digest, &dlen) == 1 &&
		dlen >= 4;
	EVP_MD_CTX_free(mdctx);
	OPENSSL_free(da);
	OPENSSL_free(db);
	if (!ok)
		return false;

	for (int i = 0; i < 4; i++)
		snprintf(out + i * 2, 3, "%02X", digest[i]);
	out[8] = 0;
	return true;
}

json_t *ztc_tls_load_devices_json(const struct ztc_tls *tls)
{
	json_error_t err;
	json_t *root = json_load_file(tls->devices_path, 0, &err);
	if (!root || !json_is_object(root)) {
		if (root)
			json_decref(root);
		return json_object();
	}
	return root;
}

bool ztc_tls_save_devices_json(const struct ztc_tls *tls, json_t *root)
{
	return write_json_atomic(tls->devices_path, root);
}
