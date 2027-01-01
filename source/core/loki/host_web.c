/* host_web.c - Mongoose-based web server host implementation
 *
 * Provides HTTP/WebSocket server for browser-based editing.
 * Uses mongoose library for networking.
 *
 * WebSocket API (/ws):
 *   {"cmd": "event", "type": "key" | "mouse", ...}
 *   {"cmd": "resize", "rows": N, "cols": N}
 *   {"cmd": "snapshot"}
 *   {"cmd": "load", "filename": "..."}
 *   {"cmd": "quit"}
 *
 * Every request needs the session token. The page includes xterm.js, so / and
 * /ws are the only routes.
 */

#ifdef LOKI_WEB_HOST

#include "host_web.h"
#include "host.h"
#include "session.h"
#include "event.h"
#include "json.h"
#include "jsonrpc.h"
#include "lang_bridge.h"
#include "mongoose.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compat/thread.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#endif

/* Shared embedded HTML UI (also used by host_webview.cpp) */
#include "host_web_ui.h"

/* ======================= Constants ========================================= */

#define WEB_HOST_QUEUE_SIZE 256
#define WEB_HOST_DEFAULT_PORT 8080
#define WEB_HOST_POLL_MS 50

/* Default bind address. Loopback only: the editor exposes file access and code
 * evaluation, so it must not be reachable from the network unless the user
 * explicitly opts in with --web-host. */
#define WEB_HOST_DEFAULT_BIND "127.0.0.1"

/* Session token: 32 random alphanumeric chars + NUL. Required on
 * every request to stop other local users and cross-site requests from driving the editor. */
#define WEB_HOST_TOKEN_LEN 33

/* ======================= Web Host Data ===================================== */

typedef struct {
    struct mg_mgr mgr;              /* Mongoose event manager */
    struct mg_connection *listener; /* HTTP listener connection */
    struct mg_connection *ws_conn;  /* Active WebSocket connection (single client) */
    EditorSession *session;         /* Editor session (set by host loop) */

    /* Event queue from WebSocket */
    EditorEvent queue[WEB_HOST_QUEUE_SIZE];
    int queue_head;
    int queue_tail;
    psnd_mutex_t queue_mutex;

    /* Configuration */
    char bind_addr[64];             /* Bind address (default 127.0.0.1) */
    int port;                       /* Listening port */
    int running;                    /* Continue running flag */

    /* Access control */
    char token[WEB_HOST_TOKEN_LEN]; /* Per-session auth token */

    /* Render state */
    int needs_render;               /* Flag to push update to client */
} WebHostData;

/* ======================= Event Queue ======================================= */

static int web_host_queue_event(WebHostData *data, const EditorEvent *event) {
    psnd_mutex_lock(&data->queue_mutex);

    int next_tail = (data->queue_tail + 1) % WEB_HOST_QUEUE_SIZE;
    if (next_tail == data->queue_head) {
        psnd_mutex_unlock(&data->queue_mutex);
        return -1; /* Queue full */
    }

    data->queue[data->queue_tail] = *event;
    data->queue_tail = next_tail;

    psnd_mutex_unlock(&data->queue_mutex);
    return 0;
}

static int web_host_dequeue_event(WebHostData *data, EditorEvent *event) {
    psnd_mutex_lock(&data->queue_mutex);

    if (data->queue_head == data->queue_tail) {
        psnd_mutex_unlock(&data->queue_mutex);
        return -1; /* Queue empty */
    }

    *event = data->queue[data->queue_head];
    data->queue_head = (data->queue_head + 1) % WEB_HOST_QUEUE_SIZE;

    psnd_mutex_unlock(&data->queue_mutex);
    return 0;
}

/* ======================= WebSocket Message Processing ====================== */

