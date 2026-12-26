/*
 * vlhe_restart.c - stop and start ONE component, without disturbing
 * the others.
 *
 * Copyright (c) 2026 Thomas Tranter
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Part of VLHE. See LICENSE for the full license text.
 *
 * WHY ITS OWN FILE, AND NOT vlhe_backend.c OR vlhe_cli.c.
 *
 * NOT THE BACKEND, because every host test links that file and this
 * code needs `vlhe_apply.c' - which runs insmod and starts daemons.
 * Dragging that into test binaries that today cannot do either is
 * the wrong direction on a workstation where CLAUDE.md forbids
 * running any load path at all. The Makefile comment at
 * VLHE_CLI_SRCS says the same thing from the other side:
 * "vlhe_apply.c IS CLI-ONLY, not in BACKEND_SRCS".
 *
 * NOT vlhe_cli.c, because the FAKE GUI links that (for
 * `vlhe_cli_is_subcommand', so vlhe.gtk can act as the CLI) and the
 * fake backend has its own scripted `vlhe_restart' that must win.
 * Two definitions in one link is what putting it there produced.
 *
 * SO: linked by vlhe.gtk.295, vlhe.gtk.su.295 and vlhe.295, and
 * NOT by vlhe.gtk.fake.295 or any host test.
 *
 * C89, GCC 2.95.2.
 */

#include <stdio.h>
#include <string.h>

#include "vlhe_backend.h"
#include "vlhe_apply.h"
#include "vlhe_status.h"    /* vlhe_status_module_loaded - Reload's in-use */

/*
 * WHICH SCOPE STARTS THIS DAEMON, and -1 for a name we do not run.
 *
 * ONE TABLE, USED BY BOTH FUNCTIONS BELOW, so "what restarts vmidid"
 * and "what pages does vmidid care about" cannot drift apart.
 */
static int
daemon_scope(const char *name)
{
    if (name == NULL)
        return -1;
    if (strcmp(name, "vmidid") == 0)
        return VLHE_ENABLE_MIDI;
    if (strcmp(name, "vdiscd") == 0)
        return VLHE_ENABLE_CD;
    if (strcmp(name, "vsoundd") == 0)
        return VLHE_ENABLE_SOUND;
    return -1;
}

int
vlhe_restart_wants_page(const char *name, const char *page)
{
    int scope = daemon_scope(name);

    if (scope < 0 || page == NULL)
        return 0;

    /*
     * SOUND SETTINGS FEEDS ALL THREE - `out_token()' in vlhe_apply.c
     * picks `@VSOUND@' or `@VSOUND:@CARD@@' from whether the Sound
     * module is in the plan, and that is the `-o' every daemon is
     * started with. A pending change there alters how the synth is
     * started even though the user was on a different page.
     */
    if (strcmp(page, "Sound Settings") == 0)
        return 1;

    if (scope == VLHE_ENABLE_MIDI)
        return strcmp(page, "Midi Settings") == 0;
    if (scope == VLHE_ENABLE_CD)
        return strcmp(page, "CD Settings") == 0;

    /* vsoundd: Sound Settings only, and that is handled above. */
    return 0;
}

/*
 * RELOAD ONE COMPONENT - ITS DAEMON AND ITS MODULE (design/54 G26,
 * section 9c item 2, 2026-10-17). This was vlhe_restart()'s body until
 * that date, unchanged below: the scoped unload - daemon, rmmod, nodes
 * - then the forced scoped load. It is the recovery for a module in a
 * bad state, under its own name; Restart (below) is the daemon alone,
 * as design/09 asked. The comments that follow are the original's, and
 * "this button" in them is now Reload.
 */
