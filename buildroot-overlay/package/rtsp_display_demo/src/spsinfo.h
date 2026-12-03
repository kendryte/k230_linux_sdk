/*
 * The picture size, read out of the bitstream itself.
 *
 * The decoder can shrink a picture on its way out, and that is the only
 * scaler in the chip - but the ratio has to be set before the firmware is
 * loaded, and the stream's own size is normally only known after that. The
 * obvious way out is to decode once just to find out, throw the decoder away
 * and build a second one at the right ratio. That works, and it costs a whole
 * group of pictures per channel: with four channels the screen stays black
 * for the better part of twenty seconds.
 *
 * The size is in the sequence parameter set, which arrives in front of the
 * very first keyframe. Reading it there removes the round trip entirely.
 *
 * This is an optimisation, not a source of truth: whatever the decoder
 * reports once it is running wins, and a stream this cannot parse simply
 * falls back to the slow path.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef SPSINFO_H
#define SPSINFO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Look through an Annex B access unit for a sequence parameter set and read
 * the picture size out of it.
 *
 * @h265  false for H.264, true for H.265
 *
 * Returns 0 and fills @width / @height, or -1 when there is no parameter set
 * in @data or it is not one this understands.
 */
int spsinfo_parse(const uint8_t *data, size_t size, int h265, unsigned *width,
		  unsigned *height);

#ifdef __cplusplus
}
#endif

#endif /* SPSINFO_H */
