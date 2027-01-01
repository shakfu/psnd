/**
 * @file repl.c
 * @brief MHS (Micro Haskell MIDI) REPL and play mode entry points.
 *
 * Provides mhs_repl_main() and mhs_play_main() for psnd CLI dispatch.
 * These wrap the MicroHs main() with appropriate arguments for MIDI support.
 *
 * psnd embeds MHS libraries using VFS (Virtual File System). The VFS
 * intercepts file operations and serves embedded content from memory,
 * making psnd mhs fully self-contained with ~2s startup time.
 *
 * For compilation to executable (-o without .c extension), files are
 * extracted to a temp directory since cc needs real filesystem access.
 *
 * CLI flags for psnd integration:
 *   --virtual NAME   Create virtual MIDI port with given name
 *   -sf PATH         Load soundfont and use built-in synth
 *   -p N             Open MIDI port by index
 *   -l, --list       List available MIDI ports
 *   -v, --verbose    Verbose output
 *
 * Interactive REPL features (via stdin pipe interposition):
 *   - Syntax-highlighted input
 *   - Shared psnd commands (:help, :stop, :panic, :list, etc.)
 *   - Tab completion for Haskell keywords
 *   - History persistence
 *   - Ableton Link callback polling
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifndef _WIN32
#include <unistd.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/socket.h>
#if defined(__APPLE__) || defined(__FreeBSD__)
#include <util.h>
#else
#include <pty.h>
#endif
#endif

#include "vfs.h"
#include "mhs_cache.h"
#include "midi_ffi.h"

/* psnd core headers */
#include "psnd.h"       /* from source/core/include */
#include "repl.h"       /* from source/core */
#include "loki/core.h"
#include "loki/internal.h"
#include "loki/syntax.h"
#include "loki/soundfont.h"
#include "loki/repl_helpers.h"
#include "shared/repl_commands.h"

/* How long MicroHs may take to print its first prompt */
#define MHS_START_TIMEOUT_MS 20000

/* Set in the REPL's child process, which runs MicroHs on the PTY */
#define MHS_REPL_CHILD_ENV "PSND_MHS_REPL_CHILD"

/* How long one input line may take before psnd prompts again anyway */
#define MHS_OUTPUT_TIMEOUT_MS 5000

/* SharedContext integration for TSF/Csound/Link support */
#include "shared/context.h"
#include "shared/audio/audio.h"

#ifdef BUILD_FLUID_BACKEND
#define builtin_synth_init()            shared_fluid_init()
#define builtin_synth_load_soundfont(p) shared_fluid_load_soundfont(p)
#define builtin_synth_enable()          shared_fluid_enable()
#else
#define builtin_synth_init()            shared_tsf_init()
#define builtin_synth_load_soundfont(p) shared_tsf_load_soundfont(p)
#define builtin_synth_enable()          shared_tsf_enable()
#endif

/* Global SharedContext for REPL mode */
static struct SharedContext *g_mhs_repl_shared = NULL;

/* External setter from midi_ffi.c */
extern void midi_ffi_set_shared(struct SharedContext *ctx);

/* Guard g_mhs_repl_shared against the REPL's command thread */
extern void midi_ffi_lock(void);
extern void midi_ffi_unlock(void);

/* Forward declaration of MicroHs main */
extern int mhs_main(int argc, char **argv);

int mhs_repl_main(int argc, char **argv);

/* ============================================================================
 * CLI Argument Parsing
 * ============================================================================ */

typedef struct {
    const char *virtual_name;
    const char *soundfont_path;
    int port_index;
    int list_ports;
    int verbose;
    int show_help;
    /* Remaining args for MHS */
    int mhs_argc;
    char **mhs_argv;
} MhsReplArgs;

/**
 * @brief Parse CLI arguments, separating psnd flags from MHS flags.
 */
static void parse_mhs_args(MhsReplArgs *args, int argc, char **argv) {
    memset(args, 0, sizeof(*args));
    args->port_index = -1;

    /* Allocate space for MHS args (worst case: all args go to MHS) */
    args->mhs_argv = malloc((argc + 1) * sizeof(char *));
    args->mhs_argc = 0;

    for (int i = 0; i < argc; i++) {
        /* psnd-specific flags */
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            args->show_help = 1;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            args->verbose = 1;
        } else if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--list") == 0) {
            args->list_ports = 1;
        } else if (strcmp(argv[i], "--virtual") == 0 && i + 1 < argc) {
            args->virtual_name = argv[++i];
        } else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--port") == 0) &&
                   i + 1 < argc) {
            args->port_index = atoi(argv[++i]);
        } else if ((strcmp(argv[i], "-sf") == 0 || strcmp(argv[i], "--soundfont") == 0) &&
                   i + 1 < argc) {
            args->soundfont_path = argv[++i];
        } else {
            /* Pass through to MHS */
            args->mhs_argv[args->mhs_argc++] = argv[i];
        }
    }
    args->mhs_argv[args->mhs_argc] = NULL;
    args->soundfont_path = psnd_soundfont_resolve(args->soundfont_path,
        args->port_index >= 0 || args->virtual_name || args->list_ports || args->show_help);
}

static void free_mhs_args(MhsReplArgs *args) {
    if (args->mhs_argv) {
        free(args->mhs_argv);
        args->mhs_argv = NULL;
    }
}

/* ============================================================================
 * Help and Usage
 * ============================================================================ */

/**
 * @brief Print usage information for psnd mhs.
 */
static void print_mhs_usage(void) {
    printf("psnd mhs - Micro Haskell with MIDI support\n\n");
    printf("Usage:\n");
    printf("  psnd mhs                     Start interactive REPL\n");
    printf("  psnd mhs -r <file.hs>        Run a Haskell file\n");
#ifndef MHS_NO_COMPILATION
    printf("  psnd mhs -o<prog> <file.hs>  Compile to executable\n");
    printf("  psnd mhs -o<file.c> <file.hs> Output C code only\n");
#endif
    printf("  psnd mhs [options]           Pass options to MicroHs\n\n");
    printf("MIDI options:\n");
    printf("  --virtual NAME    Create virtual MIDI port with given name\n");
    printf("  -p N, --port N    Open MIDI port by index\n");
    printf("  -sf PATH          Load soundfont and use built-in synth\n");
    printf("  -l, --list        List available MIDI ports\n");
    printf("  -v, --verbose     Verbose output\n");
    printf("  -h, --help        Show this help\n\n");
    printf("Available MIDI modules: Midi, Music, MusicPerform, MidiPerform, Async\n\n");
    printf("Examples:\n");
    printf("  psnd mhs                     Start REPL with default virtual port\n");
    printf("  psnd mhs --virtual MyPort    Start REPL with named virtual port\n");
    printf("  psnd mhs -sf gm.sf2          Start REPL with built-in synth\n");
    printf("  psnd mhs -p 0                Start REPL using MIDI port 0\n");
    printf("  psnd mhs -r MyFile.hs        Run a Haskell file\n");
#ifndef MHS_NO_COMPILATION
    printf("  psnd mhs -oMyProg MyFile.hs  Compile to executable\n\n");
#endif
    printf("MicroHs options: -q (quiet), -C (cache), -i<path> (include)\n");
}