/* Parse WebSocket JSON and queue appropriate event or handle command */
static void web_host_process_message(WebHostData *data, struct mg_connection *c,
                                     const char *msg, size_t len) {
    /* Parse JSON */
    char *json_str = malloc(len + 1);
    if (!json_str) return;
    memcpy(json_str, msg, len);
    json_str[len] = '\0';

    JsonValue cmd = json_parse(json_str);
    free(json_str);

    if (cmd.type == JSON_ERROR) {
        return;
    }

    const char *cmd_type = json_object_get_string(&cmd, "cmd");
    if (!cmd_type) {
        json_value_free(&cmd);
        return;
    }

    EditorEvent event = {0};

    if (strcmp(cmd_type, "event") == 0) {
        /* Key event: {"cmd": "event", "type": "key", "code": 105, "modifiers": 0} */
        const char *type = json_object_get_string(&cmd, "type");
        if (type && strcmp(type, "key") == 0) {
            int code = json_object_get_int(&cmd, "code", 0);
            int mods = json_object_get_int(&cmd, "modifiers", 0);

            event.type = EVENT_KEY;
            event.data.key.keycode = code;
            event.data.key.modifiers = (uint8_t)mods;
            web_host_queue_event(data, &event);
        } else if (type && strcmp(type, "mouse") == 0) {
            /* Mouse event: {"cmd": "event", "type": "mouse", "x": 10, "y": 5, "button": 0, "pressed": 1} */
            int x = json_object_get_int(&cmd, "x", 0);
            int y = json_object_get_int(&cmd, "y", 0);
            int button = json_object_get_int(&cmd, "button", 0);
            int pressed = json_object_get_int(&cmd, "pressed", 1);
            int mods = json_object_get_int(&cmd, "modifiers", 0);

            event.type = EVENT_MOUSE;
            event.data.mouse.x = x;
            event.data.mouse.y = y;
            event.data.mouse.button = button;
            event.data.mouse.pressed = pressed;
            event.data.mouse.modifiers = (uint8_t)mods;
            web_host_queue_event(data, &event);
        }
    } else if (strcmp(cmd_type, "resize") == 0) {
        /* Resize event: {"cmd": "resize", "rows": 24, "cols": 80} */
        int rows = json_object_get_int(&cmd, "rows", 24);
        int cols = json_object_get_int(&cmd, "cols", 80);

        event.type = EVENT_RESIZE;
        event.data.resize.rows = rows;
        event.data.resize.cols = cols;
        web_host_queue_event(data, &event);
    } else if (strcmp(cmd_type, "snapshot") == 0) {
        /* Snapshot request - mark for render */
        data->needs_render = 1;
    } else if (strcmp(cmd_type, "quit") == 0) {
        /* Quit event */
        event.type = EVENT_QUIT;
        web_host_queue_event(data, &event);
    } else if (strcmp(cmd_type, "load") == 0) {
        /* Load file via WebSocket */
        const char *filename = json_object_get_string(&cmd, "filename");
        if (filename) {
            FILE *f = fopen(filename, "r");
            if (f) {
                fseek(f, 0, SEEK_END);
                long size = ftell(f);
                fseek(f, 0, SEEK_SET);

                /* ftell returns -1 on a non-seekable stream (fifo, device),
                 * which would undersize the buffer and let fread overrun it. */
                char *content = size < 0 ? NULL : malloc((size_t)size + 1);
                if (content) {
                    size_t read = fread(content, 1, (size_t)size, f);
                    content[read] = '\0';

                    /* Build response */
                    JsonBuilder jb;
                    json_builder_init(&jb);
                    json_object_start(&jb);
                    json_kv_string(&jb, "type", "file");
                    json_kv_string(&jb, "filename", filename);
                    json_kv_string(&jb, "content", content);
                    json_object_end(&jb);

                    mg_ws_send(c, json_builder_get(&jb), strlen(json_builder_get(&jb)),
                              WEBSOCKET_OP_TEXT);
                    json_builder_free(&jb);
                    free(content);
                }
                fclose(f);
            } else {
                /* Send error */
                mg_ws_send(c, "{\"type\":\"error\",\"text\":\"File not found\"}",
                          40, WEBSOCKET_OP_TEXT);
            }
        }
    }

    json_value_free(&cmd);
}

