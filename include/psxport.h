/*
 * psxport.h - stand-in for the header shipped with psxport.device, the Amiga
 * driver for PlayStation controllers attached to the gameport.
 *
 * ApolloCrossDev does not ship it, and amilayer.c includes it unconditionally,
 * so this supplies the symbols the build needs.
 *
 * WHAT IS EXACT
 *   The button bit positions below are not guessed - they are derived from the
 *   shifts in amilayer.c's joystick code (engine/src/amilayer.c:1601-1616),
 *   which maps each PSX button onto a fixed target bit. Solving those shifts
 *   gives the standard PlayStation 16-bit button word with the second data
 *   byte in the low half, which is exactly what a PSX pad reports.
 *
 * WHAT IS A PLACEHOLDER
 *   How psxport.device packs class and analog axes into struct InputEvent, and
 *   the numeric class IDs. Those are not derivable from the calling code.
 *
 * CONSEQUENCE
 *   PSX gamepad support in a binary built against this header is untested and
 *   should be assumed non-functional. Everything else is unaffected: the code
 *   behind these macros only runs once OpenDevice("psxport.device") succeeds,
 *   and a machine without that driver never gets there. Keyboard, mouse,
 *   CD32 pad (via lowlevel.library) and rendering do not touch this file.
 *
 *   Replace with the real header before relying on PSX pad input.
 */

#ifndef PSXPORT_H
#define PSXPORT_H

#include <exec/types.h>
#include <devices/inputevent.h>

/* --- Button mask - exact, see above ------------------------------------- */
/* Low byte: the PSX controller's second data byte. */
#define PSX_L2          (1 << 0)
#define PSX_R2          (1 << 1)
#define PSX_L1          (1 << 2)
#define PSX_R1          (1 << 3)
#define PSX_TRIANGLE    (1 << 4)
#define PSX_CIRCLE      (1 << 5)
#define PSX_CROSS       (1 << 6)
#define PSX_SQUARE      (1 << 7)
/* High byte: the PSX controller's first data byte. */
#define PSX_SELECT      (1 << 8)
#define PSX_L3          (1 << 9)
#define PSX_R3          (1 << 10)
#define PSX_START       (1 << 11)
#define PSX_UP          (1 << 12)
#define PSX_RIGHT       (1 << 13)
#define PSX_DOWN        (1 << 14)
#define PSX_LEFT        (1 << 15)

/* --- Controller class - placeholder ------------------------------------- */
/* The high nibble of the PlayStation device ID identifies the pad type. */
#define PSX_CLASS_MOUSE         0x1
#define PSX_CLASS_ANALOG_MODE2  0x3
#define PSX_CLASS_JOYPAD        0x4
#define PSX_CLASS_ANALOG2       0x5
#define PSX_CLASS_WHEEL         0x6
#define PSX_CLASS_ANALOG        0x7

/* --- InputEvent accessors - placeholder packing -------------------------- */
#define PSX_CLASS(ie)   ((UWORD)(ie).ie_SubClass)
#define PSX_BUTTONS(ie) ((UWORD)(ie).ie_Code)
#define PSX_LEFTX(ie)   ((UBYTE)(((UWORD)(ie).ie_X) >> 8))
#define PSX_LEFTY(ie)   ((UBYTE)(((UWORD)(ie).ie_X) & 0xFF))
#define PSX_RIGHTX(ie)  ((UBYTE)(((UWORD)(ie).ie_Y) >> 8))
#define PSX_RIGHTY(ie)  ((UBYTE)(((UWORD)(ie).ie_Y) & 0xFF))

#endif /* PSXPORT_H */