/**
 * @brief Print MHS-specific REPL help.
 */
static void print_mhs_repl_help(void) {
    shared_print_command_help();

    printf("MHS-specific:\n");
    printf("  Commands need the ':', except q, quit, exit, h, help, p and panic\n");
    printf("  Ctrl-C stops the running line, as :stop does\n");
    printf("  Lines are passed to MicroHs REPL for evaluation\n");
    printf("  MicroHs commands: :quit, :type, :kind, :browse, etc.\n");
    printf("\n");
    printf("Haskell Quick Reference:\n");
    printf("  import Midi           Import MIDI module\n");
    printf("  midiInit              Initialize MIDI (auto-called)\n");
    printf("  midiNoteOn c p v      Note on (channel, pitch, velocity)\n");
    printf("  midiNoteOff c p       Note off (channel, pitch)\n");
    printf("  midiCC c cc v         Control change\n");
    printf("  midiSleep ms          Sleep for milliseconds\n");
    printf("  midiPanic             All notes off\n");
    printf("\n");
}

/**
 * @brief List available MIDI ports.
 */
static void list_midi_ports(void) {
    if (mhs_midi_init() != 0) {
        fprintf(stderr, "Error: Failed to initialize MIDI\n");
        return;
    }

    int count = midi_list_ports();
    printf("MIDI outputs:\n");
    if (count == 0) {
        printf("  (none)\n");
    } else {
        for (int i = 0; i < count; i++) {
            printf("  %d: %s\n", i, midi_port_name(i));
        }
    }

    mhs_midi_cleanup();
}

/* ============================================================================
 * MIDI/Audio Setup
 * ============================================================================ */

/**
 * @brief Initialize SharedContext and MIDI for REPL mode.
 */
static int setup_midi_for_repl(MhsReplArgs *args) {
    /* Allocate SharedContext */
    g_mhs_repl_shared = (struct SharedContext *)calloc(1, sizeof(struct SharedContext));
    if (!g_mhs_repl_shared) {
        fprintf(stderr, "Error: Failed to allocate shared context\n");
        return -1;
    }

    if (shared_context_init(g_mhs_repl_shared) != 0) {
        fprintf(stderr, "Error: Failed to initialize shared context\n");
        free(g_mhs_repl_shared);
        g_mhs_repl_shared = NULL;
        return -1;
    }

    /* Route midi_ffi through SharedContext for TSF/Csound/Link support */
    midi_ffi_set_shared(g_mhs_repl_shared);

    /* Initialize MIDI subsystem */
    if (mhs_midi_init() != 0) {
        fprintf(stderr, "Error: Failed to initialize MIDI\n");
        shared_context_cleanup(g_mhs_repl_shared);
        free(g_mhs_repl_shared);
        g_mhs_repl_shared = NULL;
        return -1;
    }

    /* Setup audio/MIDI output based on args */
    if (args->soundfont_path) {
        /* Use built-in synth */
        if (builtin_synth_init() != 0 ||
            builtin_synth_load_soundfont(args->soundfont_path) != 0) {
            fprintf(stderr, "Error: Failed to load soundfont: %s\n", args->soundfont_path);
            mhs_midi_cleanup();
            shared_context_cleanup(g_mhs_repl_shared);
            free(g_mhs_repl_shared);
            g_mhs_repl_shared = NULL;
            return -1;
        }
        if (builtin_synth_enable() != 0) {
            fprintf(stderr, "Error: Failed to enable built-in synth\n");
            mhs_midi_cleanup();
            shared_context_cleanup(g_mhs_repl_shared);
            free(g_mhs_repl_shared);
            g_mhs_repl_shared = NULL;
            return -1;
        }
        g_mhs_repl_shared->builtin_synth_enabled = 1;
        if (args->verbose) {
            printf("Using built-in synth: %s\n", args->soundfont_path);
        }
    } else {
        /* Setup MIDI output */
        int midi_opened = 0;

        if (args->virtual_name) {
            if (midi_open_virtual(args->virtual_name) == 0) {
                midi_opened = 1;
                if (args->verbose) {
                    printf("Created virtual MIDI output: %s\n", args->virtual_name);
                }
            }
        } else if (args->port_index >= 0) {
            if (midi_open(args->port_index) == 0) {
                midi_opened = 1;
                if (args->verbose) {
                    printf("Opened MIDI port %d\n", args->port_index);
                }
            }
        } else {
            /* Default: try to open virtual port with psnd name */
            if (midi_open_virtual(PSND_MIDI_PORT_NAME) == 0) {
                midi_opened = 1;
                if (args->verbose) {
                    printf("Created virtual MIDI output: " PSND_MIDI_PORT_NAME "\n");
                }
            }
        }

        if (!midi_opened) {
            fprintf(stderr, "Warning: No MIDI output available\n");
            fprintf(stderr, "Hint: Use -sf <soundfont.sf2> for built-in synth\n");
        }
    }

    return 0;
}

/**
 * @brief Cleanup SharedContext and MIDI for REPL mode.
 */
static void cleanup_midi_for_repl(void) {
    /* Send panic to stop all notes */
    midi_panic();

    midi_ffi_lock();
    midi_ffi_set_shared(NULL);
    if (g_mhs_repl_shared) {
        shared_context_cleanup(g_mhs_repl_shared);
        free(g_mhs_repl_shared);
        g_mhs_repl_shared = NULL;
    }
    midi_ffi_unlock();

    mhs_midi_cleanup();
}

/* Cross-platform setenv */
static int set_env(const char *name, const char *value) {
#ifdef _WIN32
    return _putenv_s(name, value);
#else
    return setenv(name, value, 1);
#endif
}

/* ============================================================================
 * Interactive REPL with Stdin Pipe
 * ============================================================================ */