/* Send ViewModel snapshot to WebSocket client */
static void web_host_send_snapshot(WebHostData *data) {
    if (!data->ws_conn || !data->session) return;

    EditorViewModel *vm = editor_session_snapshot(data->session);
    if (!vm) return;

    char *vm_json = jsonrpc_serialize_viewmodel(vm);
    editor_viewmodel_free(vm);

    if (!vm_json) return;

    /* Build response: {"type": "update", "viewmodel": ...} */
    size_t vm_len = strlen(vm_json);
    size_t total_len = vm_len + 32; /* Extra for wrapper */
    char *response = malloc(total_len);
    if (response) {
        snprintf(response, total_len, "{\"type\":\"update\",\"viewmodel\":%s}", vm_json);
        mg_ws_send(data->ws_conn, response, strlen(response), WEBSOCKET_OP_TEXT);
        free(response);
    }

    free(vm_json);
}

/* ======================= Access Control ==================================== */

/* Constant-time string compare, so a caller cannot recover the token by
 * timing successive guesses. */
static int web_host_secret_eq(const char *a, const char *b, size_t len) {
    unsigned char diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff |= (unsigned char)a[i] ^ (unsigned char)b[i];
    }
    return diff == 0;
}

/* Check the session token, supplied either as an "X-Psnd-Token" header or as a
 * "token" query parameter (browsers cannot set headers on a WebSocket
 * handshake, so the query form is required for /ws). */
static int web_host_token_ok(WebHostData *data, struct mg_http_message *hm) {
    char supplied[WEB_HOST_TOKEN_LEN];
    size_t want = strlen(data->token);

    struct mg_str *hdr = mg_http_get_header(hm, "X-Psnd-Token");
    if (hdr && hdr->len == want &&
        web_host_secret_eq(hdr->buf, data->token, want)) {
        return 1;
    }

    int n = mg_http_get_var(&hm->query, "token", supplied, sizeof(supplied));
    if (n == (int)want && web_host_secret_eq(supplied, data->token, want)) {
        return 1;
    }

    return 0;
}

/* Reject cross-origin WebSocket handshakes.
 *
 * A browser always sends Origin on a WebSocket handshake, so any request
 * carrying an Origin that is not our own is a page on another site trying to
 * drive this editor (cross-site WebSocket hijacking). Requests with no Origin
 * are non-browser clients, which cannot be used for that attack and are still
 * gated by the token. */
static int web_host_origin_ok(struct mg_http_message *hm) {
    struct mg_str *origin = mg_http_get_header(hm, "Origin");
    if (!origin) return 1; /* Non-browser client; token check still applies */

    struct mg_str *host = mg_http_get_header(hm, "Host");
    if (!host) return 0;

    /* Compare the authority portion of Origin ("scheme://authority") against
     * the Host header. */
    size_t prefix = 0;
    for (size_t i = 0; i + 3 <= origin->len; i++) {
        if (memcmp(origin->buf + i, "://", 3) == 0) {
            prefix = i + 3;
            break;
        }
    }
    if (prefix == 0) return 0; /* Malformed or opaque origin ("null") */

    struct mg_str authority = mg_str_n(origin->buf + prefix, origin->len - prefix);
    return mg_strcasecmp(authority, *host) == 0;
}

static void send_forbidden(struct mg_connection *c) {
    mg_http_reply(c, 403, "Content-Type: text/plain\r\n",
                  "Forbidden. Open the full URL that psnd printed, "
                  "including ?token=...\n");
}

/* mg_http_reply "%M" printer for the embedded page. */
static size_t print_page(void (*out)(char, void *), void *arg, va_list *ap) {
    size_t n = 0;
    (void)ap;
    for (size_t i = 0; i < EMBEDDED_HTML_PART_COUNT; i++) {
        n += mg_xprintf(out, arg, "%s", EMBEDDED_HTML_PARTS[i]);
    }
    return n;
}

