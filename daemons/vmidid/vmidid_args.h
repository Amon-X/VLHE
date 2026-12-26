/*
 * vmidid_args.h - the argument list a font switch re-executes with:
 * the start-up arguments, with every setting the control channel can
 * change replaced by its CURRENT value.
 *
 * Copyright (c) 2026 Thomas Tranter
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Part of VLHE. See LICENSE for the full license text.
 *
 * WHY. A font switch (design/58 2a) re-executes the synth, because
 * every voice points into the loaded fonts' sample pool. It used to
 * re-execute with its START-UP arguments, only the -s pairs replaced -
 * so anything set live since (Apply settings: voices, automatic voices,
 * gain, curve, filter, effects, envelope, a rate) went back to what it
 * was at start at the moment the fonts arrived. `vlhe login' had that
 * flaw, and Apply settings sending fonts (2026-10-17) would have made
 * it common: new voices at once, then gone at the next pause.
 *
 * WHAT IS KEPT AS IT WAS: everything the control channel cannot change
 * - -d, -o, -b, -q, -i, -R, -v, -V. WHAT IS REPLACED: -s (the fonts),
 * -p, -A, -a, -g, -L, -F, -E, -M, -B, -r, each dropped wherever it
 * appeared and appended with its live value.
 *
 * A PURE FUNCTION, no globals, so host/tests/test_vmidid_args.c can
 * check it. C89, GCC 2.95.2.
 */

#ifndef VMIDID_ARGS_H
#define VMIDID_ARGS_H

/* The live state to carry over. Words are the -L, -F and -E spellings
 * the parser takes (sf2_mod_law_name(), sf2_mod_vf_name(),
 * render_fx_name()), so this file needs neither the renderer nor the
 * SoundFont reader. */
struct vmidid_live {
    int         voices;         /* -p: the ceiling, not a cut limit   */
    int         auto_on;        /* -A on|off                          */
    int         av[6];          /* -a drain,emergency,healthy,settle,
                                 *    floor,tails (autovoice_get())   */
    long        master;         /* -g, in 1/1024ths (1024 = unity);
                                 *    kept to 2..2048, -g's range     */
    const char *law;            /* -L "spec" | "linear"               */
    const char *velfilter;      /* -F "awe" | "2.01" | "2.04" | "none"*/
    const char *effects;        /* -E "on" | "off" | "reverb" | ...   */
    int         bypass;         /* -B on|off                          */
    int         menv_fast;      /* -M fast | reference                */
    int         rate;           /* -r; 0 leaves the original's alone  */
    const char *font0;          /* -s, the General MIDI font          */
    const char *font1;          /* -s, the song font; "" or "-": none */
};

/* Room for the appended values' text. */
#define VMIDID_ARGS_BUF 256

/*
 * BUILD THE LIST into out[0..max-1], NULL-terminated; the appended
 * values are written into buf, which must outlive out. Returns the
 * count (out[count] is NULL), or -1 when out or buf would overflow -
 * the caller then keeps the synth as it is rather than exec a list
 * cut short.
 */
int vmidid_switch_argv(char *const *in, int inc, const struct vmidid_live *lv,
                       char **out, int max, char *buf, int buflen);

#endif /* VMIDID_ARGS_H */
