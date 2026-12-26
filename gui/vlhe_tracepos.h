/*
 * vlhe_tracepos.h - where the trace reader got to in each module's
 * ring, saved when it stops, so the reader started after a Reload does
 * not write the run's lines a second time.
 *
 * Copyright (c) 2026 Thomas Tranter
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Part of VLHE. See LICENSE for the full license text.
 *
 * WHY (design/54 G26, section 9c item 4, 2026-10-17). A Reload removes
 * one module, and an open /proc/<module>-trace pins its module, so the
 * capture's one reader - which holds all three rings - is stopped
 * before the rmmod and started again after (vlhe_capture_resume()). A
 * new reader starts at the oldest line each ring still holds, and a
 * module that was NOT reloaded still holds the whole run: on the Tyan,
 * 2026-10-17, 315 lines were written twice.
 *
 * SO THE STOPPING READER SAVES ITS POSITION - each module's last line
 * written, its stamp and sequence number - to FILE.pos beside the log
 * it wrote (`vlhe trace -o|-a FILE'), and a reader started with -a
 * loads it and drops ring lines no newer. Nothing reads the log. A
 * reader killed outright leaves no file, and the result is the old
 * duplicates, never lost lines. A module that was reloaded restarts
 * its sequence at 0 but its stamps are later, so nothing of it is
 * dropped. (The first fix read trace.log for the same marks; parked on
 * branch trace-resume-reads-log, 0a680e42 - trace_seen() and
 * trace_mark_raise() come from it.)
 *
 * STATIC FUNCTIONS IN A HEADER so gui/vlhe_cli.c and the host test
 * (host/tests/test_tracepos.c) share one copy without a new source file
 * in every binary's link. Include it once per program.
 *
 * C89, GCC 2.95.2.
 */

#ifndef VLHE_TRACEPOS_H
#define VLHE_TRACEPOS_H

#include <stdio.h>
#include <string.h>

/* The three rings, in `vlhe trace''s source order. */
#define TRACE_MODS 3

/* The last line of one module written. */
struct trace_mark {
    int           set;
    long          sec, usec;
    unsigned long seq;
};

/* Is (sec, usec, seq) at or before the mark? An unset mark has seen
 * nothing. A later stamp is newer; the same stamp, a higher seq. */
static int
trace_seen(const struct trace_mark *m, unsigned long seq, long sec, long usec)
{
    if (!m->set)
        return 0;
    if (sec != m->sec)
        return sec < m->sec;
    if (usec != m->usec)
        return usec < m->usec;
    return seq <= m->seq;
}

/* Raise the mark to (sec, usec, seq) if that is newer. */
static void
trace_mark_raise(struct trace_mark *m, unsigned long seq, long sec, long usec)
{
    if (m->set && trace_seen(m, seq, sec, usec))
        return;
    m->set  = 1;
    m->sec  = sec;
    m->usec = usec;
    m->seq  = seq;
}

/* FILE.pos for FILE, into `out'; 0, or -1 when it does not fit. */
static int
trace_pos_path(const char *log, char *out, int max)
{
    if (log == NULL || (int) strlen(log) + 5 > max)
        return -1;
    sprintf(out, "%s.pos", log);
    return 0;
}

/*
 * SAVE THE POSITION: one line per module that has a mark, "MOD SEQ
 * SEC.USEC", the module as its index. Written whole to FILE.pos.tmp and
 * renamed, so a reader never loads half a file. Returns 0 or -1.
 */
static int
trace_pos_write(const char *log, const struct trace_mark m[TRACE_MODS])
{
    char path[512], tmp[520];
    FILE *fp;
    int  i;

    if (trace_pos_path(log, path, (int) sizeof path) != 0)
        return -1;
    sprintf(tmp, "%s.tmp", path);
    fp = fopen(tmp, "w");
    if (fp == NULL)
        return -1;
    for (i = 0; i < TRACE_MODS; i++)
        if (m[i].set)
            fprintf(fp, "%d %lu %ld.%06ld\n", i, m[i].seq, m[i].sec,
                    m[i].usec);
    if (fclose(fp) != 0) {
        remove(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

/*
 * LOAD IT: every mark unset first, then each well-formed line sets its
 * module's. No file, or nothing readable in it, leaves them unset -
 * which drops nothing, as before this existed.
 */
static void
trace_pos_read(const char *log, struct trace_mark m[TRACE_MODS])
{
    char path[512], line[96];
    FILE *fp;
    int  i;

    for (i = 0; i < TRACE_MODS; i++)
        m[i].set = 0;
    if (trace_pos_path(log, path, (int) sizeof path) != 0)
        return;
    fp = fopen(path, "r");
    if (fp == NULL)
        return;
    while (fgets(line, sizeof line, fp) != NULL) {
        int  k;
        unsigned long seq;
        long sec, usec;

        if (sscanf(line, "%d %lu %ld.%ld", &k, &seq, &sec, &usec) == 4
            && k >= 0 && k < TRACE_MODS && usec >= 0 && usec < 1000000L)
            trace_mark_raise(&m[k], seq, sec, usec);
    }
    fclose(fp);
}

#endif /* VLHE_TRACEPOS_H */