/* ======================= Mongoose Event Handler ============================ */

static void web_host_handler(struct mg_connection *c, int ev, void *ev_data) {
    WebHostData *data = (WebHostData *)c->fn_data;

    if (ev == MG_EV_HTTP_MSG) {
        struct mg_http_message *hm = (struct mg_http_message *)ev_data;

        if (!web_host_token_ok(data, hm)) {
            send_forbidden(c);
            return;
        }

        /* This connection can drive the whole editor, so it must also be
         * same-origin. */
        if (mg_match(hm->uri, mg_str("/ws"), NULL)) {
            if (!web_host_origin_ok(hm)) {
                send_forbidden(c);
                return;
            }
            mg_ws_upgrade(c, hm, NULL);
            data->ws_conn = c;
            data->needs_render = 1; /* Send initial state */
            return;
        }

        if (mg_match(hm->uri, mg_str("/"), NULL)) {
            /* The URL carries the token: keep it out of caches and Referer. */
            mg_http_reply(c, 200,
                          "Content-Type: text/html\r\n"
                          "Cache-Control: no-store\r\n"
                          "Referrer-Policy: no-referrer\r\n",
                          "%M", print_page);
        } else {
            mg_http_reply(c, 404, "", "Not found\n");
        }

    } else if (ev == MG_EV_WS_MSG) {
        struct mg_ws_message *wm = (struct mg_ws_message *)ev_data;
        web_host_process_message(data, c, wm->data.buf, wm->data.len);

    } else if (ev == MG_EV_CLOSE) {
        if (c == data->ws_conn) {
            data->ws_conn = NULL;
        }
    }
}

/* ======================= EditorHost Interface ============================== */

static int web_host_read_event(EditorHost *host, EditorEvent *event, int timeout_ms) {
    WebHostData *data = (WebHostData *)host->data;

    /* Poll mongoose for network events */
    mg_mgr_poll(&data->mgr, timeout_ms > 0 ? timeout_ms : WEB_HOST_POLL_MS);

    /* Check if WebSocket delivered an event */
    if (web_host_dequeue_event(data, event) == 0) {
        /* Mark for render after event is processed */
        data->needs_render = 1;
        return 0; /* Got event */
    }

    return 1; /* Timeout */
}

static void web_host_render(EditorHost *host, EditorSession *session) {
    WebHostData *data = (WebHostData *)host->data;

    /* Store session reference for snapshot requests */
    data->session = session;

    /* Send snapshot only when flagged (after event processed) */
    if (data->needs_render && data->ws_conn) {
        web_host_send_snapshot(data);
        data->needs_render = 0;
    }
}

static int web_host_should_continue(EditorHost *host) {
    WebHostData *data = (WebHostData *)host->data;
    return data->running;
}

static void web_host_destroy(EditorHost *host) {
    if (!host) return;

    WebHostData *data = (WebHostData *)host->data;
    if (data) {
        data->running = 0;
        mg_mgr_free(&data->mgr);
        psnd_mutex_destroy(&data->queue_mutex);
        free(data);
    }
    free(host);
}

/* ======================= Public API ======================================== */

