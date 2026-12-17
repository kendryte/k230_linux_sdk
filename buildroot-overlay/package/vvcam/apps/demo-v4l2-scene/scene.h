#pragma once

struct v4l2_drm_context;

/* 0 when the file has at least one scene. */
int demo_scene_load(const char *path);

int demo_scene_after_setup(struct v4l2_drm_context *ctx, unsigned nctx, void *user);
int demo_scene_on_key(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user);
