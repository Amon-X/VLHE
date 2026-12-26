/*
 * synthcost - what the renderer COSTS, block by block, on the machine
 * it runs on.
 *
 * The daemon renders one block, writes it, and must be back before
 * the card runs dry; one block over the deadline is an audible
 * underrun. So an average render time is the wrong number, and so is
 * a number from a different binary: design/20 section 2 found the
 * only Acer figure this project had came from tests/blocktime.c built
 * at -O3 with fast-math, while the daemon ships at -O2. blocktime is
 * kept unchanged for that record; this is the instrument for new
 * measurement.
 *
 * WHAT IT RENDERS IS WHAT THE DAEMON RENDERS. The event loop is
 * smf2wav's: blocks split at event boundaries (a note shorter than a
 * block is not lost), SysEx delivered, stacked fonts (-s FILE@BANK),
 * the voice cap (-p), the volume law (-L), effects (-E), and the
 * daemon's 256-frame block by default (-b). Built by the Makefile
 * with the Makefile's flags, so the binary measured is the binary
 * that ships, give or take this file's own timing calls.
 *
 * WHAT IT PRINTS. One line per second of audio, so a run draws cost
 * against what was sounding - the curve that says where a machine's
 * ceiling is and why:
 *
 *   sec  blocks  mean us  worst us  %budget  over  voices  filt%  stolen
 *
 * then blocktime's summary: the distribution of block times against
 * the deadline, the worst block, blocks over budget, and the totals
 * that normalise the audit's figures - voice-frames rendered and the
 * share of them the filter ran on (design/20 section 3, the bypass's
 * stake). -o writes the audio too, so a timed run can also be heard
 * and diffed against smf2wav's.
 *
 * Timing is gettimeofday around the whole block - events applied
 * plus the mix - which is what the daemon's deadline covers.
 *
 * C89. Static, needs nothing on the target.
 *
 * SHIPPED since 2026-10-08 as tools/synthcost, for `vlhe measure'
 * (design/54 G25, gui/vlhe_measure.h) - which is why it lives here
 * beside the daemon rather than in vmidi/synth/tests with blocktime.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "sf2.h"
#include "sf2gen.h"
#include "sf2mod.h"
#include "smf.h"
#include "render.h"

#define BLOCK_DEFAULT 256
#define BLOCK_MAX     4096

static short block[BLOCK_MAX * 2];

static long
now_usec(void)
{
    struct timeval tv;
    gettimeofday(&tv, (struct timezone *) NULL);
    return (long) tv.tv_sec * 1000000L + (long) tv.tv_usec;
}

static int
cmp_long(const void *a, const void *b)
{
    long x = *(const long *) a, y = *(const long *) b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

/* --- the same helpers smf2wav.c carries; copied, since they are
 *     static there and this file must not change that one ---------- */

static void
put16(FILE *fp, unsigned v)
{
    fputc((int) (v & 0xff), fp);
    fputc((int) ((v >> 8) & 0xff), fp);
}

static void
put32(FILE *fp, unsigned long v)
{
    put16(fp, (unsigned) (v & 0xffff));
    put16(fp, (unsigned) ((v >> 16) & 0xffff));
}

static void
wav_header(FILE *fp, int rate, unsigned long data)
{
    fwrite("RIFF", 1, 4, fp); put32(fp, 36 + data);
    fwrite("WAVEfmt ", 1, 8, fp); put32(fp, 16);
    put16(fp, 1); put16(fp, 2);
    put32(fp, (unsigned long) rate);
    put32(fp, (unsigned long) rate * 4);
    put16(fp, 4); put16(fp, 16);
    fwrite("data", 1, 4, fp); put32(fp, data);
}

static short *
load_pool(FILE *fp, const sf2_file *sf, long *frames_out)
{
    short *pool;
    long   frames = (long) (sf->sample_size / 2);

    pool = (short *) malloc(sizeof(short) * (size_t) frames);
    if (pool == NULL)
        return NULL;
    if (fseek(fp, sf->sample_pos, SEEK_SET) != 0) {
        free(pool);
        return NULL;
    }
    if (fread(pool, 2, (size_t) frames, fp) != (size_t) frames) {
        free(pool);
        return NULL;
    }
    *frames_out = frames;
    return pool;
}