static int
reload_scope(int scope, const char *module, int *in_use)
{
    struct vlhe_plan p;
    int rc;

    /*
     * THE GUI DOES THIS ITSELF, AND THAT REVERSES WHAT THIS COMMENT
     * USED TO SAY - 2026-09-27.
     *
     * It read: "THE INIT SCRIPT IS THE MECHANISM ... a GUI that
     * killed and respawned would be a second path to the same thing",
     * and returned -1 because the script was unwritten. The script
     * exists now, and it still cannot serve this button for two
     * reasons:
     *
     *   1. ITS `restart' IS THE WHOLE STACK - `$0 stop; sleep 1;
     *      $0 start'. That tears down vdiscd and drops the disc the
     *      user has loaded, which is the exact thing they asked to
     *      avoid: *"I can start vmidid if I forgot to pick a sound
     *      font without pulling everything down"*.
     *   2. PORTABLE MODE HAS NO INIT SCRIPT AT ALL. A tarball on a
     *      CF card has no /etc/init.d/vlhe, and the user's
     *      requirement is that this works there too.
     *
     * So the two are not competing paths to one thing: the script is
     * the mechanism AT BOOT, this is the mechanism for ONE daemon at
     * runtime, and neither can do the other's job.
     *
     * AND IT IS NOT A SECOND COPY OF THE LOGIC. The plan is built by
     * vlhe_plan_build_forced() - the same function the per-row Load
     * buttons use - so which binary, which flags and which order all
     * still come from vlhe_apply.c reading the config. Only the stop
     * is ours.
     */
    if (scope < 0)
        return -1;

    /*
     * DOWN FIRST, THEN UP - TWO PLANS, AND A LOAD PLAN ALONE WOULD
     * NOT HAVE DONE IT.
     *
     * Checked rather than assumed, 2026-09-27: an already-running
     * daemon is `optional' to the runner and is SKIPPED with
     * "already there" (vlhe_apply.c:5052), on the correct reasoning
     * that the machine is closer to the wanted state. So building
     * only the load plan would have reported success and restarted
     * nothing - the shape of failure this evening has produced
     * twice already.
     */
    /*
     * AND IT TAKES THE SCOPE'S MODULE WITH IT. A MIDI-scoped unload
     * is "stop vmidid" AND "rmmod vmidi" (vlhe_apply.c:1393), which
     * the forced load below puts back. That is heavier than the
     * words "restart the daemon" suggest, and it is deliberate:
     * it is exactly the sequence the per-row Load button runs, so
     * there is one code path rather than a lighter special case
     * here that could diverge from it.
     *
     * WHAT IT DOES NOT TOUCH IS THE POINT. The scope is one
     * component, so restarting the synth leaves vdisc loaded and
     * the user's disc attached - the whole reason for the button.
     */
    /*
     * `<= 0', NOT `!= 0' - THE BUILDERS RETURN A STEP COUNT.
     *
     * This read `!= 0' until 2026-09-27 and therefore failed on
     * EVERY press: vlhe_plan_build_*() returns out->n, the number of
     * steps, so any real plan "failed" and the button reported
     * "Could not restart vmidid" without running anything. -1 is the
     * refusal (a scope naming nothing) and 0 means an empty plan,
     * which is equally nothing to do.
     *
     * vlhe_plan_run() IS the other way round - 0 is success and a
     * non-zero is the 1-based step that stopped it - which is why
     * the two are tested differently two lines apart.
     */
    if (vlhe_plan_build_scoped(&p, 1, scope) <= 0)
        return -1;

    /*
     * THE TEARDOWN'S RESULT IS NOT CHECKED, DELIBERATELY.
     *
     * "Nothing is required on the unload side" (vlhe_apply.h) - a
     * daemon that is already stopped and a module that is already
     * gone are both the wanted state, and the whole POINT of this
     * button is the case where the daemon is NOT running: the user
     * forgot a soundfont, vmidid refused to start, and they want it
     * started now. Failing here because there was nothing to stop
     * would refuse exactly the press the button exists for - which
     * is what the Status page showed on 2026-09-27, `vmidid not
     * running' beside a Restart that would not.
     *
     * A teardown that genuinely fails shows up as the LOAD failing
     * below, which is the result the user cares about.
     */
    (void) vlhe_plan_run(&p, NULL);

    /*
     * A REFUSED rmmod - SOMETHING HAS THE MODULE OPEN (the Tyan,
     * 2026-10-17: a player on /dev/vmidi). The unload half has stopped
     * the daemon all the same, so the load half still runs - the
     * module is resident and skipped, the daemon comes back - and the
     * caller says the module was in use rather than "reloaded".
     */
    if (in_use != NULL)
        *in_use = module != NULL && vlhe_status_module_loaded(module) == 1;

    /*
     * FORCED, like the Load buttons: pressing a button that names a
     * daemon IS the request to start it, so a clear Include-in-load
     * box must not refuse it. It does not write the setting.
     */
    /* `1', NOT `scope', for the FORCED flag - it is a boolean, and
     * passing a bitmask happened to work only because every scope
     * constant is non-zero. */
    if (vlhe_plan_build_forced(&p, 0, scope, 1) <= 0)
        return -1;

    rc = vlhe_plan_run(&p, NULL);

    /* THE CAPTURE COMES BACK - the unload half stopped the ring reader
     * before its rmmod, and a Restart with tracing on used to end the
     * whole capture here (2026-10-08). Appends to the run it was in. */
    if (rc == 0)
        (void) vlhe_capture_resume(NULL);
    return rc == 0 ? 0 : -1;
}

