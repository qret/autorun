#ifndef NX_PAD_ASK_H
#define NX_PAD_ASK_H

/* In nx_xinput_state_params.index: the program asked whether the pad is
 * there (capabilities, battery), not for its state; counted apart in the
 * runtime's log line. Old modules never set it and the runtime masks it off,
 * so it changes nothing for them.
 *
 * Not in nx_pad.h on purpose: nx_pad.h is part of the interface fingerprint
 * (runtime-interfaces.json) the DLL repository's xinput files were built
 * against. A change there makes the runtime ask for other files, and the
 * card's updater no longer fetches xinput at all (no pad on cards
 * without an older copy). */
#define NX_XINPUT_ASK_ONLY 0x80000000u

#endif
