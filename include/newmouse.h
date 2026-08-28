/*
 * newmouse.h - the NewMouse standard rawkey codes.
 *
 * NewMouse is the de-facto AmigaOS convention for reporting wheel movement and
 * extra mouse buttons: the mouse driver injects IECLASS_RAWKEY events carrying
 * these codes, so an application already listening for rawkeys gets wheel
 * support without talking to the driver.
 *
 * Not shipped with the NDK. amilayer.c needs only the code constants, so this
 * is a minimal stand-in supplying exactly those. The five codes are contiguous
 * and amilayer.c relies on that (it indexes a 5-entry table by
 * code - NM_WHEEL_UP over the range NM_WHEEL_UP..NM_BUTTON_FOURTH).
 */

#ifndef NEWMOUSE_H
#define NEWMOUSE_H

#define NM_WHEEL_UP      0x7A
#define NM_WHEEL_DOWN    0x7B
#define NM_WHEEL_LEFT    0x7C
#define NM_WHEEL_RIGHT   0x7D
#define NM_BUTTON_FOURTH 0x7E

/* AROS spells them with a RAWKEY_ prefix; accept both. */
#define RAWKEY_NM_WHEEL_UP      NM_WHEEL_UP
#define RAWKEY_NM_WHEEL_DOWN    NM_WHEEL_DOWN
#define RAWKEY_NM_WHEEL_LEFT    NM_WHEEL_LEFT
#define RAWKEY_NM_WHEEL_RIGHT   NM_WHEEL_RIGHT
#define RAWKEY_NM_BUTTON_FOURTH NM_BUTTON_FOURTH

#endif /* NEWMOUSE_H */