/*
 * RESTART ONE DAEMON - THE DAEMON ONLY (design/54 G26, section 9c item
 * 1, 2026-10-17). design/09:599, the user's point of 2026-09-01: "So
 * there has to be a way to restart it without `rmmod`"; design/32:1219,
 * "MODULES ARE NOT RESTARTED FROM HERE". Until this date Restart ran
 * the component's whole scoped unload, rmmod included - so it failed
 * on a module a player held (the Tyan, 2026-10-17), stopped the trace
 * reader and wrote the run twice, cut every program's sound on vsound,
 * and once broke /dev/dsp (design/36 row 100). That body is now
 * reload_scope(), behind Reload.
 *
 * THE SAME PLANS, REDUCED TO THEIR DAEMON STEPS: the scoped unload's
 * "(stop vmidid)" and the forced load's start line, which still comes
 * from vlhe_apply.c reading the config - so which binary, which flags
 * and which order are the Load buttons' own. No rmmod, so the runner
 * never stops the ring reader (it does that before the first rmmod)
 * and the capture runs on untouched. The module, its nodes and every
 * program's channel stay as they are.
 */
static int
keep_daemon_steps(struct vlhe_plan *p)
{
    int i, w = 0;

    for (i = 0; i < p->n; i++)
        if (p->step[i].kind == VLHE_STEP_DAEMON) {
            if (w != i)
                p->step[w] = p->step[i];
            w++;
        }
    p->n = w;
    return w;
}

int
vlhe_restart(const char *name)
{
    struct vlhe_plan p;
    int scope = daemon_scope(name);

    if (scope < 0)
        return -1;

    /* DOWN - a daemon already stopped is the wanted state, so this
     * half's result is not checked (see reload_scope()'s note). */
    if (vlhe_plan_build_scoped(&p, 1, scope) > 0 && keep_daemon_steps(&p) > 0)
        (void) vlhe_plan_run(&p, NULL);

    /* AND UP, FORCED as the Load buttons are: pressing a button that
     * names a daemon is the request to start it. */
    if (vlhe_plan_build_forced(&p, 0, scope, 1) <= 0 || keep_daemon_steps(&p) <= 0)
        return -1;
    return vlhe_plan_run(&p, NULL) == 0 ? 0 : -1;
}

/* WHICH SCOPE A MODULE BELONGS TO - for Reload, which names modules. */
static int
module_scope(const char *module)
{
    if (module == NULL)
        return -1;
    if (strcmp(module, "vsound") == 0)
        return VLHE_ENABLE_SOUND;
    if (strcmp(module, "vmidi") == 0)
        return VLHE_ENABLE_MIDI;
    if (strcmp(module, "vdisc") == 0)
        return VLHE_ENABLE_CD;
    return -1;
}

int
vlhe_reload(const char *module)
{
    int scope = module_scope(module);
    int in_use = 0;

    if (scope < 0)
        return -1;
    if (reload_scope(scope, module, &in_use) != 0)
        return -1;
    return in_use ? 1 : 0;
}

int
vlhe_restart_synth(void)
{
    /*
     * THE SAME THING BY A SHORTER NAME - 2026-09-27; the daemon alone
     * since 2026-10-17, as vlhe_restart() is. design/09 asks for it
     * specifically, because a wedged vmidi keeps the MIDI slot and
     * unloading the module takes the whole audio path with it.
     */
    return vlhe_restart("vmidid");
}
