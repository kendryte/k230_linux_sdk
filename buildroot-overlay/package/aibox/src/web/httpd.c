/*
 * The smallest HTTP server that can carry WebRTC signaling.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "httpd.h"

#define RECV_BUF_SIZE 16384 /* an SDP answer with a lot of candidates in it */
#define METHOD_MAX_LEN 16
#define PATH_MAX_LEN 256
#define QUERY_MAX_LEN 256

struct httpd {
	int fd;
	int running;
	httpd_handler handler;
	void *user;
	pthread_t thread;
};

/* strcasestr is a GNU extension; spelling it out keeps the file portable. */
static const char *ci_strstr(const char *hay, const char *needle)
{
	if (!*needle)
		return hay;
	for (; *hay; hay++) {
		const char *h = hay, *n = needle;
		while (*h && *n &&
		       tolower((unsigned char)*h) == tolower((unsigned char)*n)) {
			h++;
			n++;
		}
		if (!*n)
			return hay;
	}
	return NULL;
}

/*
 * Splits "METHOD /path?query HTTP/1.1\r\n...\r\n\r\nbody" into its parts.
 * @body points into @buf; nothing is copied.
 */
static int parse_request(const char *buf, int buf_len, char *method, char *path,
			 char *query, const char **body, int *body_len)
{
	const char *p = buf, *end = buf + buf_len;
	const char *header_end;
	int i, header_len;

	for (i = 0; p < end && *p != ' ' && i < METHOD_MAX_LEN - 1; i++)
		method[i] = *p++;
	method[i] = '\0';
	if (p >= end || *p != ' ')
		return -1;
	p++;

	for (i = 0; p < end && *p != ' ' && *p != '?' && i < PATH_MAX_LEN - 1; i++)
		path[i] = *p++;
	path[i] = '\0';

	query[0] = '\0';
	if (p < end && *p == '?') {
		p++;
		for (i = 0; p < end && *p != ' ' && i < QUERY_MAX_LEN - 1; i++)
			query[i] = *p++;
		query[i] = '\0';
	}

	header_end = strstr(buf, "\r\n\r\n");
	if (!header_end)
		return -1;
	header_len = (int)(header_end - buf) + 4;

	*body = buf + header_len;
	*body_len = buf_len - header_len;
	if (*body_len < 0)
		*body_len = 0;
	return 0;
}