static int
font_arg(const char *arg, char *name, size_t namelen, int *bank)
{
    const char *at = strrchr(arg, '@');
    size_t n;

    *bank = 0;
    if (at != NULL) {
        char *end;
        long  b = strtol(at + 1, &end, 10);
        if (*end != '\0' || end == at + 1 || b < 0 || b > 127)
            return -1;
        *bank = (int) b;
        n = (size_t) (at - arg);
    } else {
        n = strlen(arg);
    }
    if (n == 0 || n >= namelen)
        return -1;
    memcpy(name, arg, n);
    name[n] = '\0';
    return 0;
}

static void
usage(void)
{
    fprintf(stderr,
        "usage: synthcost [-q|-m] [-r RATE] [-b FRAMES] [-p VOICES] [-F MODE]\n"
        "                 [-L LAW] [-E on|off] [-B on|off] [-g GAIN] [-o OUT.wav]\n"
        "                 [-s FILE.sf2[@BANK]]... FILE.sf2 FILE.mid\n"
        "  -b  frames per block (default %d, the daemon's; blocktime used 1024)\n"
        "  -p  voice cap, 1..%d (default %d)\n"
        "  -s  stack a font above FILE.sf2 at BANK; later fonts searched first\n"
        "  -F  velocity-filter default: awe, 2.01, 2.04, none\n"
        "  -L  volume law: spec or linear\n"
        "  -E  reverb and chorus on (default) or off\n"
        "  -B  filter bypass on|off (default off) - design/20 section 3b\n"
        "  -g  master gain 0.001..2.0 (default 0.5)\n"
        "  -o  also write the rendered audio\n"
        "  -q  summary only, no per-second lines\n"
        "  -m  MACHINE-READABLE, for `vlhe measure': nothing on stdout but\n"
        "      one `second N MEAN%% WORST%% OVER MEANVOICES' line per second\n"
        "      of audio and a final `measure ...' line (design/54 G25)\n",
        BLOCK_DEFAULT, RENDER_MAX_VOICES, RENDER_MAX_VOICES);
}

