/*
 * A QR code for one short string.
 *
 * Byte mode, error correction level L, versions 1 to 10 - which is 271
 * characters, where the longest thing this is asked to carry is a URL with an
 * IPv4 address in it. Level L because the code is drawn onto a monitor rather
 * than printed on something that gets scuffed: nothing is going to damage it
 * between the framebuffer and the camera, and the lowest level gives the
 * fewest modules, which is what makes it readable from across a room.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef QR_H
#define QR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Version 10 is 17 + 4 * 10 modules on a side. */
#define QR_MAX_SIZE 57

/**
 * Encode @text.
 *
 * @modules receives one byte per module, row-major, 1 for dark: it must hold
 * QR_MAX_SIZE * QR_MAX_SIZE bytes however small the code turns out. The quiet
 * zone is not included - whoever draws this owes the code four modules of
 * light on every side, or no reader will find it.
 *
 * Returns the number of modules on a side, or 0 when @text is empty or too
 * long for version 10.
 */
unsigned qr_encode(const char *text, uint8_t *modules);

#ifdef __cplusplus
}
#endif

#endif /* QR_H */