/* Returns -1 once the peer is gone, so the caller can stop pushing. */
static int send_all(int fd, const char *data, int len)
{
	int off = 0;

	while (off < len) {
		ssize_t n = send(fd, data + off, (size_t)(len - off), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		off += (int)n;
	}
	return 0;
}

static void send_response(int fd, const struct httpd_response *res)
{
	char head[512];
	const char *text;
	int head_len;

	switch (res->status) {
	case 200: text = "OK"; break;
	case 204: text = "No Content"; break;
	case 400: text = "Bad Request"; break;
	case 404: text = "Not Found"; break;
	case 409: text = "Conflict"; break;
	case 500: text = "Internal Server Error"; break;
	case 503: text = "Service Unavailable"; break;
	default:  text = "Unknown"; break;
	}

	head_len = snprintf(head, sizeof(head),
			    "HTTP/1.1 %d %s\r\n"
			    "Content-Type: %s\r\n"
			    "Content-Length: %d\r\n"
			    "Cache-Control: no-store\r\n"
			    "Connection: close\r\n"
			    "Access-Control-Allow-Origin: *\r\n"
			    "Access-Control-Allow-Methods: GET, POST, PUT, OPTIONS\r\n"
			    "Access-Control-Allow-Headers: Content-Type\r\n"
			    "\r\n",
			    res->status, text,
			    res->content_type ? res->content_type : "text/plain",
			    res->body_len);

	if (send_all(fd, head, head_len) < 0)
		return;
	if (res->body && res->body_len > 0)
		send_all(fd, res->body, res->body_len);
}

/* Browsers send this before a cross-origin POST. */
static void send_preflight(int fd)
{
	static const char resp[] =
		"HTTP/1.1 204 No Content\r\n"
		"Connection: close\r\n"
		"Access-Control-Allow-Origin: *\r\n"
		"Access-Control-Allow-Methods: GET, POST, PUT, OPTIONS\r\n"
		"Access-Control-Allow-Headers: Content-Type\r\n"
		"\r\n";

	send_all(fd, resp, (int)sizeof(resp) - 1);
}

static void serve_one(struct httpd *h, int fd, const char *peer)
{
	char recv_buf[RECV_BUF_SIZE];
	char method[METHOD_MAX_LEN] = { 0 };
	char path[PATH_MAX_LEN] = { 0 };
	char query[QUERY_MAX_LEN] = { 0 };
	const char *body = NULL;
	int body_len = 0;
	int total = 0;

	/* A client that connects and then says nothing must not wedge us. */
	struct timeval tv = { 5, 0 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	while (total < RECV_BUF_SIZE - 1) {
		ssize_t n = recv(fd, recv_buf + total, RECV_BUF_SIZE - 1 - total, 0);
		const char *header_end, *cl;

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		total += (int)n;
		recv_buf[total] = '\0';

		header_end = strstr(recv_buf, "\r\n\r\n");
		if (!header_end)
			continue;

		/* Keep reading until the declared body has all arrived. */
		cl = ci_strstr(recv_buf, "Content-Length:");
		if (cl) {
			int header_len = (int)(header_end - recv_buf) + 4;
			int want = atoi(cl + strlen("Content-Length:"));
			if (total < header_len + want)
				continue;
		}
		break;
	}

	if (total <= 0)
		return;
	recv_buf[total] = '\0';

	if (parse_request(recv_buf, total, method, path, query, &body, &body_len) != 0)
		return;

	if (!strcmp(method, "OPTIONS")) {
		send_preflight(fd);
		return;
	}
	if (h->handler) {
		struct httpd_response res = { 200, "text/plain", "OK", 2 };

		h->handler(h->user, method, path, query, body, body_len, peer,
			   &res);
		send_response(fd, &res);
	}
}

static void *server_thread(void *arg)
{
	struct httpd *h = (struct httpd *)arg;

	while (__atomic_load_n(&h->running, __ATOMIC_ACQUIRE)) {
		struct sockaddr_in peer;
		socklen_t peer_len = sizeof(peer);
		char peer_ip[INET_ADDRSTRLEN] = { 0 };
		struct timeval sel_tv = { 1, 0 };
		fd_set rfds;
		int client;

		/* The 1 s poll is what lets httpd_stop() be a plain flag flip. */
		FD_ZERO(&rfds);
		FD_SET(h->fd, &rfds);
		if (select(h->fd + 1, &rfds, NULL, NULL, &sel_tv) <= 0)
			continue;

		client = accept(h->fd, (struct sockaddr *)&peer, &peer_len);
		if (client < 0)
			continue;

		if (!__atomic_load_n(&h->running, __ATOMIC_ACQUIRE)) {
			close(client);
			break;
		}

		if (!inet_ntop(AF_INET, &peer.sin_addr, peer_ip, sizeof(peer_ip)))
			peer_ip[0] = '\0';

		serve_one(h, client, peer_ip);
		close(client);
	}
	return NULL;
}

struct httpd *httpd_start(int port, httpd_handler handler, void *user)
{
	struct sockaddr_in addr;
	struct httpd *h;
	int opt = 1;

	h = (struct httpd *)calloc(1, sizeof(*h));
	if (!h)
		return NULL;

	h->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (h->fd < 0) {
		fprintf(stderr, "httpd: socket: %s\n", strerror(errno));
		free(h);
		return NULL;
	}
	setsockopt(h->fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = INADDR_ANY;
	addr.sin_port = htons((uint16_t)port);

	if (bind(h->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "httpd: bind port %d: %s\n", port, strerror(errno));
		close(h->fd);
		free(h);
		return NULL;
	}
	if (listen(h->fd, 8) < 0) {
		fprintf(stderr, "httpd: listen: %s\n", strerror(errno));
		close(h->fd);
		free(h);
		return NULL;
	}

	h->handler = handler;
	h->user = user;
	h->running = 1;

	if (pthread_create(&h->thread, NULL, server_thread, h) != 0) {
		fprintf(stderr, "httpd: pthread_create failed\n");
		close(h->fd);
		free(h);
		return NULL;
	}
	return h;
}

void httpd_stop(struct httpd *h)
{
	if (!h)
		return;
	__atomic_store_n(&h->running, 0, __ATOMIC_RELEASE);
	pthread_join(h->thread, NULL);
	close(h->fd);
	free(h);
}