/* Haskell keywords for tab completion (without type suffix markers) */
static const char *mhs_completion_words[] = {
    /* Reserved words */
    "module", "import", "qualified", "as", "hiding",
    "where", "let", "in", "case", "of", "if", "then", "else",
    "do", "return", "class", "instance", "data", "type", "newtype",
    "deriving", "default", "infix", "infixl", "infixr",
    /* Common functions */
    "main", "print", "putStrLn", "putStr", "show", "read",
    "map", "filter", "foldr", "foldl", "zip", "unzip",
    "head", "tail", "init", "last", "length", "null", "reverse",
    "take", "drop", "concat", "sum", "product", "maximum", "minimum",
    "and", "or", "not", "otherwise",
    /* Monadic */
    "pure", "fmap", "bind", "sequence", "mapM", "forM",
    /* MHS MIDI primitives */
    "midiInit", "midiCleanup", "midiListPorts", "midiPortCount",
    "midiOpenPort", "midiOpenVirtual", "midiClose",
    "midiNoteOn", "midiNoteOff", "midiCC", "midiProgramChange",
    "midiPitchBend", "midiPanic", "midiSleep",
    /* Music module */
    "note", "rest", "chord", "line", "times", "tempo",
    "instrument", "dynamic", "phrase", "cut", "remove",
    /* Types */
    "Int", "Integer", "Float", "Double", "Bool", "Char", "String",
    "Maybe", "Either", "IO", "List", "Monad", "Functor", "Applicative",
    "True", "False", "Just", "Nothing", "Left", "Right",
    NULL
};

/* Commands for the child, which owns the MIDI port and the synth. It answers
   each with one byte, a REPL_CMD_* value. */
static int g_mhs_cmd_fd = -1;

/* Two requests that are not shared commands: midi_set_interrupt(1) and (0) */
#define MHS_CMD_INTERRUPT "\x03"
#define MHS_CMD_RESUME    "\x04"

/* The child has a line it has not prompted after yet */
static int g_mhs_busy = 0;

/* Ctrl-C while a line runs */
static volatile sig_atomic_t g_mhs_sigint = 0;

/* PTY master file descriptor for communicating with MHS */
static int g_mhs_pty_master = -1;

/* Child process PID for MHS */
static pid_t g_mhs_child_pid = -1;

/* Original terminal settings (to restore on exit) */
static struct termios g_orig_termios;
static int g_termios_saved = 0;

/**
 * @brief Tab completion callback for MHS REPL.
 */
static char **mhs_completion_callback(const char *prefix, int *count, void *user_data) {
    (void)user_data;

    if (!prefix || !count) return NULL;

    size_t prefix_len = strlen(prefix);
    if (prefix_len == 0) {
        *count = 0;
        return NULL;
    }

    /* Count matches */
    int matches = 0;
    for (int i = 0; mhs_completion_words[i]; i++) {
        if (strncmp(mhs_completion_words[i], prefix, prefix_len) == 0) {
            matches++;
        }
    }

    if (matches == 0) {
        *count = 0;
        return NULL;
    }

    /* Allocate result array */
    char **result = malloc((matches + 1) * sizeof(char *));
    if (!result) {
        *count = 0;
        return NULL;
    }

    /* Fill matches */
    int idx = 0;
    for (int i = 0; mhs_completion_words[i] && idx < matches; i++) {
        if (strncmp(mhs_completion_words[i], prefix, prefix_len) == 0) {
            result[idx++] = strdup(mhs_completion_words[i]);
        }
    }
    result[idx] = NULL;

    *count = matches;
    return result;
}

/**
 * @brief Check if MHS child process is still running.
 */
static int mhs_child_running(void) {
    if (g_mhs_child_pid <= 0) return 0;
    int status;
    pid_t result = waitpid(g_mhs_child_pid, &status, WNOHANG);
    if (result == 0) return 1;  /* Still running */
    if (result == g_mhs_child_pid) return 0;  /* Exited */
    return 0;  /* Error or not our child */
}

/**
 * @brief Read available output from MHS PTY (non-blocking).
 *
 * Reads and prints any output from MicroHs to stdout.
 */
/* What psnd last sent to the child, including the line ending the driver adds.
   The child's terminal echoes it back and psnd's editor has already drawn it,
   so mhs_pump_output() matches this and drops it rather than printing a second
   copy. */
static char g_echo_pending[1024];
static size_t g_echo_pos;

static void mhs_expect_echo(const char *line) {
    snprintf(g_echo_pending, sizeof(g_echo_pending), "%s\r\n", line);
    g_echo_pos = 0;
}

/* MicroHs's default prompts, the second one inside :{ :}. psnd shows its own.
   Both have the same length. */
static const char *const MHS_PROMPTS[] = {"mhs> ", "mhs| "};
#define MHS_PROMPT_LEN 5

/* Bytes at p that match a prompt: MHS_PROMPT_LEN for a whole one, fewer when
   the data ends inside one, 0 for no match. */
static size_t mhs_match_prompt(const char *p) {
    size_t len = strnlen(p, MHS_PROMPT_LEN);
    for (size_t i = 0; i < sizeof(MHS_PROMPTS) / sizeof(MHS_PROMPTS[0]); i++) {
        if (strncmp(p, MHS_PROMPTS[i], len) == 0) return len;
    }
    return 0;
}

/* Read whatever the child has written. Returns 1 if its prompt came with it,
   which is how the caller knows the line is finished. */
static int mhs_pump_output(void) {
    if (g_mhs_pty_master < 0) return 0;

    /* The start of a possible prompt, kept until the rest of it is read */
    static char held[MHS_PROMPT_LEN];
    static size_t held_len;

    char buf[1024];
    ssize_t n;
    int prompted = 0;

    /* Set non-blocking temporarily */
    int flags = fcntl(g_mhs_pty_master, F_GETFL, 0);
    fcntl(g_mhs_pty_master, F_SETFL, flags | O_NONBLOCK);

    while ((n = read(g_mhs_pty_master, buf + held_len,
                     sizeof(buf) - 1 - held_len)) > 0) {
        memcpy(buf, held, held_len);
        buf[held_len + (size_t)n] = '\0';
        held_len = 0;
        char *p = buf;
        while (*p) {
            size_t match = mhs_match_prompt(p);
            if (match == MHS_PROMPT_LEN) {
                prompted = 1;
                p += match;
                continue;
            }
            if (match > 0) {
                memcpy(held, p, match);
                held_len = match;
                break;
            }
            /* The terminal driver echoes the line psnd wrote into the PTY, and
               psnd's editor has already drawn it. The echo can arrive split
               across reads, so match it one character at a time; on a mismatch
               stop expecting it and print from there. */
            if (g_echo_pending[g_echo_pos] != '\0') {
                if (*p == g_echo_pending[g_echo_pos]) {
                    g_echo_pos++;
                    p++;
                    continue;
                }
                g_echo_pending[0] = '\0';
                g_echo_pos = 0;
            }
            putchar(*p++);
        }
        fflush(stdout);
    }

    /* Restore blocking mode */
    fcntl(g_mhs_pty_master, F_SETFL, flags);
    return prompted;
}

static void mhs_read_output(void) {
    if (mhs_pump_output()) g_mhs_busy = 0;
}

/* Print the child's output until it prompts again. Returns 0 on timeout. */
static int mhs_wait_prompt(int timeout_ms) {
    for (int waited = 0; g_mhs_busy && waited < timeout_ms; waited += 10) {
        struct pollfd pty = {g_mhs_pty_master, POLLIN, 0};
        if (poll(&pty, 1, 10) > 0) mhs_read_output();
        if (g_mhs_sigint) return 0;
    }
    return !g_mhs_busy;
}

