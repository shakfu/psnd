/* host_web.h - Web server host interface for running the editor
 *
 * This module provides a mongoose-based HTTP/WebSocket host, enabling:
 * - Browser-based editing via an xterm.js frontend
 * - JSON-RPC over WebSocket for event handling
 * - Snapshot-based rendering pushed to connected clients
 *
 * Build with -DBUILD_WEB_HOST=ON to enable this module.
 */

#ifndef LOKI_HOST_WEB_H
#define LOKI_HOST_WEB_H

#include "host.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef LOKI_WEB_HOST

/**
 * Create a web server host for browser-based editing.
 *
 * The web host:
 * - Starts an HTTP server on the specified port
 * - Serves the embedded UI at /
 * - Accepts WebSocket connections at /ws
 * - Translates JSON-RPC commands to EditorEvents
 * - Broadcasts ViewModel snapshots to connected clients
 *
 * Access control: a random per-session token is generated at creation and
 * required on every request; WebSocket handshakes must also be same-origin.
 *
 * @param bind_addr Address to bind (NULL or empty for "127.0.0.1"). Use
 *                  "0.0.0.0" only to deliberately expose the editor.
 * @param port      Port to listen on (e.g., 8080)
 * @return Host instance, or NULL on error
 */
EditorHost *editor_host_web_create(const char *bind_addr, int port);

/**
 * Get the port the web host is listening on.
 *
 * Useful when port 0 was specified (OS assigns port).
 *
 * @param host  Web host instance
 * @return Port number, or -1 on error
 */
int editor_host_web_get_port(EditorHost *host);

/**
 * Run the web host main loop.
 *
 * This is a convenience function that creates a session and runs until
 * the session quits or an error occurs. It prints the URL to stdout.
 *
 * @param bind_addr    Address to bind (NULL or empty for "127.0.0.1")
 * @param port         Port to listen on
 * @param open_browser Non-zero to hand the tokenized URL to the default browser
 * @param config       Session configuration
 * @return Exit code (0 on success)
 */
int editor_host_web_run(const char *bind_addr, int port, int open_browser,
                        const EditorConfig *config);

#endif /* LOKI_WEB_HOST */

#ifdef __cplusplus
}
#endif

#endif /* LOKI_HOST_WEB_H */
