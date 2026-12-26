/*
 * vlhe_measure.h - recommend the MIDI settings by MEASURING the
 *                  machine, not by reading its CPU.
 *
 * Copyright (c) 2026 Thomas Tranter
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Part of VLHE. See LICENSE for the full license text.
 *
 * WHY MEASURE - design/54 G25. A table from /proc/cpuinfo is cheap
 * and wrong for the one pair measured: the P1 reports 465 bogomips,
 * the Red Hat 6 Pentium Pro 133 reports 133, and at 22050 both
 * sustain the same 16 voices. The synth's cost is FPU and memory, and
 * the only thing that knows what this machine does with it is this
 * machine rendering.
 *
 * WHAT IS MEASURED - the rethink of 2026-10-08, after the first form
 * (a search over renders of a real piece, three to five of them, 2:40
 * on the Red Hat guest) and the user's "is there a better way?". The
 * synth's cost is dominated by how many voices are SOUNDING: the P1's
 * per-second curves show the worst block within 1.1-1.3x of a dense
 * second's mean, with the 2x spikes only at onsets in sparse seconds.
 * So the machine is measured by HOLDING voices and reading the block
 * cost - a cost curve, not a search:
 *
 *   run 1  128 voices, effects on     }  data/bench.sf2, OUR font, 9 KB:
 *   run 2   64 voices, effects on     }  one looped bright sample at
 *   run 3   32 voices, effects on     }  32000 Hz (so every voice
 *   run 4   16 voices, effects on     }  resamples), the filter on
 *   run 5   16 voices, effects off    }  every voice. 2 s each.
 *
 * all at 44100 through `synthcost -m' (the daemon's own event loop at
 * its 256-frame block, built with its flags), reading the mean block
 * time in microseconds. A line through runs 1-4 gives the cost per
 * voice (b) and the fixed cost per block with effects (a_on); run 5
 * gives the fixed cost without them (a_off). THE BLOCK COST DOES NOT
 * DEPEND ON THE RATE - a block is 256 frames whichever the rate, so
 * the work is the same and only the DEADLINE changes (5804 us at
 * 44100, 11609 at 22050); measured on this workstation, 282 against
 * 290 us for 64 voices. One rate measured, both decided.
 *
 * THE DECISION. The margin is on the 99th-percentile block, 85% of the
 * deadline (headroom for a game and the pump beside the synth); the
 * curve is of means, so the target mean is 85% / k, with k the
 * p99-to-mean ratio this machine showed in its own runs (clamped to
 * 1.1 .. 2.0 - the scheduling jitter it actually has, not a guess).
 * k IS THE MEDIAN OF THE FIVE RUNS' RATIOS, NOT THE WORST - 2026-10-15:
 * on the Tyan the worst run's ratio moved from at most 1.36 to the 2.00
 * cap with what was on the screen while the means held within 1%, so
 * one burst in one 2-second run turned 96 voices at 44100 into 128 at
 * 22050. And a run whose ratio is 125% of the median or more is timed
 * ONCE more first, the lower of its two runs kept (the re-time shows as
 * a sixth run).
 * Then, per rate, the voices that fit are (target - a) / b, and:
 *
 *   44100 Hz with the effects and as many voices as fit, if that is 64
 *   or more, rounded down to 256/192/128/96/64;
 *   else 22050 Hz with as many as fit, rounded down to the ladder;
 *   else 22050 Hz with the effects off and as many as fit then;
 *   else 22050 Hz, 16 voices, effects off, and fits = 0: this machine
 *   cannot keep up with the test piece, and the caller says so.
 *
 * WHY 44100 ONLY AT 64 VOICES OR MORE: halving the rate doubles the
 * time per block, so 22050 at 48 voices beats 44100 at 24; more notes
 * sounding is what a listener hears first. The rate wins once the
 * machine holds the default 64 at it.
 *
 * ABOVE 64 - 2026-10-09. The ladder topped out at 64, the default, so
 * every machine that could hold it was told 64: the Tyan's 1 GHz the
 * same as the Soyo's 733, and the Tyan, held to 64 on the test piece,
 * stole 627 notes. The bench now reaches 128 (bench-128.mid) and the
 * ladder goes to 256 - TWICE THE HIGHEST COUNT MEASURED, so the line is
 * never followed more than one doubling past its last point - and never
 * past the build's own cap (VLHE_MAX_VOICES). The cost is linear in the
 * voices this far: bench-128 costs 553 us here against 288 for 64.
 *
 * WHAT A FONT-FREE MEASUREMENT CANNOT SEE: the user's own font - its
 * layering, its filter share, its sample rates - which on the P1 moved
 * the per-voice cost by 25% between the SC-55 and the MT32. The bench
 * font is built to the expensive end (filter on every voice, every
 * voice resampling), so the recommendation errs low. THE CONFIRMATION
 * IS THE USER'S CHOICE: with `confirm' asked for, the recommended
 * setting is then run on data/measure.mid (gmstriving's hardest 23
 * seconds) with the General MIDI font in use; if it falls behind, the
 * recommendation steps down and the piece is run again, up to three
 * times in all. A step from above 64 goes as far as the piece's own
 * 99th percentile says (voices x 85% / p99), not one rung, so a
 * recommendation of 256 is not walked down a 23-second run at a time.
 * The piece can only test as many voices as it sounds - it reached 160
 * on the Tyan with no cap - which is the other reason for the 256 top.
 * Silence is the worse failure, so every rounding here is downward.
 *
 * WHO CALLS IT. `vlhe measure [-c]' (vlhe_cli.c) for the console and
 * for setup-vlhe; the control centre's Midi Settings page runs
 * `vlhe measure -m' as a child of its own binary and reads the lines
 * below. One implementation.
 *
 * C89, GCC 2.95.2.
 */