/* Have the child run a command. Returns its REPL_CMD_* answer. */
static int mhs_send_command(const char *cmd) {
    static int unanswered;  /* commands that timed out, whose answers may still come */
    if (g_mhs_cmd_fd < 0 || send(g_mhs_cmd_fd, cmd, strlen(cmd), 0) < 0) {
        printf("MicroHs did not take the command\n");
        return REPL_CMD_HANDLED;
    }
    unanswered++;

    char answer = REPL_CMD_HANDLED;
    for (int waited = 0; unanswered > 0 && waited < MHS_OUTPUT_TIMEOUT_MS; waited += 10) {
        struct pollfd fds[2] = {{g_mhs_cmd_fd, POLLIN, 0}, {g_mhs_pty_master, POLLIN, 0}};
        if (poll(fds, 2, 10) <= 0) continue;
        if (fds[1].revents) mhs_read_output();
        if ((fds[0].revents & POLLIN) && recv(g_mhs_cmd_fd, &answer, 1, 0) == 1) unanswered--;
    }
    mhs_read_output();  /* the command printed before it answered */
    return unanswered > 0 ? REPL_CMD_HANDLED : answer;
}

/* Stop the running line. midiSleep notices the first request. MicroHs looks for
   a signal only every 100000 reductions, which a loop that mostly sleeps takes
   minutes to reach, but one that computes takes milliseconds. */
static void mhs_stop_playback(void) {
    mhs_read_output();
    g_mhs_sigint = 0;
    if (!g_mhs_busy) return;
    mhs_send_command(MHS_CMD_INTERRUPT);
    if (!mhs_wait_prompt(500)) {
        kill(g_mhs_child_pid, SIGINT);
        mhs_wait_prompt(MHS_OUTPUT_TIMEOUT_MS);
    }
    mhs_send_command(MHS_CMD_RESUME);
}

static void mhs_on_sigint(int sig) {
    (void)sig;
    g_mhs_sigint = 1;
}

/* Print the child's output until it prompts again, so a result lands under the
   line that produced it. The cap is for a line that runs long, such as one
   playing a sequence: output left over is picked up on the next pass. Ctrl-C
   stops the line. */
static void mhs_drain_output(int timeout_ms) {
    struct sigaction sa, old_sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = mhs_on_sigint;
    sigemptyset(&sa.sa_mask);
    g_mhs_sigint = 0;
    sigaction(SIGINT, &sa, &old_sa);
    mhs_wait_prompt(timeout_ms);
    if (g_mhs_sigint) {
        mhs_stop_playback();
        mhs_send_command(":panic");
    }
    sigaction(SIGINT, &old_sa, NULL);
}

/* Send a line to MicroHs and print what it answers */
static void mhs_send_line(const char *line) {
    if (g_mhs_pty_master < 0) return;
    mhs_expect_echo(line);
    g_mhs_busy = 1;
    write(g_mhs_pty_master, line, strlen(line));
    write(g_mhs_pty_master, "\n", 1);
    mhs_drain_output(MHS_OUTPUT_TIMEOUT_MS);
}

/**
 * @brief Process MHS REPL command.
 *
 * @return REPL_CMD_HANDLED, REPL_CMD_QUIT, or REPL_CMD_NOT_CMD for MicroHs
 */
static int mhs_process_command(const char *input) {
    /* Without a colon a word may be a Haskell name, so only these count */
    static const char *const bare[] = {
        "quit", "q", "exit", "panic", "p", "help", "h", "?", NULL};
    const char *cmd = input;
    if (cmd[0] == ':') {
        cmd++;
    } else {
        int i = 0;
        while (bare[i] && strcmp(cmd, bare[i]) != 0) i++;
        if (!bare[i]) return REPL_CMD_NOT_CMD;
    }

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "h") == 0 || strcmp(cmd, "?") == 0) {
        print_mhs_repl_help();
        return REPL_CMD_HANDLED;
    }

    /* These act on this process: its theme, its terminal, or itself */
    if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "q") == 0 || strcmp(cmd, "exit") == 0 ||
        strncmp(cmd, "theme", 5) == 0 || strncmp(cmd, "lang", 4) == 0 ||
        strncmp(cmd, "play ", 5) == 0) {
        return shared_process_command(NULL, input, mhs_stop_playback);
    }

    if (strcmp(cmd, "stop") == 0 || strcmp(cmd, "s") == 0 ||
        strcmp(cmd, "panic") == 0 || strcmp(cmd, "p") == 0) {
        mhs_stop_playback();
    }
    return mhs_send_command(input);
}

/* The child's side: run commands while the main thread is in MicroHs */
static void *mhs_command_thread(void *arg) {
    int fd = (int)(intptr_t)arg;
    char cmd[2048];

    for (;;) {
        struct pollfd pfd = {fd, POLLIN, 0};
        int ready = poll(&pfd, 1, 100);
        ssize_t n = 0;
        if (ready > 0) {
            n = recv(fd, cmd, sizeof(cmd) - 1, 0);
            if (n <= 0) return NULL;
            cmd[n] = '\0';
        }

        char answer = REPL_CMD_HANDLED;
        midi_ffi_lock();
        if (!g_mhs_repl_shared) {
            midi_ffi_unlock();
            return NULL;
        }
        if (n == 0) {
            shared_repl_link_check();
        } else if (strcmp(cmd, MHS_CMD_INTERRUPT) == 0) {
            midi_set_interrupt(1);
        } else if (strcmp(cmd, MHS_CMD_RESUME) == 0) {
            midi_set_interrupt(0);
        } else {
            answer = (char)shared_process_command(g_mhs_repl_shared, cmd, NULL);
        }
        fflush(stdout);
        midi_ffi_unlock();
        if (n > 0) send(fd, &answer, 1, 0);
    }
}

