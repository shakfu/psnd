/* host_web.c - Web server host implementation
 *
 * Provides HTTP/WebSocket server for browser-based editing.
 * Uses the spore library, which accepts only clients on this machine.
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

#define _CRT_RAND_S /* rand_s, before stdlib.h */

#include "host_web.h"
#include "host.h"
#include "session.h"
#include "event.h"
#include "json.h"
#include "jsonrpc.h"
#include "lang_bridge.h"
#include "spore.h"
#include "spore_ws.h"

#include <errno.h>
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

/* A browser sends the cookies of every server on localhost to this one. */
#define WEB_HOST_MAX_HEADER (32 * 1024)

/* Session token: 32 hex digits + NUL. Required on every request to stop other
 * local users and cross-site requests from driving the editor. */
#define WEB_HOST_TOKEN_LEN 33

/* ======================= Web Host Data ===================================== */

typedef struct {
    spore_server *server;           /* HTTP server */
    spore_ws *ws;                   /* Latest WebSocket client; gets the updates */
    EditorSession *session;         /* Editor session (set by host loop) */

    /* Event queue from WebSocket */
    EditorEvent queue[WEB_HOST_QUEUE_SIZE];
    int queue_head;
    int queue_tail;
    psnd_mutex_t queue_mutex;

    /* Configuration */
    int port;                       /* Listening port */
    int running;                    /* Continue running flag */

    /* Access control */
    char token[WEB_HOST_TOKEN_LEN]; /* Per-session auth token */
    char origin_ip[40];             /* Our own origin, by address and by name */
    char origin_name[40];
    const char *origins[3];         /* The two above; spore keeps the pointer */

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
static void web_host_process_message(WebHostData *data, spore_ws *ws,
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

                    spore_ws_send(ws, SPORE_WS_TEXT, json_builder_get(&jb),
                                  strlen(json_builder_get(&jb)));
                    json_builder_free(&jb);
                    free(content);
                }
                fclose(f);
            } else {
                /* Send error */
                static const char err[] =
                    "{\"type\":\"error\",\"text\":\"File not found\"}";
                spore_ws_send(ws, SPORE_WS_TEXT, err, sizeof(err) - 1);
            }
        }
    }

    json_value_free(&cmd);
}

