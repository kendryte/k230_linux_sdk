/*
 * The handful of plain structs the vendored model code passes around.
 *
 * These come from the SDK's face_detect demo, where they live in utils.h
 * alongside a few hundred lines of OpenCV helpers. Only the image paths and
 * the drawing need OpenCV; the video path - scale engine to AI2D to KPU and
 * back out as numbers - touches none of it. Splitting the structs out is what
 * lets this demo use the model without linking OpenCV at all.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AI_TYPES_H
#define AI_TYPES_H

#include <cstddef>

/* A box, as the model's own post-processing produces it: top left corner and
 * a size, in pixels of whatever frame was passed to post_process(). */
typedef struct Bbox {
	float x;
	float y;
	float w;
	float h;
} Bbox;

typedef struct FrameSize {
	size_t width;
	size_t height;
} FrameSize;

typedef struct FrameCHWSize {
	size_t channel;
	size_t height;
	size_t width;
} FrameCHWSize;

#endif /* AI_TYPES_H */
