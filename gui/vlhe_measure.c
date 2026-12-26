/*
 * vlhe_measure.c - recommend the MIDI settings by measuring the machine.
 *
 * Copyright (c) 2026 Thomas Tranter
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Part of VLHE. See LICENSE for the full license text.
 *
 * The rule and the reasons are in vlhe_measure.h. This file runs
 * synthcost five times on the bench font, fits the cost curve, decides,
 * and - when asked - runs the piece on the user's font to confirm,
 * stepping down until it keeps up (three runs at most).
 *
 * THE CHILD IS RUN WITH fork AND execv, NO SHELL - a font with a space
 * in its path is ordinary - and read through a pipe with select(), so
 * a caller's progress callback is called within half a second of a
 * line arriving and can stop the run (the control centre's Stop). Its
 * stderr goes to a fresh private file (vlhe_tmp_open, design/48 S6)
 * whose last line becomes the error when a run fails. The pid
 * signalled is the one fork() returned, guarded on pid > 0 - CLAUDE.md
 * section 1, after kill(-1) took the user's X session twice.
 *
 * C89, GCC 2.95.2.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sys/stat.h>

#include "vlhe_backend.h"
#include "vlhe_conf.h"
#include "vlhe_measure.h"

/* ------------------------------------------------------------------ */
/* The pieces                                                          */
/* ------------------------------------------------------------------ */

int
vlhe_measure_fixture(char *out, int max)
{
    return vlhe_measure_data_path("measure.mid", out, max);
}

int
vlhe_measure_tool(char *out, int max)
{
    return vlhe_measure_tool_path(out, max);
}

/*
 * THE GENERAL MIDI FONT IN USE - bank 0 of what the synth would load:
 * the user's Font0, else the machine's DefaultFont0. Only the
 * confirmation needs it.
 */
