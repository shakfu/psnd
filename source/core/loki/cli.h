/* cli.h - Command-line argument parsing for loki editor
 *
 * This module extracts CLI parsing logic from the editor, enabling:
 * - Clean separation of configuration from execution
 * - Reusable argument parsing for different hosts
 * - Testable CLI logic
 */

#ifndef LOKI_CLI_H
#define LOKI_CLI_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * EditorCliArgs - Parsed command-line arguments for the editor.
 *
 * All string pointers reference argv memory (do not free).
 */
typedef struct {
    const char *filename;       /* File to open (NULL if none) */
    const char *soundfont_path; /* Path to soundfont for TinySoundFont (-sf) */
    const char *csound_path;    /* Path to CSD file for Csound (-cs) */
    const char *plugin_path;    /* Path to VST3/AU plugin (--plugin) */
    const char *plugin_log;     /* Path to plugin debug log (--plugin-log) */
    const char *web_host;       /* Web server bind address (--web-host, default 127.0.0.1) */
    int show_help;              /* User requested help (-h, --help) */
    int show_version;           /* User requested version (-v, --version) */
    int line_numbers;           /* Enable line numbers (--line-numbers) */
    int word_wrap;              /* Enable word wrap (--word-wrap) */
    int json_rpc;               /* Run in JSON-RPC mode (--json-rpc) */
    int json_rpc_single;        /* Single-shot JSON-RPC (--json-rpc-single) */
    int web_mode;               /* Run as web server (--web) */
    int web_port;               /* Web server port (--web-port, default 8080) */
    int web_open;               /* Open the tokenized URL in a browser (--web-open) */
    int native_mode;            /* Run with native webview (--native) */
    int rows;                   /* Screen rows for headless mode (--rows) */
    int cols;                   /* Screen cols for headless mode (--cols) */
    int osc_enabled;            /* Enable OSC server (--osc) */
    int osc_port;               /* OSC server port (--osc-port, default 7770) */
    const char *osc_send_host;  /* OSC broadcast host (--osc-send host:port) */
    const char *osc_send_port;  /* OSC broadcast port */
} EditorCliArgs;

/**
 * Parse command-line arguments for the editor.
 *
 * @param argc  Argument count
 * @param argv  Argument vector
 * @param args  Output: parsed arguments
 * @return 0 on success, -1 on error (message printed to stderr)
 */
int editor_cli_parse(int argc, char **argv, EditorCliArgs *args);

/**
 * Print usage information to stdout.
 */
void editor_cli_print_usage(void);

/**
 * Print version information to stdout.
 */
void editor_cli_print_version(void);

#ifdef __cplusplus
}
#endif

#endif /* LOKI_CLI_H */