#ifndef VLHE_MEASURE_H
#define VLHE_MEASURE_H

#include "vlhe_backend.h"

/* The margin and the burst factor's bounds - see above. */
#define VLHE_MEASURE_P99_PCT    85      /* 99th percentile, % of deadline */
#define VLHE_MEASURE_K_MIN      110     /* p99/mean, x100, at least      */
#define VLHE_MEASURE_K_MAX      200     /* ... and at most                */
#define VLHE_MEASURE_K_OUTLIER  125     /* a run's p99/mean this % of the
                                         * median or more: re-timed once  */
#define VLHE_MEASURE_OVER_PCT   1       /* a confirmation run's blocks
                                         * over the deadline, at most, % */

/* The voice ladder, highest first. Its top is twice the bench's top. */
#define VLHE_MEASURE_LADDER     { 256, 192, 128, 96, 64, 48, 32, 24, 16 }
#define VLHE_MEASURE_NLADDER    9
#define VLHE_MEASURE_TRIES      3       /* confirmations, at most        */
#define VLHE_MEASURE_MAX_RUNS   9       /* five bench runs, one re-time,
                                         * up to three confirmations     */

/* The bench runs, in order, and the most voices one holds. */
#define VLHE_BENCH_RUNS         5
#define VLHE_BENCH_TOP          128

/* One synthcost run's `measure' line, as parsed. */
struct vlhe_measure_run {
    int  rate;
    int  voices;
    int  fx;                    /* effects on (reverb and chorus) */
    int  bench;                 /* 1: a bench run; 0: the piece   */
    long blocks;
    long over;
    int  p99_pct;
    int  worst_pct;
    int  mean_pct;
    int  meanvoices_x10;        /* mean voices sounding, tenths */
    long mean_us;               /* the mean block, microseconds */
    long p99_us;
    long budget_us;             /* the deadline at that rate      */
    int  fits;                  /* the confirmation's verdict     */
};

struct vlhe_measure_result {
    int  rate;                  /* the recommendation                  */
    int  voices;
    int  reverb;
    int  chorus;
    int  fits;                  /* 1: it meets the margin; 0: even the
                                 * floor misses - say so                */
    int  nruns;
    struct vlhe_measure_run run[VLHE_MEASURE_MAX_RUNS];
    /* THE CURVE - microseconds per block at the daemon's 256 frames. */
    long per_voice_us_x10;      /* b, tenths of a microsecond          */
    long fixed_on_us;           /* a_on: the block with effects, no voices */
    long fixed_off_us;          /* a_off: without effects              */
    int  k_x100;                /* p99/mean this machine showed, x100  */
    /* THE CONFIRMATION - 0 not asked, 1 confirmed at the recommendation,
     * 2 fell behind, the recommendation stepped down one rung (and
     * confirmed there, or not: `fits' says), -1 asked but no General
     * MIDI font is set. */
    int  confirm;
    char font[VLHE_PATH_MAX];   /* the font confirmed with, if any     */
};

/*
 * PROGRESS, line by line, as the runs go. `kind' is one of:
 *   "run"      a run starts: `a' its number (1..), `b' rate, `c' voices,
 *              `d' effects (1/0) + 2 when it is the piece, not the bench
 *   "second"   a second rendered: `a' the second (-1: a quiet tick, no
 *              new second), `b' the run's length in seconds (0 until
 *              known)
 *   "done"     a run finished: `a' its number, `b' 1 if it fitted (a
 *              confirmation) or the mean block in microseconds (a bench
 *              run), `c' p99 (% of deadline), `d' worst (%)
 * Returns 0 to carry on, non-zero to stop (the caller cancelled).
 */
typedef int (*vlhe_measure_progress)(const char *kind, long a, long b,
                                     long c, long d, void *arg);

/*
 * RUN THE PROCEDURE. `confirm' asks for the run of the piece on the
 * General MIDI font in use (`font', or NULL for the user's Font0, else
 * the machine's DefaultFont0) after the bench. Returns 0 and fills
 * `out'; -1 with `err' when it could not run (no tool, no bench files,
 * a run failed) or was stopped. A missing font with `confirm' is NOT a
 * failure: the bench answer stands and out->confirm says -1.
 */
int vlhe_measure(const char *font, int confirm, vlhe_measure_progress cb,
                 void *arg, struct vlhe_measure_result *out,
                 char *err, int errmax);

/*
 * THE PIECES, so a caller can say what it will do before doing it:
 * the piece's and the tool's paths (0 when not found) and the font
 * the confirmation would use (0 when none).
 */
int vlhe_measure_fixture(char *out, int max);
int vlhe_measure_tool(char *out, int max);
int vlhe_measure_font(char *out, int max);

/*
 * THE MACHINE-READABLE LINES `vlhe measure -m' PRINTS, and the parser
 * for them - what the control centre reads from its child. One line
 * each, `\n'-terminated:
 *   run N rate=R voices=V fx=on|off bench=0|1
 *   second S of L
 *   done N fits=0|1 p99=P worst=W meanus=M
 *   recommend rate=R voices=V reverb=0|1 chorus=0|1 fits=0|1 runs=N
 *             confirm=C pervoice=B.B fixed=A fixedoff=A2 k=K font=PATH
 *   error TEXT
 * vlhe_measure_parse_recommend() fills `out' from a `recommend' line;
 * returns 1 on success, 0 when the line is not one.
 */
int vlhe_measure_parse_recommend(const char *line,
                                 struct vlhe_measure_result *out);

#endif /* VLHE_MEASURE_H */