int
vlhe_measure_font(char *out, int max)
{
    struct vlhe_font fonts[VLHE_MAX_FONTS];
    int n, i;

    n = vlhe_fonts_effective(fonts, VLHE_MAX_FONTS, NULL);
    for (i = 0; i < n; i++) {
        if (fonts[i].bank == 0 && fonts[i].path[0] != '\0'
            && (int) strlen(fonts[i].path) < max) {
            strcpy(out, fonts[i].path);
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* One run                                                             */
/* ------------------------------------------------------------------ */

struct run_ctx {
    struct vlhe_measure_run *run;
    long                     length_x10;    /* the file's seconds     */
    int                      have_measure;
    vlhe_measure_progress    cb;
    void                    *arg;
    int                      stopped;
};

static void
set_err(char *err, int errmax, const char *text)
{
    if (err == NULL || errmax <= 0)
        return;
    strncpy(err, text, (size_t) errmax - 1);
    err[errmax - 1] = '\0';
}

/* A `key=' field of the measure line, as a long; `def' when absent. */
static long
field_long(const char *line, const char *key, long def)
{
    const char *p = strstr(line, key);

    if (p == NULL)
        return def;
    return atol(p + strlen(key));
}

/*
 * ONE LINE OF synthcost -m. `length L', `second S ...', `measure ...'.
 * Anything else is ignored - a future synthcost may say more.
 */
static void
run_line(struct run_ctx *c, const char *line)
{
    struct vlhe_measure_run *r = c->run;

    if (strncmp(line, "length ", 7) == 0) {
        c->length_x10 = (long) (atof(line + 7) * 10.0 + 0.5);
    } else if (strncmp(line, "second ", 7) == 0) {
        long s = atol(line + 7);

        if (c->cb != NULL && !c->stopped
            && c->cb("second", s + 1, (c->length_x10 + 9) / 10,
                     0, 0, c->arg) != 0)
            c->stopped = 1;
    } else if (strncmp(line, "measure ", 8) == 0) {
        char fx[8];
        double mv = 0.0;

        fx[0] = '\0';
        if (sscanf(line + 8,
                   "rate=%d voices=%d fx=%7s block=%*d blocks=%ld"
                   " over=%ld p99=%d worst=%d mean=%d meanvoices=%lf",
                   &r->rate, &r->voices, fx, &r->blocks, &r->over,
                   &r->p99_pct, &r->worst_pct, &r->mean_pct, &mv) == 9) {
            r->fx = strcmp(fx, "on") == 0;
            r->meanvoices_x10 = (int) (mv * 10.0 + 0.5);
            r->mean_us   = field_long(line, " meanus=", 0);
            r->p99_us    = field_long(line, " p99us=", 0);
            r->budget_us = field_long(line, " budgetus=", 0);
            c->have_measure = 1;
        }
    }
}

/* THE MARGIN FOR A CONFIRMATION RUN, in one place. */
static int
run_fits(const struct vlhe_measure_run *r)
{
    if (r->blocks <= 0)
        return 0;
    if (r->over * 100L > r->blocks * VLHE_MEASURE_OVER_PCT)
        return 0;
    if (r->p99_pct > VLHE_MEASURE_P99_PCT)
        return 0;
    return 1;
}

static void
reap_child(pid_t pid, int *st)
{
    if (pid <= 0)
        return;
    kill(pid, SIGTERM);
    waitpid(pid, st, 0);
}

/*
 * RUN synthcost ONCE on `font' and `mid'. Returns 0 with `c->run'
 * filled, -1 with `err'. `c->stopped' set means the callback asked to
 * stop; the child was killed and -1 is returned with err "stopped".
 */
static int
run_one(const char *tool, const char *mid, const char *font,
        int rate, int voices, int fx, int bench, struct run_ctx *c,
        char *err, int errmax)
{
    char  rbuf[16], vbuf[16];
    char *argv[12];
    int   fd[2], st = 0, errfd = -1;
    char  errfile[64];
    pid_t pid;
    char  acc[1024];
    int   alen = 0, eof = 0, na = 0;

    sprintf(rbuf, "%d", rate);
    sprintf(vbuf, "%d", voices);
    argv[na++] = (char *) tool;
    argv[na++] = (char *) "-m";
    argv[na++] = (char *) "-r";
    argv[na++] = rbuf;
    argv[na++] = (char *) "-p";
    argv[na++] = vbuf;
    argv[na++] = (char *) "-E";
    argv[na++] = (char *) (fx ? "on" : "off");
    argv[na++] = (char *) font;
    argv[na++] = (char *) mid;
    argv[na]   = NULL;

    memset(c->run, 0, sizeof *c->run);
    c->run->bench = bench;
    c->length_x10 = 0;
    c->have_measure = 0;
    c->stopped = 0;

    if (pipe(fd) != 0) {
        set_err(err, errmax, "cannot make a pipe");
        return -1;
    }
    errfile[0] = '\0';
    errfd = vlhe_tmp_open(errfile, sizeof errfile, "vlhe-measure");

    pid = fork();
    if (pid < 0) {
        close(fd[0]); close(fd[1]);
        if (errfd >= 0) { close(errfd); unlink(errfile); }
        set_err(err, errmax, "cannot start the measuring program");
        return -1;
    }
    if (pid == 0) {
        int null = open("/dev/null", O_WRONLY);

        close(fd[0]);
        dup2(fd[1], 1);
        close(fd[1]);
        if (errfd >= 0)
            dup2(errfd, 2);
        else if (null >= 0)
            dup2(null, 2);
        if (null >= 0 && null > 2)
            close(null);
        if (errfd > 2)
            close(errfd);
        execv(tool, argv);
        _exit(127);
    }
    close(fd[1]);

    while (!eof) {
        fd_set         rf;
        struct timeval tv;

        FD_ZERO(&rf);
        FD_SET(fd[0], &rf);
        tv.tv_sec  = 0;
        tv.tv_usec = 500000;
        if (select(fd[0] + 1, &rf, NULL, NULL, &tv) > 0) {
            int got = read(fd[0], acc + alen, sizeof acc - 1 - (size_t) alen);

            if (got <= 0) {
                eof = 1;
            } else {
                char *s = acc, *nl;

                alen += got;
                acc[alen] = '\0';
                while ((nl = strchr(s, '\n')) != NULL) {
                    *nl = '\0';
                    run_line(c, s);
                    s = nl + 1;
                }
                alen = (int) strlen(s);
                memmove(acc, s, (size_t) alen + 1);
                if (alen >= (int) sizeof acc - 1)
                    alen = 0;       /* not one of ours - dropped */
            }
        } else if (c->cb != NULL && !c->stopped
                   && c->cb("second", -1, 0, 0, 0, c->arg) != 0) {
            /* A QUIET HALF SECOND: let the caller pump its window and
             * say stop. `a' = -1 means no new second. */
            c->stopped = 1;
        }
        if (c->stopped) {
            reap_child(pid, &st);
            close(fd[0]);
            if (errfd >= 0) { close(errfd); unlink(errfile); }
            set_err(err, errmax, "stopped");
            return -1;
        }
    }
    close(fd[0]);
    waitpid(pid, &st, 0);

    if (!c->have_measure
        || !(WIFEXITED(st) && (WEXITSTATUS(st) == 0 || WEXITSTATUS(st) == 3))) {
        /* THE LAST LINE IT SAID, if any - a font it could not read, a
         * fixture that is not a MIDI file - is the message. */
        char why[160];

        why[0] = '\0';
        if (errfd >= 0) {
            off_t end = lseek(errfd, 0L, SEEK_END);

            if (end > 0) {
                char  buf[512];
                long  start = end > (off_t) sizeof buf
                              ? (long) (end - (off_t) sizeof buf) : 0L;
                int   n;

                lseek(errfd, (off_t) start, SEEK_SET);
                n = read(errfd, buf, sizeof buf - 1);
                if (n > 0) {
                    char *p, *last;

                    buf[n] = '\0';
                    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
                        buf[--n] = '\0';
                    last = buf;
                    for (p = buf; *p != '\0'; p++)
                        if (*p == '\n')
                            last = p + 1;
                    strncpy(why, last, sizeof why - 1);
                    why[sizeof why - 1] = '\0';
                }
            }
        }
        if (why[0] != '\0')
            set_err(err, errmax, why);
        else if (WIFEXITED(st) && WEXITSTATUS(st) == 127)
            set_err(err, errmax, "the measuring program could not be run");
        else
            set_err(err, errmax, "the measuring program did not report");
        if (errfd >= 0) { close(errfd); unlink(errfile); }
        return -1;
    }
    if (errfd >= 0) { close(errfd); unlink(errfile); }

    c->run->fits = run_fits(c->run);
    return 0;
}

/* ------------------------------------------------------------------ */
/* The curve                                                           */
/* ------------------------------------------------------------------ */

/* THE LADDER RUNG AT OR BELOW `v'; 0 when `v' is under the bottom. */
static int
ladder_down(long v)
{
    static const int ladder[VLHE_MEASURE_NLADDER] = VLHE_MEASURE_LADDER;
    int i;

    for (i = 0; i < VLHE_MEASURE_NLADDER; i++)
        if (v >= ladder[i])
            return ladder[i];
    return 0;
}

/* THE HIGHEST RUNG ANY RECOMMENDATION MAY HAVE: twice the bench's top
 * (the line followed one doubling past its last point, no further), and
 * never past what this build's synth can hold. */
static long
ladder_ceiling(void)
{
    long c = 2L * VLHE_BENCH_TOP;

    if (c > VLHE_MAX_VOICES)
        c = VLHE_MAX_VOICES;
    return c;
}

/* THE RUNG AT OR BELOW `v', no higher than the ceiling. */
static int
ladder_fit(long v)
{
    if (v > ladder_ceiling())
        v = ladder_ceiling();
    return ladder_down(v);
}

/* THE RUNG BELOW `v'; 0 when `v' is the bottom. */
static int
ladder_next(int v)
{
    static const int ladder[VLHE_MEASURE_NLADDER] = VLHE_MEASURE_LADDER;
    int i;

    for (i = 0; i < VLHE_MEASURE_NLADDER - 1; i++)
        if (v == ladder[i])
            return ladder[i + 1];
    return 0;
}

/*
 * THE LINE THROUGH THE THREE ON-RUNS, least squares: cost = a + b.v,
 * in microseconds, b in tenths. Three points, so the fit is light; it
 * refuses (0) when the slope is not positive - a machine so fast the
 * timer cannot see the voices, which is the same answer as "everything
 * fits".
 */
static int
fit_curve(const struct vlhe_measure_run *r, int n, long *a_us, long *b_x10)
{
    double sx = 0, sy = 0, sxx = 0, sxy = 0, cnt = 0, a, b;
    int i;

    for (i = 0; i < n; i++) {
        double x = r[i].voices, y = r[i].mean_us;

        sx += x; sy += y; sxx += x * x; sxy += x * y; cnt += 1;
    }
    if (cnt < 2 || cnt * sxx - sx * sx <= 0.0)
        return 0;
    b = (cnt * sxy - sx * sy) / (cnt * sxx - sx * sx);
    a = (sy - b * sx) / cnt;
    if (b <= 0.0)
        return 0;
    if (a < 0.0)
        a = 0.0;
    *a_us  = (long) (a + 0.5);
    *b_x10 = (long) (b * 10.0 + 0.5);
    return 1;
}

/* THE VOICES THAT FIT at `budget' with fixed cost `a': (target - a)/b. */
static long
voices_that_fit(long budget_us, int k_x100, long a_us, long b_x10)
{
    double target = (double) budget_us * VLHE_MEASURE_P99_PCT / 100.0
                    * 100.0 / (double) k_x100;
    double v;

    if (b_x10 <= 0)
        return 9999;                    /* the timer saw nothing: all fit */
    v = (target - (double) a_us) / ((double) b_x10 / 10.0);
    if (v < 0.0)
        v = 0.0;
    return (long) v;
}

/* ------------------------------------------------------------------ */
/* The procedure                                                       */
/* ------------------------------------------------------------------ */

static int
announce(struct run_ctx *c, int n, int rate, int voices, int fx, int bench)
{
    if (c->cb != NULL
        && c->cb("run", n, rate, voices, fx + (bench ? 0 : 2), c->arg) != 0) {
        c->stopped = 1;
        return -1;
    }
    return 0;
}

static int
finished(struct run_ctx *c, int n)
{
    if (c->cb != NULL
        && c->cb("done", n, c->run->bench ? c->run->mean_us : c->run->fits,
                 c->run->p99_pct, c->run->worst_pct, c->arg) != 0) {
        c->stopped = 1;
        return -1;
    }
    return 0;
}

/* ONE BENCH RUN: bench-VOICES.mid on the bench font at 44100, into
 * out->run[*n]; *n counts it. 0, or -1 with `err' set. */
static int
bench_one(const char *tool, const char *bfont, int voices, int fx,
          struct run_ctx *c, struct vlhe_measure_result *out, int *n,
          char *err, int errmax)
{
    char name[32], bmid[VLHE_PATH_MAX];
    struct vlhe_measure_run *r;

    sprintf(name, "bench-%d.mid", voices);
    if (!vlhe_measure_data_path(name, bmid, sizeof bmid)) {
        set_err(err, errmax, "a benchmark fixture (bench-N.mid) is not installed");
        return -1;
    }
    r = &out->run[*n];
    c->run = r;
    if (announce(c, *n + 1, 44100, voices, fx, 1) != 0) {
        set_err(err, errmax, "stopped");
        return -1;
    }
    if (run_one(tool, bmid, bfont, 44100, VLHE_BENCH_TOP, fx, 1,
                c, err, errmax) != 0)
        return -1;
    r->voices = voices;                 /* the cap was the bench's top;
                                         * the file held this many */
    (*n)++;
    out->nruns = *n;
    if (finished(c, *n) != 0) {
        set_err(err, errmax, "stopped");
        return -1;
    }
    if (r->mean_us <= 0 || r->budget_us <= 0) {
        set_err(err, errmax, "the measuring program gave no block times"
                             " - an old synthcost?");
        return -1;
    }
    return 0;
}

/* A RUN'S BURST FACTOR: its 99th-percentile block over its mean, x100;
 * 0 when the tool gave no p99 (the caller's floor then applies). */
static int
run_k(const struct vlhe_measure_run *r)
{
    if (r->mean_us <= 0 || r->p99_us <= 0)
        return 0;
    return (int) (r->p99_us * 100L / r->mean_us);
}

/* THE MEDIAN burst factor of `n' runs (n odd here: the five). */
static int
median_k(const struct vlhe_measure_run *r, int n)
{
    int k[VLHE_BENCH_RUNS], i, j, t;

    if (n > VLHE_BENCH_RUNS)
        n = VLHE_BENCH_RUNS;
    for (i = 0; i < n; i++)
        k[i] = run_k(&r[i]);
    for (i = 1; i < n; i++)             /* insertion sort, five values */
        for (j = i; j > 0 && k[j - 1] > k[j]; j--) {
            t = k[j]; k[j] = k[j - 1]; k[j - 1] = t;
        }
    return k[n / 2];
}

#define BUDGET_44100  5804L
#define BUDGET_22050  11609L

int
vlhe_measure(const char *font, int confirm, vlhe_measure_progress cb,
             void *arg, struct vlhe_measure_result *out,
             char *err, int errmax)
{
    char tool[VLHE_PATH_MAX], bfont[VLHE_PATH_MAX];
    struct run_ctx c;
    struct vlhe_measure_run *r = NULL;  /* set per confirmation run */
    struct vlhe_measure_run bench[VLHE_BENCH_RUNS];   /* the five, after
                                                     * any re-time */
    static const int bench_voices[VLHE_BENCH_RUNS] = { 128, 64, 32, 16, 16 };
    static const int bench_fx[VLHE_BENCH_RUNS]     = { 1, 1, 1, 1, 0 };
    long a_on, a_off, b_x10, v44, v22, v22off, budget44, budget22;
    int  k_x100, n = 0, i;

    set_err(err, errmax, "");
    if (out == NULL)
        return -1;
    memset(out, 0, sizeof *out);

    if (!vlhe_measure_tool_path(tool, sizeof tool)) {
        set_err(err, errmax, "the measuring program (synthcost) is not installed");
        return -1;
    }
    if (!vlhe_measure_data_path("bench.sf2", bfont, sizeof bfont)) {
        set_err(err, errmax, "the benchmark font (bench.sf2) is not installed");
        return -1;
    }

    memset(&c, 0, sizeof c);
    c.cb  = cb;
    c.arg = arg;

    /* ---- the five bench runs, at 44100 ---- */
    for (i = 0; i < VLHE_BENCH_RUNS; i++)
        if (bench_one(tool, bfont, bench_voices[i], bench_fx[i], &c, out,
                      &n, err, errmax) != 0)
            return -1;
    memcpy(bench, out->run, sizeof bench);

    /* ---- one re-time, of a run whose bursts stand out ----
     * 2026-10-15, the Tyan: the same machine minutes apart said 96 voices
     * at 44100 from the console, 64 in a konsole and 128 at 22050 from
     * the control centre, with the MEANS within 1% - only the worst
     * run's p99/mean moved, from at most 1.36 to the 2.00 cap. One burst
     * on the desktop in one 2-second run decided the whole answer. So
     * the run whose factor is furthest above the median is timed once
     * more and the lower of its two runs kept, and the factor used is
     * the MEDIAN of the five, not the worst (the user's choice). */
    {
        int med = median_k(bench, VLHE_BENCH_RUNS), w = 0;

        for (i = 1; i < VLHE_BENCH_RUNS; i++)
            if (run_k(&bench[i]) > run_k(&bench[w]))
                w = i;
        if (med > 0
            && (long) run_k(&bench[w]) * 100L > (long) med * VLHE_MEASURE_K_OUTLIER
            && n < VLHE_MEASURE_MAX_RUNS) {
            if (bench_one(tool, bfont, bench_voices[w], bench_fx[w], &c, out,
                          &n, err, errmax) != 0)
                return -1;
            if (run_k(&out->run[n - 1]) < run_k(&bench[w]))
                bench[w] = out->run[n - 1];
        }
    }

    /* ---- the curve ---- */
    if (!fit_curve(bench, VLHE_BENCH_RUNS - 1, &a_on, &b_x10)) {
        /* Too fast to measure: the timer saw no difference between 16
         * and 128 voices. Everything fits. */
        a_on = bench[0].mean_us;
        b_x10 = 0;
    }
    a_off = bench[VLHE_BENCH_RUNS - 1].mean_us - (b_x10 * 16L) / 10L;
    if (a_off < 0)
        a_off = 0;
    if (a_off > a_on)
        a_off = a_on;
    k_x100 = median_k(bench, VLHE_BENCH_RUNS);
    if (k_x100 < VLHE_MEASURE_K_MIN)
        k_x100 = VLHE_MEASURE_K_MIN;
    if (k_x100 > VLHE_MEASURE_K_MAX)
        k_x100 = VLHE_MEASURE_K_MAX;
    out->per_voice_us_x10 = b_x10;
    out->fixed_on_us  = a_on;
    out->fixed_off_us = a_off;
    out->k_x100 = k_x100;

    /* The deadlines: the tool said 44100's; 22050's is twice it. */
    budget44 = bench[0].budget_us > 0 ? bench[0].budget_us : BUDGET_44100;
    budget22 = budget44 * 2L;
    if (budget22 < BUDGET_22050 - 10 || budget22 > BUDGET_22050 + 10)
        budget22 = BUDGET_22050;

    v44    = voices_that_fit(budget44, k_x100, a_on, b_x10);
    v22    = voices_that_fit(budget22, k_x100, a_on, b_x10);
    v22off = voices_that_fit(budget22, k_x100, a_off, b_x10);

    /* ---- the decision ---- */
    if (v44 >= 64) {
        out->rate = 44100; out->voices = ladder_fit(v44);
        out->reverb = out->chorus = 1; out->fits = 1;
    } else if (ladder_fit(v22) >= 16) {
        out->rate = 22050; out->voices = ladder_fit(v22);
        out->reverb = out->chorus = 1; out->fits = 1;
    } else if (ladder_fit(v22off) >= 16) {
        out->rate = 22050; out->voices = ladder_fit(v22off);
        out->reverb = out->chorus = 0; out->fits = 1;
    } else {
        out->rate = 22050; out->voices = 16;
        out->reverb = out->chorus = 0; out->fits = 0;
    }

    /* ---- the confirmation, if asked ---- */
    if (!confirm)
        return 0;
    {
        char piece[VLHE_PATH_MAX], fnt[VLHE_PATH_MAX];
        int  tries;

        if (font != NULL && font[0] != '\0') {
            if ((int) strlen(font) >= (int) sizeof fnt) {
                out->confirm = -1;
                return 0;
            }
            strcpy(fnt, font);
        } else if (!vlhe_measure_font(fnt, sizeof fnt)) {
            out->confirm = -1;          /* no font to confirm with */
            return 0;
        }
        if (access(fnt, R_OK) != 0
            || !vlhe_measure_data_path("measure.mid", piece, sizeof piece)) {
            out->confirm = -1;
            return 0;
        }
        strcpy(out->font, fnt);

        /* At the recommendation; while it falls behind, down and again,
         * VLHE_MEASURE_TRIES runs at most (effects off at the floor). */
        for (tries = 0; tries < VLHE_MEASURE_TRIES && n < VLHE_MEASURE_MAX_RUNS;
             tries++) {
            long scaled;

            int fx = out->reverb;

            r = &out->run[n];
            c.run = r;
            if (announce(&c, n + 1, out->rate, out->voices, fx, 0) != 0) {
                set_err(err, errmax, "stopped");
                return -1;
            }
            if (run_one(tool, piece, fnt, out->rate, out->voices, fx, 0, &c,
                        err, errmax) != 0)
                return -1;
            n++;
            out->nruns = n;
            if (finished(&c, n) != 0) {
                set_err(err, errmax, "stopped");
                return -1;
            }
            if (r->fits) {
                out->fits = 1;
                out->confirm = tries == 0 ? 1 : 2;
                return 0;
            }
            /* STEP DOWN. What the piece itself showed: the voices that
             * would bring its 99th percentile to the margin. */
            out->confirm = 2;
            scaled = (long) out->voices * VLHE_MEASURE_P99_PCT
                     / (r->p99_pct > 0 ? r->p99_pct : 1);
            if (out->rate == 44100 && out->voices > 64) {
                /* Above the default: as far down as the piece says, one
                 * rung at least, and not under 64 at this rate. */
                int v = ladder_fit(scaled);

                if (v >= out->voices)
                    v = ladder_next(out->voices);
                if (v < 64)
                    v = 64;
                out->voices = v;
            } else if (out->rate == 44100) {
                /* 44100/64 fell behind: 22050 next, at what both the curve
                 * and the piece (twice the time per block) say fits. */
                int v = ladder_fit(v22), w = ladder_fit(scaled * 2L);

                if (w < v)
                    v = w;
                out->rate = 22050;
                out->voices = v >= 16 ? v : 16;
                out->reverb = out->chorus = 1;
            } else if (out->voices > 16) {
                int v = ladder_fit(scaled);

                if (v >= out->voices || v == 0)
                    v = ladder_next(out->voices);
                out->voices = v >= 16 ? v : 16;
            } else if (out->reverb) {
                out->reverb = out->chorus = 0;
            } else {
                out->fits = 0;          /* the floor fell behind */
                return 0;
            }
        }
        out->fits = r->fits;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* The machine-readable form                                           */
/* ------------------------------------------------------------------ */

int
vlhe_measure_parse_recommend(const char *line, struct vlhe_measure_result *out)
{
    int  rate, voices, reverb, chorus, fits, runs;
    const char *f;

    if (line == NULL || out == NULL || strncmp(line, "recommend ", 10) != 0)
        return 0;
    if (sscanf(line + 10,
               "rate=%d voices=%d reverb=%d chorus=%d fits=%d runs=%d",
               &rate, &voices, &reverb, &chorus, &fits, &runs) != 6)
        return 0;
    memset(out, 0, sizeof *out);
    out->rate   = rate;
    out->voices = voices;
    out->reverb = reverb ? 1 : 0;
    out->chorus = chorus ? 1 : 0;
    out->fits   = fits ? 1 : 0;
    out->nruns  = runs;
    out->confirm          = (int) field_long(line, " confirm=", 0);
    out->per_voice_us_x10 = (long) (atof(strstr(line, " pervoice=") != NULL
                                         ? strstr(line, " pervoice=") + 10 : "0")
                                    * 10.0 + 0.5);
    out->fixed_on_us      = field_long(line, " fixed=", 0);
    out->fixed_off_us     = field_long(line, " fixedoff=", 0);
    out->k_x100           = (int) field_long(line, " k=", 0);
    f = strstr(line, " font=");
    if (f != NULL) {
        f += 6;
        strncpy(out->font, f, sizeof out->font - 1);
        out->font[sizeof out->font - 1] = '\0';
    }
    return 1;
}