int
main(int argc, char **argv)
{
    sf2_file      sf;
    sf2_file      xsf[RENDER_MAX_FONTS];
    const char   *xname[RENDER_MAX_FONTS];
    int           nx = 0;
    smf_file      smf;
    render_state  r;
    FILE         *sfp, *mfp, *out = NULL;
    const char   *outname = NULL;
    short        *pool;
    long          pool_frames;
    int           rate = 44100, ev = 0, i, quiet = 0, cap = 0, machine = 0;
    int           bsize = BLOCK_DEFAULT;
    unsigned      velfilter = SF2_MOD_VF_AWE, law = SF2_MOD_LAW_SPEC;
    int           effects = 1;
    int           bypass  = 0;
    long          master = 0;
    long          budget;
    unsigned long block_usec, now_usec_audio = 0, data_bytes = 0;
    long         *usec = NULL;
    long          nusec = 0, cusec = 0;
    long          total = 0, worst = 0, over = 0;
    /* per-second accumulators */
    unsigned long sec = 0;
    long          s_blocks = 0, s_total = 0, s_worst = 0, s_over = 0;
    int           s_maxv = 0;
    unsigned long s_vf0 = 0, s_ff0 = 0, s_stolen0 = 0, s_mods0 = 0;
    unsigned long s_notes0 = 0;

    while (argc > 3 && argv[1][0] == '-') {
        if (strcmp(argv[1], "-q") == 0) { quiet = 1; argv++; argc--; }
        else if (strcmp(argv[1], "-m") == 0) { quiet = 1; machine = 1; argv++; argc--; }
        else if (strcmp(argv[1], "-r") == 0 && argc > 4) {
            rate = atoi(argv[2]); argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-b") == 0 && argc > 4) {
            bsize = atoi(argv[2]); argv += 2; argc -= 2;
            if (bsize < 16 || bsize > BLOCK_MAX) {
                fprintf(stderr, "synthcost: -b must be 16..%d\n", BLOCK_MAX);
                return 2;
            }
        } else if (strcmp(argv[1], "-p") == 0 && argc > 4) {
            cap = atoi(argv[2]); argv += 2; argc -= 2;
            if (cap < 1 || cap > RENDER_MAX_VOICES) {
                fprintf(stderr, "synthcost: -p must be 1..%d\n", RENDER_MAX_VOICES);
                return 2;
            }
        } else if (strcmp(argv[1], "-F") == 0 && argc > 4) {
            int f = sf2_mod_vf_parse(argv[2]);
            if (f < 0) { fprintf(stderr, "synthcost: -F %s: awe, 2.01, 2.04 or none\n", argv[2]); return 2; }
            velfilter = (unsigned) f; argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-L") == 0 && argc > 4) {
            int f = sf2_mod_law_parse(argv[2]);
            if (f < 0) { fprintf(stderr, "synthcost: -L %s: spec or linear\n", argv[2]); return 2; }
            law = (unsigned) f; argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-E") == 0 && argc > 4) {
            if (strcmp(argv[2], "on") == 0)       effects = 1;
            else if (strcmp(argv[2], "off") == 0) effects = 0;
            else { fprintf(stderr, "synthcost: -E %s: on or off\n", argv[2]); return 2; }
            argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-B") == 0 && argc > 4) {
            if (strcmp(argv[2], "on") == 0)       bypass = 1;
            else if (strcmp(argv[2], "off") == 0) bypass = 0;
            else { fprintf(stderr, "synthcost: -B %s: on or off\n", argv[2]); return 2; }
            argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-g") == 0 && argc > 4) {
            double g = atof(argv[2]);
            if (g < 0.001 || g > 2.0) { fprintf(stderr, "synthcost: -g must be 0.001..2.0\n"); return 2; }
            master = (long) (g * 1024.0 + 0.5); argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-o") == 0 && argc > 4) {
            outname = argv[2]; argv += 2; argc -= 2;
        } else if (strcmp(argv[1], "-s") == 0 && argc > 4) {
            if (nx >= RENDER_MAX_FONTS - 1) {
                fprintf(stderr, "synthcost: at most %d -s fonts\n", RENDER_MAX_FONTS - 1);
                return 2;
            }
            xname[nx++] = argv[2]; argv += 2; argc -= 2;
        } else { usage(); return 2; }
    }
    if (argc != 3) { usage(); return 2; }

    sfp = fopen(argv[1], "rb");
    if (sfp == NULL) { perror(argv[1]); return 1; }
    if (sf2_load(&sf, sfp) < 0) {
        fprintf(stderr, "synthcost: %s: %s\n", argv[1], sf2_error());
        return 1;
    }
    pool = load_pool(sfp, &sf, &pool_frames);
    fclose(sfp);
    if (pool == NULL) { fprintf(stderr, "synthcost: cannot load the sample pool\n"); return 1; }

    mfp = fopen(argv[2], "rb");
    if (mfp == NULL) { perror(argv[2]); return 1; }
    if (smf_load(&smf, mfp) < 0) {
        fprintf(stderr, "synthcost: %s: %s\n", argv[2], smf_error());
        return 1;
    }
    fclose(mfp);

    render_init(&r, &sf, pool, pool_frames, rate);
    for (i = 0; i < nx; i++) {
        char   name[512];
        int    bank = 0;
        long   xframes;
        short *xpool;
        FILE  *xfp;

        if (font_arg(xname[i], name, sizeof name, &bank) < 0) {
            fprintf(stderr, "synthcost: -s %s: FILE[@BANK], BANK 0..127\n", xname[i]);
            return 2;
        }
        xfp = fopen(name, "rb");
        if (xfp == NULL) { perror(name); return 1; }
        if (sf2_load(&xsf[i], xfp) < 0) {
            fprintf(stderr, "synthcost: %s: %s\n", name, sf2_error());
            return 1;
        }
        xpool = load_pool(xfp, &xsf[i], &xframes);
        fclose(xfp);
        if (xpool == NULL) { fprintf(stderr, "synthcost: %s: cannot load the sample pool\n", name); return 1; }
        render_add_font(&r, &xsf[i], xpool, xframes, bank);
    }
    render_set_velfilter(&r, velfilter | law);
    render_set_effects(&r, effects);
    render_set_filter_bypass(&r, bypass);
    if (master > 0)
        render_set_master(&r, master);
    if (cap > 0)
        render_set_max_voices(&r, cap);

    if (outname != NULL) {
        out = fopen(outname, "wb");
        if (out == NULL) { perror(outname); return 1; }
        wav_header(out, rate, 0);
    }

    budget     = (long) bsize * 1000000L / (long) rate;
    block_usec = (unsigned long) budget;

    if (!machine) {
        printf("synthcost: %s, %d presets", sf.name, sf.npresets);
        for (i = 0; i < nx; i++)
            printf(" + %s", xsf[i].name);
        printf("\n  %s: %d events, %.1f s\n", argv[2], smf.nevents,
               (double) smf.length_usec / 1000000.0);
        printf("  %d frames per block at %d Hz, deadline %ld us; %d voices,"
               " volume curve %s, effects %s, filter bypass %s, master %.3f\n\n",
               bsize, rate, budget, r.max_voices, sf2_mod_law_desc(law),
               effects ? "on" : "off", bypass ? "on" : "off", r.master / 1024.0);
    }
    if (machine) {
        /* THE PIECE'S LENGTH FIRST, so a reader can show the `second'
         * lines as a fraction of it. */
        printf("length %.1f\n", (double) smf.length_usec / 1000000.0);
        fflush(stdout);
    }
    if (!quiet)
        printf("   sec blocks  mean us  worst us  %%budget over  maxv  meanv"
               "  filt%%  notes  mods  stolen\n");

    for (;;) {
        unsigned long block_end;
        long t0, t1, dt;
        int  done = 0, n;

        now_usec_audio += block_usec;
        block_end = now_usec_audio;

        t0 = now_usec();
        while (done < bsize) {
            int upto = bsize;

            if (ev < smf.nevents && smf.events[ev].usec <= block_end) {
                unsigned long into = smf.events[ev].usec > now_usec_audio - block_usec
                                   ? smf.events[ev].usec - (now_usec_audio - block_usec)
                                   : 0;
                upto = (int) ((into * (unsigned long) bsize) / block_usec);
                if (upto > bsize) upto = bsize;
                if (upto < done)  upto = done;
            }
            if (upto > done) {
                render_mix(&r, block + done * 2, upto - done);
                done = upto;
            }
            if (ev < smf.nevents && smf.events[ev].usec <= block_end) {
                if (smf.events[ev].status == 0xf0)
                    render_sysex(&r, smf.sysex + smf.events[ev].sx_off,
                                 smf.events[ev].sx_len);
                else
                    render_event(&r, smf.events[ev].status,
                                 smf.events[ev].data1, smf.events[ev].data2);
                ev++;
            } else if (done >= bsize) {
                break;
            } else {
                render_mix(&r, block + done * 2, bsize - done);
                done = bsize;
            }
        }
        t1 = now_usec();
        dt = t1 - t0;

        if (nusec >= cusec) {
            cusec = cusec ? cusec * 2 : 16384;
            usec = (long *) realloc(usec, sizeof(long) * (size_t) cusec);
            if (usec == NULL) { fprintf(stderr, "synthcost: out of memory\n"); return 1; }
        }
        usec[nusec++] = dt;
        total += dt;
        if (dt > worst) worst = dt;
        if (dt > budget) over++;

        n = render_active(&r);
        s_blocks++; s_total += dt;
        if (dt > s_worst) s_worst = dt;
        if (dt > budget)  s_over++;
        if (n > s_maxv)   s_maxv = n;

        if (out != NULL) {
            fwrite(block, sizeof(short), (size_t) bsize * 2, out);
            data_bytes += (unsigned long) bsize * 4;
        }

        if (now_usec_audio / 1000000UL != sec) {
            if (!quiet) {
                unsigned long vf = r.voice_frames - s_vf0;
                unsigned long ff = r.filtered_frames - s_ff0;

                /*
                 * MEAN VOICES, not just the peak: the font sweep of
                 * 2026-09-09 (design/20) found the load axis is how
                 * many voices a font actually sustains, which the
                 * `maxv' column cannot show - every busy second reads
                 * 64 there. Mean voices is voice-frames / frames.
                 *
                 * AND MODULATOR EVALUATIONS PER SECOND, which the
                 * renderer already counts and nothing printed: they
                 * arrive in bursts at note-on and on controller
                 * events, so a whole-file average hides exactly the
                 * spike that misses a deadline. Notes started in the
                 * second is beside it, so a burst of evaluations can
                 * be read against the notes that caused it.
                 */
                printf("  %4lu  %5ld  %7ld  %8ld  %6ld%%  %3ld   %3d  %5.1f"
                       "  %3.0f%%  %5lu %5lu  +%lu\n",
                       sec, s_blocks, s_total / (s_blocks ? s_blocks : 1),
                       s_worst, s_worst * 100L / budget, s_over, s_maxv,
                       s_blocks ? (double) vf / ((double) s_blocks * bsize) : 0.0,
                       vf ? 100.0 * (double) ff / (double) vf : 0.0,
                       r.notes_started - s_notes0,
                       r.mods_evaluated - s_mods0,
                       r.notes_stolen - s_stolen0);
                fflush(stdout);
            }
            /*
             * THE MACHINE LINE PER SECOND - what `vlhe measure' fits a
             * cost-against-voices line through (design/54 G25): the
             * mean and worst block as a percentage of the deadline,
             * blocks over it, and the mean voices sounding. Integers,
             * tenths for the voices, so a shell can read it too.
             */
            if (machine) {
                unsigned long vf = r.voice_frames - s_vf0;
                double mv = s_blocks
                            ? (double) vf / ((double) s_blocks * bsize) : 0.0;

                printf("second %lu %ld %ld %ld %ld.%ld\n", sec,
                       s_blocks ? (s_total / s_blocks) * 100L / budget : 0L,
                       s_worst * 100L / budget, s_over,
                       (long) mv, (long) (mv * 10.0) % 10L);
                fflush(stdout);
            }
            sec = now_usec_audio / 1000000UL;
            s_blocks = 0; s_total = 0; s_worst = 0; s_over = 0; s_maxv = 0;
            s_vf0 = r.voice_frames; s_ff0 = r.filtered_frames;
            s_stolen0 = r.notes_stolen; s_mods0 = r.mods_evaluated;
            s_notes0 = r.notes_started;
        }

        if (ev >= smf.nevents && render_active(&r) == 0)
            break;
        if (now_usec_audio > smf.length_usec + 3000000UL)
            break;
    }

    if (out != NULL) {
        fseek(out, 0, SEEK_SET);
        wav_header(out, rate, data_bytes);
        fclose(out);
    }

    {
        long *sorted = (long *) malloc(sizeof(long) * (size_t) nusec);
        if (sorted == NULL) { fprintf(stderr, "synthcost: out of memory\n"); return 1; }
        memcpy(sorted, usec, sizeof(long) * (size_t) nusec);
        qsort(sorted, (size_t) nusec, sizeof(long), cmp_long);

        /*
         * THE ONE LINE `vlhe measure' DECIDES FROM. Percentages of the
         * deadline as integers - the 99th percentile and the worst
         * block, the mean - and the count over it; the settings it
         * was run with, so a line can be read on its own.
         */
        if (machine) {
            /* AND IN MICROSECONDS, for the cost curve `vlhe measure' fits
             * (2026-10-08): on a fast machine the percentages round to
             * 4, 2 and 1 at 64, 32 and 16 voices, which is no line. */
            printf("measure rate=%d voices=%d fx=%s block=%d blocks=%ld"
                   " over=%ld p99=%ld worst=%ld mean=%ld meanvoices=%.1f"
                   " meanus=%ld p99us=%ld worstus=%ld budgetus=%ld\n",
                   rate, r.max_voices, effects ? "on" : "off", bsize, nusec,
                   over, sorted[nusec * 99 / 100] * 100L / budget,
                   worst * 100L / budget,
                   (long) (100.0 * (double) total / nusec / budget),
                   (double) r.voice_frames / ((double) nusec * bsize),
                   total / nusec, sorted[nusec * 99 / 100], worst, budget);
            free(sorted);
            free(usec);
            return over > 0 ? 3 : 0;
        }

        printf("\n  blocks rendered   %ld  (%.1f s of audio)\n",
               nusec, (double) nusec * bsize / rate);
        printf("  mean              %ld us  (%.1f%% of budget)\n",
               total / nusec, 100.0 * (double) total / nusec / budget);
        printf("  median            %ld us  (%.1f%%)\n",
               sorted[nusec / 2], 100.0 * sorted[nusec / 2] / budget);
        printf("  90th percentile   %ld us  (%.1f%%)\n",
               sorted[nusec * 9 / 10], 100.0 * sorted[nusec * 9 / 10] / budget);
        printf("  99th percentile   %ld us  (%.1f%%)\n",
               sorted[nusec * 99 / 100], 100.0 * sorted[nusec * 99 / 100] / budget);
        printf("  WORST             %ld us  (%.1f%%)\n", worst, 100.0 * worst / budget);
        printf("  blocks over budget: %ld of %ld\n", over, nusec);
        printf("  notes %lu, stolen %lu, unmapped %lu, clipped %lu, filter bypassed %lu\n",
               r.notes_started, r.notes_stolen, r.notes_unmapped, r.clipped,
               r.voices_bypassed);
        /* doubles: frames x 100 overflows 32 bits on a long piece */
        printf("  modulator evaluations %lu (%.1f per note)\n",
               r.mods_evaluated,
               r.notes_started ? (double) r.mods_evaluated / r.notes_started : 0.0);
        printf("  voice-frames %lu, filtered %lu (%.0f%%), mean voices %.1f\n",
               r.voice_frames, r.filtered_frames,
               r.voice_frames ? 100.0 * (double) r.filtered_frames
                                      / (double) r.voice_frames : 0.0,
               (double) r.voice_frames / ((double) nusec * bsize));
        free(sorted);
    }
    free(usec);
    return over > 0 ? 3 : 0;
}
