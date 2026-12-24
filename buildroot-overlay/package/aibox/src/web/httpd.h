/*
 * The smallest HTTP server that can carry WebRTC signaling.
 *
 * One connection at a time, no keep-alive, no chunked encoding: signaling is
 * a handful of short requests at the start of a session and nothing after,
 * so there is no reason for this to be any bigger than it is.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_HTTPD_H
#define AIBOX_WEB_HTTPD_H

#ifdef __cplusplus
extern "C" {
#endif

struct httpd;

struct httpd_response {
	int status; /* 200, 400, 404, 500 - others come out as "Unknown" */
	const char *content_type;
	const char *body;
	int body_len;
};

/*
 * One request, handed to the handler on the server thread.
 *
 * @query is whatever followed the '?' in the request line, "" when there was
 * none. @body is not null terminated; @body_len says how much of it there is.
 * @peer is the dotted-quad address the request came from.
 *
 * The handler fills @res in. Whatever it points @res->body at only has to
 * stay alive until the handler returns, because the reply is sent before the
 * next request is read - a single threaded server is allowed that.
 */
typedef void (*httpd_handler)(void *user, const char *method, const char *path,
			      const char *query, const char *body, int body_len,
			      const char *peer, struct httpd_response *res);

/* Null when the port could not be taken, which is the usual way to find out
 * that something else is already on it. */
struct httpd *httpd_start(int port, httpd_handler handler, void *user);

void httpd_stop(struct httpd *h);

#ifdef __cplusplus
}
#endif

#endif /* AIBOX_WEB_HTTPD_H */