EditorHost *editor_host_web_create(const char *bind_addr, int port) {
    EditorHost *host = calloc(1, sizeof(EditorHost));
    if (!host) return NULL;

    WebHostData *data = calloc(1, sizeof(WebHostData));
    if (!data) {
        free(host);
        return NULL;
    }

    /* Initialize mutex */
    if (psnd_mutex_init(&data->queue_mutex) != 0) {
        free(data);
        free(host);
        return NULL;
    }

    data->port = port > 0 ? port : WEB_HOST_DEFAULT_PORT;
    data->running = 1;

    snprintf(data->bind_addr, sizeof(data->bind_addr), "%s",
             (bind_addr && bind_addr[0]) ? bind_addr : WEB_HOST_DEFAULT_BIND);

    /* Generate the per-session token before the listener starts accepting.
     * mg_random_str() returns its own buffer and so reports nothing about
     * entropy; mg_random() is the call that does, and it falls back to rand()
     * when /dev/urandom cannot be read. Probe it first and refuse to start,
     * rather than serving on a predictable token. */
    if (!mg_random(data->token, sizeof(data->token))) {
        fprintf(stderr, "Error: no secure RNG for the session token\n");
        psnd_mutex_destroy(&data->queue_mutex);
        free(data);
        free(host);
        return NULL;
    }
    mg_random_str(data->token, sizeof(data->token));

    /* Initialize mongoose */
    mg_mgr_init(&data->mgr);

    /* Build listen URL */
    char url[96];
    snprintf(url, sizeof(url), "http://%s:%d", data->bind_addr, data->port);

    /* Start HTTP listener */
    data->listener = mg_http_listen(&data->mgr, url, web_host_handler, data);
    if (!data->listener) {
        fprintf(stderr, "Error: Failed to bind to port %d\n", data->port);
        mg_mgr_free(&data->mgr);
        psnd_mutex_destroy(&data->queue_mutex);
        free(data);
        free(host);
        return NULL;
    }

    /* Set up host interface */
    host->read_event = web_host_read_event;
    host->render = web_host_render;
    host->should_continue = web_host_should_continue;
    host->destroy = web_host_destroy;
    host->data = data;

    return host;
}

int editor_host_web_get_port(EditorHost *host) {
    if (!host || !host->data) return -1;
    WebHostData *data = (WebHostData *)host->data;
    return data->port;
}

/* Hand `url` to the platform's default browser, without a shell: the URL
 * carries the session token and the bind address comes from the command line,
 * so nothing here is interpolated into a command string. Failure is silent
 * beyond a note - the URL has already been printed for the user to open. */
static void web_host_open_url(const char *url) {
#ifdef _WIN32
    if ((INT_PTR)ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL) <= 32) {
        fprintf(stderr, "Note: could not open a browser; open the URL above.\n");
    }
#else
#ifdef __APPLE__
    char *const argv[] = { (char *)"/usr/bin/open", (char *)url, NULL };
#else
    char *const argv[] = { (char *)"xdg-open", (char *)url, NULL };
#endif
    /* Double fork: the grandchild is reparented to init, so the opener is
     * never a zombie in a server that runs for hours and never waits. */
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "Note: could not open a browser; open the URL above.\n");
        return;
    }
    if (pid == 0) {
        if (fork() == 0) {
            /* xdg-open is chatty and would corrupt the terminal UI. */
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) close(devnull);
            }
            setsid();
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    /* Returns as soon as the intermediate exits, not when the browser does. */
    waitpid(pid, NULL, 0);
#endif
}

int editor_host_web_run(const char *bind_addr, int port, int open_browser,
                        const EditorConfig *config) {
    /* Register all languages before creating session */
    loki_lang_init();

    EditorHost *host = editor_host_web_create(bind_addr, port);
    if (!host) {
        return 1;
    }

    WebHostData *data = (WebHostData *)host->data;

    /* One URL for both the message and the browser: the token is only useful
     * to the client when it arrives with the address. */
    char url[160];
    snprintf(url, sizeof(url), "http://%s:%d/?token=%s",
             data->bind_addr, data->port, data->token);

    fprintf(stderr, "Web editor running at %s\n", url);
    if (strcmp(data->bind_addr, "127.0.0.1") != 0 &&
        strcmp(data->bind_addr, "localhost") != 0) {
        fprintf(stderr,
                "WARNING: bound to %s - reachable from the network. Anyone who\n"
                "         obtains the token above can run code as you.\n",
                data->bind_addr);
    }
    fprintf(stderr, "Press Ctrl-C to stop\n");
    fflush(stderr);

    /* After the listener is bound, so the browser cannot beat the server to
     * the port. */
    if (open_browser) web_host_open_url(url);

    int result = editor_host_run(host, config);

    host->destroy(host);
    return result;
}

#endif /* LOKI_WEB_HOST */