/* Send ViewModel snapshot to WebSocket client */
static void web_host_send_snapshot(WebHostData *data) {
    if (!data->ws || !data->session) return;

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
        spore_ws_send(data->ws, SPORE_WS_TEXT, response, strlen(response));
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

/* Check the "token" query parameter: a browser cannot add a header to a page
 * load or a WebSocket handshake. Replies with 403 if it is wrong. */
static int web_host_authorize(WebHostData *data, spore_req *req, spore_resp *resp) {
    static const char msg[] = "Forbidden. Open the full URL that psnd printed, "
                              "including ?token=...\n";
    char supplied[WEB_HOST_TOKEN_LEN];
    long n = spore_query_get(req, "token", supplied, sizeof(supplied));

    if (n == WEB_HOST_TOKEN_LEN - 1 &&
        web_host_secret_eq(supplied, data->token, (size_t)n)) {
        return 1;
    }
    spore_reply(resp, 403, "text/plain", msg, sizeof(msg) - 1);
    return 0;
}

/* Fill `token` with random hex digits. Returns -1 without a secure source,
 * rather than serving on a predictable token. */
static int web_host_make_token(char token[WEB_HOST_TOKEN_LEN]) {
    unsigned char bytes[(WEB_HOST_TOKEN_LEN - 1) / 2];
#ifdef _WIN32
    for (size_t i = 0; i < sizeof(bytes); i++) {
        unsigned int r;
        if (rand_s(&r) != 0) return -1;
        bytes[i] = (unsigned char)r;
    }
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    size_t n = fread(bytes, 1, sizeof(bytes), f);
    fclose(f);
    if (n != sizeof(bytes)) return -1;
#endif
    for (size_t i = 0; i < sizeof(bytes); i++) {
        snprintf(token + 2 * i, 3, "%02x", bytes[i]);
    }
    return 0;
}

/* ======================= Routes ============================================ */

static void web_host_on_message(spore_ws *ws, int type, char *msg, size_t len,
                                void *ud) {
    (void)type;
    web_host_process_message((WebHostData *)ud, ws, msg, len);
}

static void web_host_on_close(spore_ws *ws, int code, void *ud) {
    WebHostData *data = (WebHostData *)ud;
    (void)code;
    if (ws == data->ws) data->ws = NULL;
    spore_ws_release(ws);
}

/* This connection can drive the whole editor. spore has checked its Origin
 * against the two in editor_host_web_create(). */
static void web_host_route_ws(spore_req *req, spore_resp *resp, void *ud) {
    WebHostData *data = (WebHostData *)ud;
    static const spore_ws_config config = {
        .on_message = web_host_on_message,
        .on_close = web_host_on_close,
    };
    if (!web_host_authorize(data, req, resp)) return;

    spore_ws *ws = spore_ws_accept(req, resp, &config, data);
    if (!ws) return;
    data->ws = ws;
    data->needs_render = 1; /* Send initial state */
}

static void web_host_route_page(spore_req *req, spore_resp *resp, void *ud) {
    if (!web_host_authorize((WebHostData *)ud, req, resp)) return;

    spore_buf page = {0};
    for (size_t i = 0; i < EMBEDDED_HTML_PART_COUNT; i++) {
        spore_buf_puts(&page, EMBEDDED_HTML_PARTS[i]);
    }
    if (page.err) {
        spore_reply(resp, 500, "text/plain", "Out of memory\n", 14);
    } else {
        /* The URL carries the token: keep it out of caches and Referer. */
        spore_set_header(resp, "Cache-Control", "no-store");
        spore_set_header(resp, "Referrer-Policy", "no-referrer");
        spore_reply(resp, 200, "text/html", page.ptr, page.len);
    }
    spore_buf_free(&page);
}

static void web_host_route_other(spore_req *req, spore_resp *resp, void *ud) {
    if (!web_host_authorize((WebHostData *)ud, req, resp)) return;
    spore_reply(resp, 404, "text/plain", "Not found\n", 10);
}

/* ======================= EditorHost Interface ============================== */

static int web_host_read_event(EditorHost *host, EditorEvent *event, int timeout_ms) {
    WebHostData *data = (WebHostData *)host->data;

    /* Serve network events */
    if (spore_poll(data->server, timeout_ms > 0 ? timeout_ms : WEB_HOST_POLL_MS) != 0) {
        fprintf(stderr, "Error: web server: %s\n", strerror(errno));
        data->running = 0;
        return 1;
    }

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
    if (data->needs_render && data->ws) {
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
        spore_free(data->server); /* Calls web_host_on_close */
        psnd_mutex_destroy(&data->queue_mutex);
        free(data);
    }
    free(host);
}

/* ======================= Public API ======================================== */

EditorHost *editor_host_web_create(int port) {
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

    if (web_host_make_token(data->token) != 0) {
        fprintf(stderr, "Error: no secure random source for the session token\n");
        goto fail;
    }

    /* By default spore also accepts pages of other servers on localhost. */
    snprintf(data->origin_ip, sizeof(data->origin_ip),
             "http://127.0.0.1:%d", data->port);
    snprintf(data->origin_name, sizeof(data->origin_name),
             "http://localhost:%d", data->port);
    data->origins[0] = data->origin_ip;
    data->origins[1] = data->origin_name;
    spore_config config = {
        .port = (uint16_t)data->port,
        .origins = data->origins,
        .origins_only = 1,
        .max_header = WEB_HOST_MAX_HEADER,
    };

    data->server = spore_new(&config);
    if (!data->server) {
        fprintf(stderr, "Error: cannot listen on port %d: %s\n", data->port,
                strerror(errno));
        goto fail;
    }
    if (spore_route(data->server, "GET", "/ws", web_host_route_ws, data) != 0 ||
        spore_route(data->server, "GET", "/", web_host_route_page, data) != 0 ||
        spore_route(data->server, NULL, "*", web_host_route_other, data) != 0) {
        fprintf(stderr, "Error: out of memory\n");
        goto fail;
    }

    /* Set up host interface */
    host->read_event = web_host_read_event;
    host->render = web_host_render;
    host->should_continue = web_host_should_continue;
    host->destroy = web_host_destroy;
    host->data = data;

    return host;

fail:
    spore_free(data->server);
    psnd_mutex_destroy(&data->queue_mutex);
    free(data);
    free(host);
    return NULL;
}

int editor_host_web_get_port(EditorHost *host) {
    if (!host || !host->data) return -1;
    WebHostData *data = (WebHostData *)host->data;
    return data->port;
}

/* Hand `url` to the platform's default browser, without a shell: the URL
 * carries the session token, and other users can read a command line. Failure is silent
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

int editor_host_web_run(int port, int open_browser,
                        const EditorConfig *config) {
    /* Register all languages before creating session */
    loki_lang_init();

    EditorHost *host = editor_host_web_create(port);
    if (!host) {
        return 1;
    }

    WebHostData *data = (WebHostData *)host->data;

    /* One URL for both the message and the browser: the token is only useful
     * to the client when it arrives with the address. */
    char url[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/?token=%s",
             data->port, data->token);

    fprintf(stderr, "Web editor running at %s\n", url);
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