static void mhs_start_command_thread(int fd) {
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    shared_repl_link_init_callbacks(g_mhs_repl_shared);

    /* Leave SIGINT to the main thread, where it can end a blocking call */
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    pthread_t thread;
    if (pthread_create(&thread, NULL, mhs_command_thread, (void *)(intptr_t)fd) == 0) {
        pthread_detach(thread);
    } else {
        close(fd);
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}

/**
 * @brief Run the interactive MHS REPL with PTY interposition.
 *
 * This function:
 * 1. Creates a pseudo-terminal (PTY) for MicroHs
 * 2. Forks a child that runs this command again with the PTY as its terminal
 * 3. Child execs psnd, since CoreFoundation aborts in a forked process that
 *    has not called exec, and CoreMIDI uses it
 * 4. Parent runs psnd's REPL loop with syntax highlighting and completion
 * 5. Sends psnd commands to the child over a socket, and other lines to
 *    MicroHs via the PTY
 *
 * Using a PTY instead of a pipe allows MicroHs's SimpleReadline to work
 * because it sees a real terminal (tcgetattr succeeds).
 */
static int run_mhs_interactive_repl(int argc, char **argv, MhsReplArgs *args) {
    int result = 0;
    struct termios slave_termios;
    struct winsize ws;

    /* Get current terminal settings to copy to PTY */
    if (tcgetattr(STDIN_FILENO, &g_orig_termios) == 0) {
        g_termios_saved = 1;
        slave_termios = g_orig_termios;
    } else {
        /* Fallback: use sensible defaults */
        memset(&slave_termios, 0, sizeof(slave_termios));
        slave_termios.c_iflag = ICRNL | IXON;
        slave_termios.c_oflag = OPOST | ONLCR;
        slave_termios.c_cflag = CS8 | CREAD | CLOCAL;
        slave_termios.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK;
        cfsetispeed(&slave_termios, B9600);
        cfsetospeed(&slave_termios, B9600);
    }

    /* psnd's editor has already drawn the line, so the driver must not echo it
       back a second time. MicroHs's SimpleReadline echoes in software as well,
       which mhs_pump_output() swallows. */
    /* Get window size */
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0) {
        ws.ws_row = 24;
        ws.ws_col = 80;
        ws.ws_xpixel = 0;
        ws.ws_ypixel = 0;
    }

    /* Datagrams, so each command stays one message */
    int cmd_fds[2];
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, cmd_fds) != 0) {
        perror("socketpair");
        return 1;
    }
    fcntl(cmd_fds[0], F_SETFD, FD_CLOEXEC);

    /* Fork with PTY - child gets slave side as stdin/stdout/stderr */
    g_mhs_child_pid = forkpty(&g_mhs_pty_master, NULL, &slave_termios, &ws);

    if (g_mhs_child_pid == -1) {
        fprintf(stderr, "Error: Failed to forkpty\n");
        close(cmd_fds[0]);
        close(cmd_fds[1]);
        return 1;
    }

    if (g_mhs_child_pid == 0) {
        /* forkpty already set up stdin/stdout/stderr to the slave PTY */
        close(cmd_fds[0]);
        char fd_text[16];
        snprintf(fd_text, sizeof(fd_text), "%d", cmd_fds[1]);
        set_env(MHS_REPL_CHILD_ENV, fd_text);

        char exe[1024];
        char **child_argv = malloc(((size_t)argc + 2) * sizeof(char *));
        if (child_argv && mhs_exe_path(exe, sizeof(exe)) == 0) {
            child_argv[0] = exe;
            memcpy(child_argv + 1, argv, (size_t)argc * sizeof(char *));
            child_argv[argc + 1] = NULL;
            execv(exe, child_argv);
        }

        /* No path to exec: run in the forked process */
        int child_result = mhs_repl_main(argc, argv);
        fflush(NULL);
        _exit(child_result);
    }

    /* Parent process: run psnd REPL, communicate via PTY master. :lang execs
       another psnd, and closing the PTY then ends the child. */
    close(cmd_fds[1]);
    g_mhs_cmd_fd = cmd_fds[0];
    fcntl(g_mhs_pty_master, F_SETFD, FD_CLOEXEC);

    /* Initialize REPL editor */
    ReplLineEditor ed;
#ifdef LOKI_USE_LINENOISE
    repl_editor_init_with_language(&ed, REPL_LANG_HASKELL);
#else
    repl_editor_init(&ed);
#endif

    /* Set up syntax highlighting context */
    editor_ctx_t syntax_ctx;
    editor_ctx_init(&syntax_ctx);
    syntax_init_default_colors(&syntax_ctx);
    /* Select Haskell syntax highlighting using dummy filename */
    syntax_select_for_filename(&syntax_ctx, "input.hs");

    /* Set up tab completion */
    repl_set_completion(&ed, mhs_completion_callback, NULL);

    /* Load history */
    char history_path[512] = {0};
    if (repl_get_history_path("mhs", history_path, sizeof(history_path))) {
        repl_history_load(&ed, history_path);
    }

    if (args->verbose) {
        printf("MHS REPL %s (type :help for psnd commands)\n", PSND_VERSION);
    }

    /* Loading takes 0.3s, or about 10s when the libraries are compiled first */
    g_mhs_busy = 1;
    mhs_wait_prompt(MHS_START_TIMEOUT_MS);

    /* Enable raw mode for syntax-highlighted input */
    repl_enable_raw_mode();

    /* Main REPL loop */
    while (mhs_child_running()) {
        char *input = repl_readline(&syntax_ctx, &ed, "mhs> ");

        if (input == NULL) {
            /* EOF - signal MHS to quit */
            break;
        }

        if (input[0] == '\0') {
            mhs_send_line("");
            continue;
        }

        repl_add_history(&ed, input);

        int cmd_result = mhs_process_command(input);
        if (cmd_result == REPL_CMD_QUIT) break;
        if (cmd_result == REPL_CMD_NOT_CMD) mhs_send_line(input);
    }

    /* Disable raw mode */
    repl_disable_raw_mode();

    /* Save history */
    if (history_path[0]) {
        repl_history_save(&ed, history_path);
    }

    /* Cleanup editor */
    repl_editor_cleanup(&ed);
    editor_ctx_free(&syntax_ctx);

    /* A playing line would otherwise delay :quit until it ends */
    mhs_stop_playback();

    /* Signal MHS to exit by sending :quit and closing PTY */
    if (g_mhs_pty_master >= 0) {
        const char *quit_cmd = ":quit\n";
        write(g_mhs_pty_master, quit_cmd, strlen(quit_cmd));
        close(g_mhs_pty_master);
        g_mhs_pty_master = -1;
    }

    /* Wait for MHS child to finish */
    if (g_mhs_child_pid > 0) {
        int status;
        waitpid(g_mhs_child_pid, &status, 0);
        if (WIFEXITED(status)) {
            result = WEXITSTATUS(status);
        }
        g_mhs_child_pid = -1;
    }

    close(g_mhs_cmd_fd);
    g_mhs_cmd_fd = -1;

    return result;
}

/* ============================================================================
 * Build MHS argv with VFS paths
 * ============================================================================ */

#ifndef MHS_NO_COMPILATION
/**
 * @brief Check if we need to extract files for compilation.
 *
 * When compiling to an executable (not .c output), cc needs real files.
 *
 * @return 1 if extraction needed (executable output), 0 otherwise
 */
