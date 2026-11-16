#ifndef WINE_NX_DIALOG_ANSWER_H
#define WINE_NX_DIALOG_ANSWER_H

/* A dialog box shown while an OpenGL or Vulkan surface has the Switch's
 * screen is not seen: the screen is the game's swapchain's, and the windows
 * drawn with GDI stay behind it ([DIALOG] ... not on the screen). Taking the
 * screen from the swapchain for it would lose the game its surface, so a box
 * that only says something -- one push button, text, icons, frames -- is
 * answered with that button, as the player could do nothing else with it; it
 * is logged with what it said. The Forest stood on a black screen behind one
 * of its Steam emulator's ("Missing interface", one OK); Dishonored behind its
 * error box. A box that asks for a choice or for input is left to wait. */

#include <string.h>

#define DIALOG_CHILD_STATIC 0
#define DIALOG_CHILD_BUTTON 1
#define DIALOG_CHILD_OTHER  2  /* an edit, list, combo box, or any control of the program's own */

#define DIALOG_WS_VISIBLE   0x10000000u
#define DIALOG_BS_TYPEMASK  0x0000000fu

/* Which of a dialog's children is its only push button (BS_PUSHBUTTON or
 * BS_DEFPUSHBUTTON, as MessageBox makes OK), or -1 when it is not a box that
 * only says something: another push button, a check box or radio button, or
 * a control of another kind beside it. Hidden children are left out. */
static inline int dialog_lone_button( const int *kinds, const unsigned int *styles, int count )
{
    int i, lone = -1;

    for (i = 0; i < count; i++)
    {
        unsigned int type = styles[i] & DIALOG_BS_TYPEMASK;

        if (!(styles[i] & DIALOG_WS_VISIBLE) || kinds[i] == DIALOG_CHILD_STATIC) continue;
        if (kinds[i] != DIALOG_CHILD_BUTTON) return -1;
        if (type == 7) continue;  /* BS_GROUPBOX, a frame */
        if (type > 1 || lone >= 0) return -1;
        lone = i;
    }
    return lone;
}

/* A C runtime's error box ("Microsoft Visual C++ Runtime Library", or Wine's
 * msvcrt's "Wine C++ Runtime Library": "Runtime error! ... R6025 - pure
 * virtual function call") asks OK to end the program or Cancel to start a
 * debugger, and the program cannot go on either way: unseen, it held DmC on
 * its last frame as if the game had hung. Such a box is answered with its
 * visible push button of id IDOK (1), so the game ends and says why in the
 * log; -1 for any other box. */
#define DIALOG_IDOK 1

static inline int dialog_crt_error_ok( const char *title, const int *kinds, const unsigned int *styles,
                                       const int *ids, int count )
{
    static const char crt[] = "C++ Runtime Library";
    size_t length = sizeof(crt) - 1, title_length;
    int i;

    if (!title) return -1;
    title_length = strlen( title );
    if (title_length < length || strcmp( title + title_length - length, crt )) return -1;
    for (i = 0; i < count; i++)
        if (kinds[i] == DIALOG_CHILD_BUTTON && (styles[i] & DIALOG_WS_VISIBLE) &&
            (styles[i] & DIALOG_BS_TYPEMASK) <= 1 && ids[i] == DIALOG_IDOK)
            return i;
    return -1;
}

#endif
