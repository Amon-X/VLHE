/*
 * vmidid_args.c - the argument list a font switch re-executes with.
 * vmidid_args.h says why.
 *
 * Copyright (c) 2026 Thomas Tranter
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Part of VLHE. See LICENSE for the full license text.
 *
 * C89, GCC 2.95.2.
 */

#include <stdio.h>
#include <string.h>

#include "vmidid_args.h"

/* The options the control channel can change - each takes one value,
 * dropped with it and appended live. */
static const char *const replaced[] = {
    "-s", "-p", "-A", "-a", "-g", "-L", "-F", "-E", "-M", "-B", "-r", NULL
};

static int
is_replaced(const char *a)
{
    int k;

    for (k = 0; replaced[k] != NULL; k++)
        if (strcmp(a, replaced[k]) == 0)
            return 1;
    return 0;
}

/* Append `s' to out, or fail. */
static int
put(char **out, int *n, int max, const char *s)
{
    if (*n >= max - 1)
        return -1;
    out[(*n)++] = (char *) s;
    return 0;
}

/* Copy `s' into buf at *used and append it, or fail. */
static int
put_text(char **out, int *n, int max, char *buf, int buflen, int *used,
         const char *s)
{
    int len = (int) strlen(s) + 1;

    if (*used + len > buflen)
        return -1;
    memcpy(buf + *used, s, (size_t) len);
    if (put(out, n, max, buf + *used) < 0)
        return -1;
    *used += len;
    return 0;
}

int
vmidid_switch_argv(char *const *in, int inc, const struct vmidid_live *lv,
                   char **out, int max, char *buf, int buflen)
{
    char tmp[96];
    int  i, n = 0, used = 0;

    if (in == NULL || lv == NULL || out == NULL || buf == NULL || max < 2)
        return -1;

    /* THE ORIGINAL, less every replaced option and its value. An option
     * at the very end with no value is kept: the parser ignored it at
     * start (it wants i + 1 < argc), so it means nothing either way. */
    for (i = 0; i < inc && in[i] != NULL; i++) {
        if (i > 0 && is_replaced(in[i]) && i + 1 < inc) {
            i++;
            continue;
        }
        if (put(out, &n, max, in[i]) < 0)
            return -1;
    }

    /* THE LIVE VALUES. */
    sprintf(tmp, "%d", lv->voices);
    if (put(out, &n, max, "-p") < 0
        || put_text(out, &n, max, buf, buflen, &used, tmp) < 0)
        return -1;
    if (put(out, &n, max, "-A") < 0
        || put(out, &n, max, lv->auto_on ? "on" : "off") < 0)
        return -1;
    sprintf(tmp, "drain=%d,emergency=%d,healthy=%d,settle=%d,floor=%d,tails=%d",
            lv->av[0], lv->av[1], lv->av[2], lv->av[3], lv->av[4], lv->av[5]);
    if (put(out, &n, max, "-a") < 0
        || put_text(out, &n, max, buf, buflen, &used, tmp) < 0)
        return -1;
    /* SIX DECIMALS OF master / 1024, so the parser's (g * 1024 + 0.5)
     * gives back exactly this master - KEPT INSIDE WHAT -g ACCEPTS,
     * 0.001..2.0, i.e. 2..2048: `set gain' checks no range, and a live
     * 0 or 1 re-executed as "-g 0.000000" would be refused at start-up
     * and leave no synth at all. */
    {
        long m = lv->master;

        if (m < 2)
            m = 2;
        if (m > 2048)
            m = 2048;
        sprintf(tmp, "%.6f", (double) m / 1024.0);
    }
    if (put(out, &n, max, "-g") < 0
        || put_text(out, &n, max, buf, buflen, &used, tmp) < 0)
        return -1;
    if (lv->law != NULL
        && (put(out, &n, max, "-L") < 0 || put(out, &n, max, lv->law) < 0))
        return -1;
    if (lv->velfilter != NULL
        && (put(out, &n, max, "-F") < 0 || put(out, &n, max, lv->velfilter) < 0))
        return -1;
    if (lv->effects != NULL
        && (put(out, &n, max, "-E") < 0 || put(out, &n, max, lv->effects) < 0))
        return -1;
    if (put(out, &n, max, "-B") < 0
        || put(out, &n, max, lv->bypass ? "on" : "off") < 0)
        return -1;
    if (put(out, &n, max, "-M") < 0
        || put(out, &n, max, lv->menv_fast ? "fast" : "reference") < 0)
        return -1;
    if (lv->rate > 0) {
        sprintf(tmp, "%d", lv->rate);
        if (put(out, &n, max, "-r") < 0
            || put_text(out, &n, max, buf, buflen, &used, tmp) < 0)
            return -1;
    }

    /* AND THE FONTS LAST, the General MIDI one first - the parser takes
     * the first -s as the base at bank 0. */
    if (lv->font0 != NULL && lv->font0[0] != '\0'
        && (put(out, &n, max, "-s") < 0 || put(out, &n, max, lv->font0) < 0))
        return -1;
    if (lv->font1 != NULL && lv->font1[0] != '\0' && strcmp(lv->font1, "-") != 0
        && (put(out, &n, max, "-s") < 0 || put(out, &n, max, lv->font1) < 0))
        return -1;

    out[n] = NULL;
    return n;
}