static int needs_extraction(int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        /* Check for -oFILE or -o FILE */
        if (strncmp(argv[i], "-o", 2) == 0) {
            const char *output = NULL;
            if (argv[i][2] != '\0') {
                /* -oFILE form */
                output = argv[i] + 2;
            } else if (i + 1 < argc) {
                /* -o FILE form */
                output = argv[i + 1];
            }
            if (output) {
                size_t len = strlen(output);
                /* Check if output ends with .c */
                if (len >= 2 && strcmp(output + len - 2, ".c") == 0) {
                    return 0;  /* C output, VFS works fine */
                }
                return 1;  /* Executable output, needs extraction */
            }
        }
    }
    return 0;  /* No -o flag, VFS works fine */
}
#endif /* MHS_NO_COMPILATION */

/* Before 0.17, mhs cached a source file passed by path under that path
   ("Foo.hs") but validated it under the declared name ("Foo"), so an edited file
   kept running its old code. Passing the module name, with -i for its directory,
   avoids that. 0.18 validates both forms. */
typedef struct {
    int  ok;
    char module[256];
    char include[1024];
} MhsSrcArg;

/* Fill src from a path, or leave src->ok at 0 to pass the path through. */
static void mhs_src_arg_init(MhsSrcArg *src, const char *path) {
    src->ok = 0;

    size_t len = strlen(path);
    if (len < 4 || strcmp(path + len - 3, ".hs") != 0) return;

    FILE *f = fopen(path, "rb");
    if (!f) return;
    char head[8192];
    size_t n = fread(head, 1, sizeof(head) - 1, f);
    fclose(f);
    head[n] = '\0';

    /* Skip layout, line comments and nested block comments to reach `module`. */
    const char *p = head, *end = head + n;
    while (p < end) {
        if (isspace((unsigned char)*p)) {
            p++;
        } else if (end - p > 1 && p[0] == '-' && p[1] == '-') {
            while (p < end && *p != '\n') p++;
        } else if (end - p > 1 && p[0] == '{' && p[1] == '-') {
            int depth = 1;
            p += 2;
            while (p < end && depth > 0) {
                if (end - p > 1 && p[0] == '{' && p[1] == '-') { depth++; p += 2; }
                else if (end - p > 1 && p[0] == '-' && p[1] == '}') { depth--; p += 2; }
                else p++;
            }
        } else {
            break;
        }
    }
    if (end - p < 8 || strncmp(p, "module", 6) != 0 || !isspace((unsigned char)p[6])) return;
    p += 6;
    while (p < end && isspace((unsigned char)*p)) p++;

    size_t mlen = 0;
    while (p + mlen < end &&
           (isalnum((unsigned char)p[mlen]) || p[mlen] == '_' || p[mlen] == '.' ||
            p[mlen] == '\'')) {
        mlen++;
    }
    if (mlen == 0 || mlen >= sizeof(src->module)) return;
    memcpy(src->module, p, mlen);
    src->module[mlen] = '\0';

    /* The declared name fixes where the file must sit: A.B lives in A/B.hs.
       If the path disagrees, mhs could not find the module by name. */
    char suffix[sizeof(src->module) + 4];
    for (size_t i = 0; i < mlen; i++) {
        suffix[i] = src->module[i] == '.' ? '/' : src->module[i];
    }
    memcpy(suffix + mlen, ".hs", 4);

    size_t slen = mlen + 3;
    if (slen > len || strcmp(path + len - slen, suffix) != 0) return;

    size_t rootlen = len - slen;
    if (rootlen > 0 && path[rootlen - 1] != '/') return;
    while (rootlen > 1 && path[rootlen - 1] == '/') rootlen--;

    if (rootlen == 0) {
        snprintf(src->include, sizeof(src->include), "-i.");
    } else {
        if (rootlen + 3 > sizeof(src->include)) return;
        memcpy(src->include, "-i", 2);
        memcpy(src->include + 2, path, rootlen);
        src->include[2 + rootlen] = '\0';
    }
    src->ok = 1;
}

/* Copy the user's mhs arguments, rewriting the first source path to its module
   form. Returns the new argv index. */
static int mhs_copy_user_args(char **new_argv, int j, MhsReplArgs *args,
                              MhsSrcArg *src) {
    for (int i = 1; i < args->mhs_argc; i++) {
        if (!src->ok) {
            mhs_src_arg_init(src, args->mhs_argv[i]);
            if (src->ok) {
                new_argv[j++] = src->include;
                new_argv[j++] = src->module;
                continue;
            }
        }
        new_argv[j++] = args->mhs_argv[i];
    }
    return j;
}

static char **build_mhs_argv(MhsReplArgs *args, int *out_argc, char *path_buf1,
                             char *path_buf2, size_t buf_size, MhsSrcArg *src) {
    /* Calculate total args needed */
#ifdef MHS_USE_PKG
    int extra_args = 5;  /* -C, -a<path>, up to two -p flags, -i<src dir> */
#else
    int extra_args = 4;  /* -C, -i<path>, -i<path>/lib, -i<src dir> */
#endif

    int new_argc = args->mhs_argc + extra_args;
    char **new_argv = malloc((new_argc + 1) * sizeof(char *));
    if (!new_argv) return NULL;

    static MhsCache cache;
    mhs_cache_init(&cache, args->mhs_argc, args->mhs_argv);

    int j = 0;
    new_argv[j++] = "mhs";
    if (cache.flag[0]) new_argv[j++] = cache.flag;

#ifdef MHS_USE_PKG
    snprintf(path_buf1, buf_size, "-a%s", VFS_VIRTUAL_ROOT);
    new_argv[j++] = path_buf1;
    if (cache.preload) {
        new_argv[j++] = "-pbase";
        new_argv[j++] = "-pmusic";
    }
#else
    snprintf(path_buf1, buf_size, "-i%s", VFS_VIRTUAL_ROOT);
    snprintf(path_buf2, buf_size, "-i%s/lib", VFS_VIRTUAL_ROOT);
    new_argv[j++] = path_buf1;
    new_argv[j++] = path_buf2;
#endif

    /* Copy user's MHS arguments (skip argv[0] which is already "mhs") */
    j = mhs_copy_user_args(new_argv, j, args, src);
    new_argv[j] = NULL;

    *out_argc = j;
    return new_argv;
}

/**
 * @brief Check if MHS will run in REPL mode (no -r or file argument).
 */
static int is_repl_mode(MhsReplArgs *args) {
    for (int i = 1; i < args->mhs_argc; i++) {
        /* Check for -r (run) flag */
        if (strcmp(args->mhs_argv[i], "-r") == 0) {
            return 0;
        }
        /* Check for -o (compile) flag */
        if (strncmp(args->mhs_argv[i], "-o", 2) == 0) {
            return 0;
        }
        /* Check for .hs file argument (not a flag) */
        if (args->mhs_argv[i][0] != '-') {
            const char *ext = strrchr(args->mhs_argv[i], '.');
            if (ext && (strcmp(ext, ".hs") == 0 || strcmp(ext, ".mhs") == 0)) {
                return 0;
            }
        }
    }
    return 1; /* No file or -r flag, so REPL mode */
}

/* ============================================================================
 * MHS REPL Main Entry Point
 * ============================================================================ */

