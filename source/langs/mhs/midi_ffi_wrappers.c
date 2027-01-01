/* midi_ffi_wrappers.c - MicroHs FFI wrappers for MIDI functions
 *
 * These wrappers convert between MicroHs runtime stack representation
 * and C function calls, enabling the MIDI FFI to work in the REPL.
 */

#include "mhsffi.h"
#include "midi_ffi.h"

/* ========================================================================
 * 0-arity functions
 * ======================================================================== */

from_t ffi_midi_init(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, mhs_midi_init());
}

from_t ffi_midi_cleanup(struct engine *eng, int s) {
    mhs_midi_cleanup();
    return mhs_from_Unit(eng, s, 0);
}

from_t mhs_midi_list_ports(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, midi_list_ports());
}

from_t mhs_midi_close(struct engine *eng, int s) {
    midi_close();
    return mhs_from_Unit(eng, s, 0);
}

from_t mhs_midi_is_open(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, midi_is_open());
}

from_t mhs_midi_panic(struct engine *eng, int s) {
    midi_panic();
    return mhs_from_Unit(eng, s, 0);
}

/* ========================================================================
 * 1-arity functions
 * ======================================================================== */

from_t mhs_midi_port_name(struct engine *eng, int s) {
    return mhs_from_Ptr(eng, s, 1, (void*)midi_port_name(mhs_to_Int(eng, s, 0)));
}

from_t mhs_midi_open(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_open(mhs_to_Int(eng, s, 0)));
}

from_t mhs_midi_open_virtual(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_open_virtual(mhs_to_Ptr(eng, s, 0)));
}

from_t mhs_midi_sleep(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_sleep(mhs_to_Int(eng, s, 0)));
}

from_t mhs_midi_cents_to_bend(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_cents_to_bend(mhs_to_Int(eng, s, 0)));
}

/* ========================================================================
 * 2-arity functions
 * ======================================================================== */

from_t mhs_midi_note_off(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 2, midi_note_off(mhs_to_Int(eng, s, 0), mhs_to_Int(eng, s, 1)));
}

from_t mhs_midi_program(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 2, midi_program(mhs_to_Int(eng, s, 0), mhs_to_Int(eng, s, 1)));
}

from_t mhs_midi_pitch_bend(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 2, midi_pitch_bend(mhs_to_Int(eng, s, 0), mhs_to_Int(eng, s, 1)));
}

/* ========================================================================
 * 3-arity functions
 * ======================================================================== */

from_t mhs_midi_send(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 3, midi_send(
        (uint8_t)mhs_to_Int(eng, s, 0),
        (uint8_t)mhs_to_Int(eng, s, 1),
        (uint8_t)mhs_to_Int(eng, s, 2)));
}

from_t mhs_midi_note_on(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 3, midi_note_on(
        mhs_to_Int(eng, s, 0),
        mhs_to_Int(eng, s, 1),
        mhs_to_Int(eng, s, 2)));
}

from_t mhs_midi_cc(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 3, midi_cc(
        mhs_to_Int(eng, s, 0),
        mhs_to_Int(eng, s, 1),
        mhs_to_Int(eng, s, 2)));
}

/* ========================================================================
 * Random numbers
 * ======================================================================== */

from_t mhs_midi_seed_random(struct engine *eng, int s) {
    midi_seed_random(mhs_to_Int(eng, s, 0));
    return mhs_from_Unit(eng, s, 1);
}

from_t mhs_midi_random(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, midi_random());
}

from_t mhs_midi_random_range(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 2, midi_random_range(mhs_to_Int(eng, s, 0), mhs_to_Int(eng, s, 1)));
}

/* ========================================================================
 * Recording functions
 * ======================================================================== */

from_t mhs_midi_record_start(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_record_start(mhs_to_Int(eng, s, 0)));
}

from_t mhs_midi_record_stop(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, midi_record_stop());
}

from_t mhs_midi_save_mid(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_save_mid(mhs_to_Ptr(eng, s, 0)));
}

from_t mhs_midi_save_hs(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_save_hs(mhs_to_Ptr(eng, s, 0)));
}

from_t mhs_midi_record_count(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, midi_record_count());
}

from_t mhs_midi_record_active(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 0, midi_record_active());
}

/* ========================================================================
 * MIDI File I/O functions
 * ======================================================================== */

from_t mhs_midi_read_mid(struct engine *eng, int s) {
    return mhs_from_Int(eng, s, 1, midi_read_mid(mhs_to_Ptr(eng, s, 0)));
}

/* The compiler's own import. mhs.c defines it, but mhs-patch-xffi.py removes
 * the table that lists it. */
extern from_t mhs_mhs_fetch_url(struct engine *eng, int s);

/* ========================================================================
 * FFI table - names must match Midi.hs foreign import declarations
 * ======================================================================== */

static const struct ffi_entry midi_ffi_table[] = {
    /* 0-arity */
    { "mhs_midi_init",    0, ffi_midi_init },
    { "mhs_midi_cleanup", 0, ffi_midi_cleanup },
    { "midi_list_ports", 0, mhs_midi_list_ports },
    { "midi_close",      0, mhs_midi_close },
    { "midi_is_open",    0, mhs_midi_is_open },
    { "midi_panic",      0, mhs_midi_panic },
    /* 1-arity */
    { "midi_port_name",     1, mhs_midi_port_name },
    { "midi_open",          1, mhs_midi_open },
    { "midi_open_virtual",  1, mhs_midi_open_virtual },
    { "midi_sleep",         1, mhs_midi_sleep },
    { "midi_cents_to_bend", 1, mhs_midi_cents_to_bend },
    /* 2-arity */
    { "midi_note_off",   2, mhs_midi_note_off },
    { "midi_program",    2, mhs_midi_program },
    { "midi_pitch_bend", 2, mhs_midi_pitch_bend },
    /* 3-arity */
    { "midi_send",    3, mhs_midi_send },
    { "midi_note_on", 3, mhs_midi_note_on },
    { "midi_cc",      3, mhs_midi_cc },
    /* random numbers */
    { "midi_seed_random",  1, mhs_midi_seed_random },
    { "midi_random",       0, mhs_midi_random },
    { "midi_random_range", 2, mhs_midi_random_range },
    /* recording functions */
    { "midi_record_start",   1, mhs_midi_record_start },
    { "midi_record_stop",    0, mhs_midi_record_stop },
    { "midi_save_mid", 1, mhs_midi_save_mid },
    { "midi_save_hs", 1, mhs_midi_save_hs },
    { "midi_record_count",   0, mhs_midi_record_count },
    { "midi_record_active",  0, mhs_midi_record_active },
    /* MIDI file I/O */
    { "midi_read_mid",      1, mhs_midi_read_mid },
    /* used by the compiler itself */
    { "mhs_fetch_url",      2, mhs_mhs_fetch_url },
    /* sentinel */
    { 0, 0, 0 }
};

/* Override xffi_table - this provides our MIDI FFI to the MicroHs runtime */
const struct ffi_entry *xffi_table = midi_ffi_table;