/**
 * @brief MHS REPL entry point.
 *
 * Called when user runs: psnd mhs
 * Starts an interactive MicroHs REPL with MIDI library support.
 * Uses embedded VFS for fast startup (~2s vs ~17s from source).
 *
 * For interactive mode on a TTY, uses stdin pipe interposition to provide:
 * - Syntax-highlighted input
 * - Shared psnd commands
 * - Tab completion
 * - History persistence
 */
int mhs_repl_main(int argc, char **argv) {
    /* Parse arguments */
    MhsReplArgs args;
    parse_mhs_args(&args, argc, argv);

    /* Handle --help */
    if (args.show_help) {
        print_mhs_usage();
        free_mhs_args(&args);
        return 0;
    }

    /* Handle --list */
    if (args.list_ports) {
        list_midi_ports();
        free_mhs_args(&args);
        return 0;
    }

#ifndef _WIN32
    const char *child_env = getenv(MHS_REPL_CHILD_ENV);
    int repl_child = child_env != NULL;
    int cmd_fd = repl_child ? atoi(child_env) : -1;
    unsetenv(MHS_REPL_CHILD_ENV);
    if (!repl_child && is_repl_mode(&args) && isatty(STDIN_FILENO)) {
        int repl_result = run_mhs_interactive_repl(argc, argv, &args);
        free_mhs_args(&args);
        return repl_result;
    }
#endif

    /* Initialize VFS with embedded libraries */
    if (vfs_init() != 0) {
        fprintf(stderr, "Error: Failed to initialize MHS Virtual File System\n");
        free_mhs_args(&args);
        return 1;
    }

    if (setup_midi_for_repl(&args) != 0) {
        free_mhs_args(&args);
        return 1;
    }
#ifndef _WIN32
    if (cmd_fd > 2) mhs_start_command_thread(cmd_fd);
#endif

#ifdef MHS_NO_COMPILATION
    /*
     * Compilation disabled - simple VFS-only path
     */

    /* Check if user is trying to compile to executable */
    for (int i = 0; i < args.mhs_argc; i++) {
        if (strncmp(args.mhs_argv[i], "-o", 2) == 0) {
            const char *output = NULL;
            if (args.mhs_argv[i][2] != '\0') {
                output = args.mhs_argv[i] + 2;
            } else if (i + 1 < args.mhs_argc) {
                output = args.mhs_argv[i + 1];
            }
            if (output) {
                size_t len = strlen(output);
                if (len < 2 || strcmp(output + len - 2, ".c") != 0) {
                    fprintf(stderr, "Error: Compilation to executable is disabled in this build.\n");
                    fprintf(stderr, "This psnd was built with MHS_ENABLE_COMPILATION=OFF.\n");
                    fprintf(stderr, "\n");
                    fprintf(stderr, "Available options:\n");
                    fprintf(stderr, "  psnd mhs -o%s.c %s   Output C code only\n",
                            output, args.mhs_argc > i + 2 ? args.mhs_argv[i + 2] : "file.hs");
                    fprintf(stderr, "  psnd mhs -r file.hs       Run without compiling\n");
                    fprintf(stderr, "\n");
                    fprintf(stderr, "To enable compilation, rebuild psnd with:\n");
                    fprintf(stderr, "  cmake -DMHS_ENABLE_COMPILATION=ON ..\n");
                    cleanup_midi_for_repl();
                    free_mhs_args(&args);
                    return 1;
                }
            }
        }
    }

    set_env("MHSDIR", VFS_VIRTUAL_ROOT);

    char path_buf1[512], path_buf2[512];
    MhsSrcArg src = { 0, "", "" };
    int new_argc;
    char **new_argv = build_mhs_argv(&args, &new_argc, path_buf1, path_buf2,
                                     sizeof(path_buf1), &src);
    if (!new_argv) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        cleanup_midi_for_repl();
        free_mhs_args(&args);
        return 1;
    }

    int result = mhs_main(new_argc, new_argv);

    free(new_argv);
    cleanup_midi_for_repl();
    free_mhs_args(&args);
    return result;

#else /* MHS_NO_COMPILATION not defined - full compilation support */

    char *temp_dir = NULL;
    int linking_midi = 0;

    /* Check if we're compiling to an executable (cc needs real files) */
    if (needs_extraction(args.mhs_argc, args.mhs_argv)) {
        temp_dir = vfs_extract_to_temp();
        if (!temp_dir) {
            fprintf(stderr, "Error: Failed to extract embedded files for compilation\n");
            cleanup_midi_for_repl();
            free_mhs_args(&args);
            return 1;
        }
        /* Set MHSDIR to temp directory for cc to find runtime files */
        set_env("MHSDIR", temp_dir);
        linking_midi = 1;
    } else {
        /* Use VFS - set MHSDIR to virtual root */
        set_env("MHSDIR", VFS_VIRTUAL_ROOT);
    }

    /* Build argv for MHS. The count must cover every -optl pair pushed below:
       three static libraries, then seven pairs on macOS (three frameworks plus
       -lc++) or six elsewhere. */
#ifdef __APPLE__
    #define LINK_EXTRA_ARGS 20
#else
    #define LINK_EXTRA_ARGS 18
#endif

#ifdef MHS_USE_PKG
    int extra_args = 5;   /* -C, -a<path>, two -p flags, -i<src dir> */
#else
    int extra_args = 4;   /* -C, two -i<path>, -i<src dir> */
#endif
    if (linking_midi) {
        extra_args += LINK_EXTRA_ARGS;
    }

    int new_argc = args.mhs_argc + extra_args;
    char **new_argv = malloc((new_argc + 1) * sizeof(char *));

    char path_arg1[512];
    char path_arg2[512];
    char lib_libremidi[512];
    char lib_midi_ffi[512];
    char lib_music_theory[512];

    if (!new_argv) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        if (temp_dir) vfs_cleanup_temp(temp_dir);
        cleanup_midi_for_repl();
        free_mhs_args(&args);
        return 1;
    }

    MhsCache cache;
    mhs_cache_init(&cache, args.mhs_argc, args.mhs_argv);

    int j = 0;
    new_argv[j++] = "mhs";
    if (cache.flag[0]) new_argv[j++] = cache.flag;

#ifdef MHS_USE_PKG
    if (temp_dir) {
        snprintf(path_arg1, sizeof(path_arg1), "-a%s", temp_dir);
    } else {
        snprintf(path_arg1, sizeof(path_arg1), "-a%s", VFS_VIRTUAL_ROOT);
    }
    new_argv[j++] = path_arg1;
    if (cache.preload) {
        new_argv[j++] = "-pbase";
        new_argv[j++] = "-pmusic";
    }
#else
    if (temp_dir) {
        snprintf(path_arg1, sizeof(path_arg1), "-i%s", temp_dir);
        snprintf(path_arg2, sizeof(path_arg2), "-i%s/lib", temp_dir);
    } else {
        snprintf(path_arg1, sizeof(path_arg1), "-i%s", VFS_VIRTUAL_ROOT);
        snprintf(path_arg2, sizeof(path_arg2), "-i%s/lib", VFS_VIRTUAL_ROOT);
    }
    new_argv[j++] = path_arg1;
    new_argv[j++] = path_arg2;
#endif

    if (linking_midi) {
        snprintf(lib_midi_ffi, sizeof(lib_midi_ffi), "%s/lib/libmidi_ffi.a", temp_dir);
        snprintf(lib_music_theory, sizeof(lib_music_theory), "%s/lib/libmusic_theory.a", temp_dir);
        snprintf(lib_libremidi, sizeof(lib_libremidi), "%s/lib/liblibremidi.a", temp_dir);

        /* mhs puts these before the program's own code. GNU ld reads a library
           once, in order, and would take nothing from the first two. */
#ifndef __APPLE__
        new_argv[j++] = "-optl";
        new_argv[j++] = "-Wl,--whole-archive";
#endif
        new_argv[j++] = "-optl";
        new_argv[j++] = lib_midi_ffi;
        new_argv[j++] = "-optl";
        new_argv[j++] = lib_music_theory;
#ifndef __APPLE__
        new_argv[j++] = "-optl";
        new_argv[j++] = "-Wl,--no-whole-archive";
#endif
        new_argv[j++] = "-optl";
        new_argv[j++] = lib_libremidi;

#ifdef __APPLE__
        new_argv[j++] = "-optl";
        new_argv[j++] = "-framework";
        new_argv[j++] = "-optl";
        new_argv[j++] = "CoreMIDI";
        new_argv[j++] = "-optl";
        new_argv[j++] = "-framework";
        new_argv[j++] = "-optl";
        new_argv[j++] = "CoreFoundation";
        new_argv[j++] = "-optl";
        new_argv[j++] = "-framework";
        new_argv[j++] = "-optl";
        new_argv[j++] = "CoreAudio";
        new_argv[j++] = "-optl";
        new_argv[j++] = "-lc++";
#else
        new_argv[j++] = "-optl";
        new_argv[j++] = "-Wl,--no-as-needed";
        new_argv[j++] = "-optl";
        new_argv[j++] = "-lasound";
        new_argv[j++] = "-optl";
        new_argv[j++] = "-lstdc++";
        new_argv[j++] = "-optl";
        new_argv[j++] = "-lm";
#endif
    }

    MhsSrcArg src = { 0, "", "" };
    j = mhs_copy_user_args(new_argv, j, &args, &src);
    new_argv[j] = NULL;
    new_argc = j;

    int result = mhs_main(new_argc, new_argv);

    free(new_argv);

    if (temp_dir) {
        vfs_cleanup_temp(temp_dir);
    }

    cleanup_midi_for_repl();
    free_mhs_args(&args);

    return result;
#endif /* MHS_NO_COMPILATION */
}

/* ============================================================================
 * MHS Play Main Entry Point
 * ============================================================================ */

/**
 * @brief MHS play entry point.
 *
 * Called when user runs: psnd play file.hs
 * Runs the specified Haskell file.
 * Uses embedded VFS for fast startup.
 */
int mhs_play_main(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "Usage: psnd play [-v] [-sf soundfont.sf2] <file.hs>\n");
        return 1;
    }

    /* Parse arguments for play mode */
    MhsReplArgs args;
    memset(&args, 0, sizeof(args));
    args.port_index = -1;

    const char *input_file = NULL;

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            args.verbose = 1;
        } else if ((strcmp(argv[i], "-sf") == 0 || strcmp(argv[i], "--soundfont") == 0) &&
                   i + 1 < argc) {
            args.soundfont_path = argv[++i];
        } else if (strcmp(argv[i], "--virtual") == 0 && i + 1 < argc) {
            args.virtual_name = argv[++i];
        } else if (argv[i][0] != '-' && input_file == NULL) {
            input_file = argv[i];
        }
    }

    if (!input_file) {
        fprintf(stderr, "Usage: psnd play [-v] [-sf soundfont.sf2] <file.hs>\n");
        return 1;
    }
    args.soundfont_path = psnd_soundfont_resolve(args.soundfont_path, args.virtual_name != NULL);

    /* Initialize VFS */
    if (vfs_init() != 0) {
        fprintf(stderr, "Error: Failed to initialize MHS Virtual File System\n");
        return 1;
    }

    /* Setup MIDI/audio */
    if (setup_midi_for_repl(&args) != 0) {
        return 1;
    }

    /* Set MHSDIR to VFS virtual root */
    set_env("MHSDIR", VFS_VIRTUAL_ROOT);

    /* Build argv for MHS run */
#ifdef MHS_USE_PKG
    int extra_args = 6;   /* -C, -a<path>, two -p flags, -i<src dir>, -r */
#else
    int extra_args = 5;   /* -C, two -i<path>, -i<src dir>, -r */
#endif
    int new_argc = 1 + extra_args + 1;
    char **new_argv = malloc((new_argc + 1) * sizeof(char *));
    char path_arg1[512];
    char path_arg2[512];

    if (!new_argv) {
        fprintf(stderr, "Error: Memory allocation failed\n");
        cleanup_midi_for_repl();
        return 1;
    }

    MhsCache cache;
    char *const cache_args[] = {"mhs", (char *)input_file};
    mhs_cache_init(&cache, 2, cache_args);

    int j = 0;
    new_argv[j++] = "mhs";
    if (cache.flag[0]) new_argv[j++] = cache.flag;

#ifdef MHS_USE_PKG
    snprintf(path_arg1, sizeof(path_arg1), "-a%s", VFS_VIRTUAL_ROOT);
    new_argv[j++] = path_arg1;
    if (cache.preload) {
        new_argv[j++] = "-pbase";
        new_argv[j++] = "-pmusic";
    }
#else
    snprintf(path_arg1, sizeof(path_arg1), "-i%s", VFS_VIRTUAL_ROOT);
    snprintf(path_arg2, sizeof(path_arg2), "-i%s/lib", VFS_VIRTUAL_ROOT);
    new_argv[j++] = path_arg1;
    new_argv[j++] = path_arg2;
#endif
    MhsSrcArg src;
    mhs_src_arg_init(&src, input_file);
    if (src.ok) {
        new_argv[j++] = src.include;
        new_argv[j++] = "-r";
        new_argv[j++] = src.module;
    } else {
        new_argv[j++] = "-r";
        new_argv[j++] = (char *)input_file;
    }
    new_argv[j] = NULL;

    if (args.verbose) {
        printf("Running: %s\n", input_file);
    }

    int result = mhs_main(j, new_argv);

    free(new_argv);
    cleanup_midi_for_repl();

    return result;
}
