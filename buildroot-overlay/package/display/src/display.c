#include "display.h"
#include <assert.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <xf86drmMode.h>
#include <xf86drm.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <string.h>
#include <stdbool.h>
#include <sys/mman.h>

#define pr(fmt,...) fprintf(stderr,"[display] "fmt"\n", ##__VA_ARGS__)
#define CKE(x,go) do{int e=(x);if(e){pr("[display] "#x" error %d(%s) at line %d",e,strerror(-e),__LINE__);goto go;}}while(0)

static void page_flip_handler(int fd, unsigned int sequence, unsigned int tv_sec,
                  unsigned int tv_usec, void *user_data) {
    // do nothing
}

void display_exit(struct display* display) {
    struct display_plane* p = display->planes;
    while (p != NULL) {
        display_free_plane(p);
        p = display->planes;
    }
    close(display->fd);
    free(display);
}

struct display* display_init(unsigned device) {
    struct display* display;
    int flags;
    uint64_t has_dumb;
    char filename[64];
    unsigned i;
    drmModeRes *res;
    drmModeConnector *conn = NULL;
    drmModeEncoder *enc = NULL;

    display = malloc(sizeof(*display));
    memset(display, 0 ,sizeof(*display));
    display->planes = NULL;
    display->commitFlags = 0;
    display->req = NULL;
    display->drm_rotation = rotation_0;

    snprintf(filename, sizeof(filename), "/dev/dri/card%u", device);
    display->fd = open(filename, O_RDWR | O_CLOEXEC);
    if (display->fd < 0) {
        perror("open /dev/dri/card error");
        free(display);
        return NULL;
    }
    if ((flags = fcntl(display->fd, F_GETFD)) < 0 || fcntl(display->fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        perror("fcntl FD_CLOEXEC error");
        goto close;
    }
    CKE(drmGetCap(display->fd, DRM_CAP_DUMB_BUFFER, &has_dumb), close);
    CKE(has_dumb == 0, close);
    CKE(drmSetClientCap(display->fd, DRM_CLIENT_CAP_ATOMIC, 1), close);

    // find connector
    CKE((res = drmModeGetResources(display->fd)) == NULL, close);
    CKE(res->count_crtcs <= 0, free_res);
    for (i = 0; i < res->count_connectors; i++) {
        conn = drmModeGetConnector(display->fd, res->connectors[i]);
        if (!conn) {
            continue;
        }

        if (conn->connection == DRM_MODE_CONNECTED) {
            // pr("connector %d: connected", conn->connector_id);
        } else if (conn->connection == DRM_MODE_DISCONNECTED) {
            // pr("connector %d: disconnected", conn->connector_id);
        } else if (conn->connection == DRM_MODE_UNKNOWNCONNECTION) {
            // pr("connector %d: unknownconnection", conn->connector_id);
        } else {
            // pr("connector %d: unknown", conn->connector_id);
        }

        if (conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0) {
            display->conn = conn;
            break;
        }

        drmModeFreeConnector(conn);
        conn = NULL;
    }
    CKE(conn == NULL, free_res);
    display->conn_id = conn->connector_id;
    display->mmWidth = conn->mmWidth;
    display->mmHeight = conn->mmHeight;

    for (i = 0; i < conn->count_modes; i++) {
        int long_side = conn->modes[i].hdisplay > conn->modes[i].vdisplay ?
                 conn->modes[i].hdisplay : conn->modes[i].vdisplay;
        int short_side = conn->modes[i].hdisplay > conn->modes[i].vdisplay ?
                 conn->modes[i].vdisplay : conn->modes[i].hdisplay;
        if (long_side <= 1920 && short_side <= 1280 && conn->modes[i].vrefresh <= 65)
            break;
    }
    if (i == conn->count_modes) {
        pr("1080P not support");
        goto free_con;
    }
    memcpy(&display->mode, &conn->modes[i], sizeof(display->mode));

    CKE(drmModeCreatePropertyBlob(display->fd, &display->mode, sizeof(display->mode), &display->blob_id), free_con);

    // find encoder
    for (i = 0 ; i < res->count_encoders; i++) {
        enc = drmModeGetEncoder(display->fd, res->encoders[i]);
        if (!enc)
            continue;

        // pr("enc %u enc_id %d conn enc_id %d", i, enc->encoder_id, conn->encoder_id);

        if (enc->encoder_id == conn->encoder_id)
            break;

        drmModeFreeEncoder(enc);
        enc = NULL;
    }
    if (enc) {
        display->enc_id = enc->encoder_id;
        display->crtc_id = enc->crtc_id;
        drmModeFreeEncoder(enc);
    } else {
        /* Encoder hasn't been associated yet, look it up */
        for (i = 0; i < conn->count_encoders; i++) {
            int crtc, crtc_id = -1;

            enc = drmModeGetEncoder(display->fd, conn->encoders[i]);
            if (!enc)
                continue;

            for (crtc = 0 ; crtc < res->count_crtcs; crtc++) {
                uint32_t crtc_mask = 1 << crtc;

                crtc_id = res->crtcs[crtc];

                pr("enc_id %d crtc%d id %d mask %x possible %x", enc->encoder_id, crtc, crtc_id, crtc_mask, enc->possible_crtcs);

                if (enc->possible_crtcs & crtc_mask)
                    break;
            }

            if (crtc_id > 0) {
                display->enc_id = enc->encoder_id;
                pr("enc_id: %d", display->enc_id);
                display->crtc_id = crtc_id;
                pr("crtc_id: %d", display->crtc_id);
                break;
            }

            drmModeFreeEncoder(enc);
            enc = NULL;
        }

        if (!enc) {
            pr("no suitable encoder");
            goto free_con;
        }

        drmModeFreeEncoder(enc);
    }

    // pr("crtc: %u, conn: %u", display->crtc_id, display->conn_id);

    display->crtc_idx = -1;
    for (i = 0; i < res->count_crtcs; ++i) {
        if (display->crtc_id == res->crtcs[i]) {
            display->crtc_idx = i;
            break;
        }
    }

    if (display->crtc_idx == -1) {
        pr("CRTC not found");
        goto free_con;
    }

    display->width = display->mode.hdisplay;
    display->height = display->mode.vdisplay;

    display->crtc = drmModeGetCrtc(display->fd, display->crtc_id);
    if (!display->crtc) {
        pr("drmModeGetCrtc %u failed", display->crtc_id);
        goto free_con;
    }

    // get props
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(display->fd, display->crtc_id, DRM_MODE_OBJECT_CRTC);
    CKE(props == NULL, free_con);
    for (i = 0; (i < props->count_props) && (i < MAX_PROPS); i++) {
        display->crtc_props[i] = drmModeGetProperty(display->fd, props->props[i]);
        // pr("Added crtc prop %u:%s", display->crtc_props[i]->prop_id, display->crtc_props[i]->name);
    }
    display->crtc_props_count = props->count_props;
    drmModeFreeObjectProperties(props);
    props = drmModeObjectGetProperties(display->fd, display->conn_id, DRM_MODE_OBJECT_CONNECTOR);
    CKE(props == NULL, free_con);
    for (i = 0; (i < props->count_props) && (i < MAX_PROPS); i++) {
        display->conn_props[i] = drmModeGetProperty(display->fd, props->props[i]);
        // pr("Added conn prop %u:%s", display->conn_props[i]->prop_id, display->conn_props[i]->name);
    }
    display->conn_props_count = props->count_props;
    drmModeFreeObjectProperties(props);

    display->drm_event_ctx.version = DRM_EVENT_CONTEXT_VERSION;
    display->drm_event_ctx.page_flip_handler = page_flip_handler;

    return display;

free_con:
    drmModeFreeConnector(conn);
free_res:
    drmModeFreeResources(res);
close:
    close(display->fd);
    free(display);
    return NULL;
}

static bool check_plane_in_use(const struct display* display, uint32_t plane_id) {
    struct display_plane* plane = display->planes;
    while (plane != NULL) {
        if (plane->plane_id == plane_id) {
            return true;
        }
        plane = plane->next;
    }
    return false;
}

void display_free_plane(struct display_plane* plane) {
    struct display* d = plane->display;
    struct display_plane* p = d->planes;
    if (p == plane) {
        d->planes = plane->next;
    } else {
        while (p != NULL) {
            if (p->next == plane) {
                p->next = plane->next;
                break;
            }
            p = p->next;
        }
    }
    // also free buffer
    struct display_buffer* b = plane->buffers;
    while (b != NULL) {
        display_free_buffer(b);
        b = plane->buffers;
    }
    free(plane);
}

struct display_plane* display_get_plane_by_id(struct display* display, unsigned int fourcc,
                                              uint32_t want_id) {
    drmModePlaneResPtr planes;
    drmModePlanePtr plane;
    unsigned i, j;

    planes = drmModeGetPlaneResources(display->fd);
    if (!planes) {
        pr("drmModeGetPlaneResources error");
        return NULL;
    }
    // pr("find %u planes", planes->count_planes);
    for (i = 0; i < planes->count_planes; i++) {
        plane = drmModeGetPlane(display->fd, planes->planes[i]);
        if (!plane) {
            pr("drmModeGetPlane error");
            break;
        }
        if (want_id != 0 && plane->plane_id != want_id) {
            drmModeFreePlane(plane);
            continue;
        }
        if (check_plane_in_use(display, plane->plane_id)) {
            continue;
        }
        if (!(plane->possible_crtcs & (1 << display->crtc_idx))) {
            drmModeFreePlane(plane);
            continue;
        }
        for (j = 0; j < plane->count_formats; j++) {
            // pr("plane %u format %c%c%c%c", plane->plane_id,
            //     (plane->formats[j] >> 0) & 0xff,
            //     (plane->formats[j] >> 8) & 0xff,
            //     (plane->formats[j] >> 16) & 0xff,
            //     (plane->formats[j] >> 24) & 0xff
            // );
            if (plane->formats[j] == fourcc) {

                printf("%s get yuv plane fourcc is %d  DRM_FORMAT_NV12 is %d \n", __func__, fourcc, DRM_FORMAT_NV12);
                if(fourcc == DRM_FORMAT_NV12)
                {
                    if((display->drm_rotation == rotation_90) || (display->drm_rotation == rotation_270))
                    {
                        drmModePropertyPtr plane_props[MAX_PROPS];
                        drmModeObjectPropertiesPtr props_ptr = drmModeObjectGetProperties(display->fd, plane->plane_id, DRM_MODE_OBJECT_PLANE);
                        if (props_ptr == NULL) {
                            pr("get plane props failed");
                            drmModeFreePlane(plane);
                            return NULL;
                        }
                        // get props
                        for (unsigned i = 0; i < props_ptr->count_props; i++) {
                            plane_props[i] = drmModeGetProperty(display->fd, props_ptr->props[i]);
                            // printf("Added plane prop %u:%s plane->plane_id is %d \n", plane_props[i]->prop_id, plane_props[i]->name, plane->plane_id);
                            if (strcmp(plane_props[i]->name, "rotation") == 0)
                            {
                                printf("find rotation plane plane->plane_id is %d \n", plane->plane_id);
                                drmModeFreeObjectProperties(props_ptr);
                                goto found_plane;
                            }
                        }
                        drmModeFreeObjectProperties(props_ptr);
                    }
                    else {
                        goto found_plane;
                    }

                }
                else {
                    goto found_plane;
                }
            }
        }
        drmModeFreePlane(plane);
        plane = NULL;
    }
    drmModeFreePlaneResources(planes);
    if (want_id != 0) {
        pr("plane %u does not take %c%c%c%c, or is already in use", want_id,
           (fourcc >> 0) & 0xff, (fourcc >> 8) & 0xff, (fourcc >> 16) & 0xff, (fourcc >> 24) & 0xff);
    } else {
        pr("No suitable plane for %c%c%c%c", (fourcc >> 0) & 0xff, (fourcc >> 8) & 0xff, (fourcc >> 16) & 0xff, (fourcc >> 24) & 0xff);
    }
    return NULL;

found_plane:
    drmModeFreePlaneResources(planes);

    // get props
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(display->fd, plane->plane_id, DRM_MODE_OBJECT_PLANE);
    if (props == NULL) {
        pr("get plane props failed");
        drmModeFreePlane(plane);
        return NULL;
    }
    struct display_plane* display_plane = malloc(sizeof(struct display_plane));
    display_plane->next = NULL;
    for (i = 0; i < props->count_props; i++) {
        display_plane->props[i] = drmModeGetProperty(display->fd, props->props[i]);
        pr("Added plane prop %u:%s", display_plane->props[i]->prop_id, display_plane->props[i]->name);
    }
    display_plane->props_count = props->count_props;
    drmModeFreeObjectProperties(props);

    display_plane->display = display;
    display_plane->fourcc = fourcc;
    display_plane->plane_id = plane->plane_id;
    display_plane->plane = plane;
    display_plane->buffers = NULL;
    display_plane->next = display->planes;
    display->planes = display_plane;
    display_plane->first = true;

    return display_plane;
}

struct display_plane* display_get_plane(struct display* display, unsigned int fourcc) {
    return display_get_plane_by_id(display, fourcc, 0);
}

#define ALIGN_UP(x,a) ((x+a-1)/a*a)

struct display_buffer* display_allocate_buffer(struct display_plane* plane, uint32_t width, uint32_t height) {
    struct drm_mode_create_dumb creq;
    struct drm_mode_map_dumb mreq;
    struct drm_prime_handle prime;
    struct drm_mode_destroy_dumb destroy;
    uint32_t handles[4] = {0, 0, 0, 0}, pitches[4] = {0, 0, 0, 0}, offsets[4] = {0, 0, 0, 0};
    void* map;
    const struct display* display = plane->display;
    memset(&creq, 0, sizeof(creq));
    creq.width = width;
    creq.height = height;
    switch (plane->fourcc) {
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV21:
            creq.bpp = 8;
            creq.height = creq.height * 3 / 2;
            break;
        case DRM_FORMAT_RGB565:
        case DRM_FORMAT_BGR565:
            creq.bpp = 16;
            break;
        case DRM_FORMAT_BGR888:
        case DRM_FORMAT_RGB888:
            creq.bpp = 24;
            break;
        case DRM_FORMAT_ARGB8888:
        case DRM_FORMAT_ABGR8888:
        case DRM_FORMAT_RGBA8888:
        case DRM_FORMAT_BGRA8888:
            creq.bpp = 32;
            break;
        default:
            pr("Unknown plane format fourcc %08x", plane->fourcc);
            return NULL;
    }
    CKE(drmIoctl(display->fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq), error);
    // pr("create dumb handle(%u) pitch(%u) size(%llu)", creq.handle, creq.pitch, creq.size);

    // get dmabuf fd
    memset(&prime, 0, sizeof prime);
    prime.fd = -1;
    prime.handle = creq.handle;
    CKE(ioctl(display->fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime), free_dumb);

    // mmap buffer
    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = creq.handle;
    CKE(drmIoctl(display->fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq), free_dumb);
    map = mmap(NULL, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, display->fd, mreq.offset);
    if (map == MAP_FAILED) {
        pr("mmap dumb buffer failed: %s", strerror(errno));
        goto free_dumb;
    }

    // add dumb
    memset(map, 0, creq.size);
    handles[0] = creq.handle;
    pitches[0] = creq.pitch;
    offsets[0] = 0;
    if ((plane->fourcc == DRM_FORMAT_NV12) || (plane->fourcc == DRM_FORMAT_NV21)) {
        handles[1] = creq.handle;
        pitches[1] = pitches[0];
        offsets[1] = pitches[0] * height;
    }
    struct display_buffer* buffer = malloc(sizeof(struct display_buffer));
    memset(buffer, 0, sizeof(struct display_buffer));

    CKE(drmModeAddFB2(display->fd, width, height, plane->fourcc, handles, pitches, offsets, &buffer->id, 0), munmap);
    buffer->handle = creq.handle;
    buffer->stride = creq.pitch;
    buffer->width = creq.width;
    buffer->height = height;
    buffer->size = creq.size;
    buffer->dmabuf_fd = prime.fd;
    buffer->uv_dmabuf_fd = -1;
    buffer->map = map;
    buffer->plane = plane;
    buffer->next = plane->buffers;
    plane->buffers = buffer;
    buffer->drm_rotation = plane->drm_rotation;
    return buffer;

munmap:
    free(buffer);
    munmap(map, creq.size);
free_dumb:
    if (prime.fd >= 0) {
        close(prime.fd);
        prime.fd = -1;
    }
    memset(&destroy, 0, sizeof(destroy));
    destroy.handle = creq.handle;
    drmIoctl(display->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
error:
    return NULL;
}

/*
 * One dumb buffer, 8 bits per pixel, exported and mapped. The building block of
 * display_allocate_buffer_planes(): every plane of a semiplanar YUV frame is a
 * byte per sample, so one helper covers both.
 */
static int alloc_dumb_plane(const struct display* display, uint32_t width, uint32_t height,
                            uint32_t* handle, uint32_t* pitch, uint32_t* size, int* dmabuf_fd,
                            void** map) {
    struct drm_mode_create_dumb creq;
    struct drm_mode_map_dumb mreq;
    struct drm_prime_handle prime;
    struct drm_mode_destroy_dumb destroy;
    void* m;

    memset(&creq, 0, sizeof(creq));
    creq.width = width;
    creq.height = height;
    creq.bpp = 8;
    if (drmIoctl(display->fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
        pr("create dumb %ux%u failed: %s", width, height, strerror(errno));
        return -1;
    }

    memset(&prime, 0, sizeof(prime));
    prime.fd = -1;
    prime.handle = creq.handle;
    if (ioctl(display->fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime) < 0) {
        pr("exporting the dumb buffer failed: %s", strerror(errno));
        goto free_dumb;
    }

    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = creq.handle;
    if (drmIoctl(display->fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
        pr("mapping the dumb buffer failed: %s", strerror(errno));
        goto close_fd;
    }
    m = mmap(NULL, creq.size, PROT_READ | PROT_WRITE, MAP_SHARED, display->fd, mreq.offset);
    if (m == MAP_FAILED) {
        pr("mmap dumb buffer failed: %s", strerror(errno));
        goto close_fd;
    }
    memset(m, 0, creq.size);

    *handle = creq.handle;
    *pitch = creq.pitch;
    *size = (uint32_t)creq.size;
    *dmabuf_fd = prime.fd;
    *map = m;
    return 0;

close_fd:
    close(prime.fd);
free_dumb:
    memset(&destroy, 0, sizeof(destroy));
    destroy.handle = creq.handle;
    drmIoctl(display->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    return -1;
}

/*
 * Chroma lines per luma line, as a fraction. 4:2:0 halves them, 4:2:2 does not.
 */
static int chroma_height(uint32_t fourcc, uint32_t height, uint32_t* out) {
    switch (fourcc) {
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV21:
            *out = height / 2;
            return 0;
        case DRM_FORMAT_NV16:
        case DRM_FORMAT_NV61:
            *out = height;
            return 0;
        default:
            return -1;
    }
}

struct display_buffer* display_allocate_buffer_planes(struct display_plane* plane, uint32_t width,
                                                      uint32_t height, unsigned nplanes) {
    uint32_t handles[4] = {0, 0, 0, 0}, pitches[4] = {0, 0, 0, 0}, offsets[4] = {0, 0, 0, 0};
    const struct display* display = plane->display;
    struct display_buffer* buffer;
    uint32_t y_handle = 0, y_pitch = 0, y_size = 0;
    uint32_t uv_handle = 0, uv_pitch = 0, uv_size = 0, uv_height = 0;
    int y_fd = -1, uv_fd = -1;
    void *y_map = NULL, *uv_map = NULL;
    struct drm_mode_destroy_dumb destroy;

    if (nplanes <= 1) {
        return display_allocate_buffer(plane, width, height);
    }

    if (nplanes > 2 || chroma_height(plane->fourcc, height, &uv_height) != 0) {
        pr("a %u plane allocation is not defined for fourcc %08x", nplanes, plane->fourcc);
        return NULL;
    }

    if (alloc_dumb_plane(display, width, height, &y_handle, &y_pitch, &y_size, &y_fd, &y_map) != 0) {
        return NULL;
    }
    if (alloc_dumb_plane(display, width, uv_height, &uv_handle, &uv_pitch, &uv_size, &uv_fd,
                         &uv_map) != 0) {
        goto free_y;
    }

    /* Two GEM objects, one per plane, each starting at its own offset 0 */
    handles[0] = y_handle;
    pitches[0] = y_pitch;
    offsets[0] = 0;
    handles[1] = uv_handle;
    pitches[1] = uv_pitch;
    offsets[1] = 0;

    buffer = malloc(sizeof(struct display_buffer));
    if (buffer == NULL) {
        goto free_uv;
    }
    memset(buffer, 0, sizeof(struct display_buffer));

    CKE(drmModeAddFB2(display->fd, width, height, plane->fourcc, handles, pitches, offsets,
                      &buffer->id, 0),
        free_buffer);

    buffer->handle = y_handle;
    buffer->stride = y_pitch;
    buffer->width = width;
    buffer->height = height;
    buffer->size = y_size;
    buffer->dmabuf_fd = y_fd;
    buffer->map = y_map;
    buffer->uv_handle = uv_handle;
    buffer->uv_size = uv_size;
    buffer->uv_dmabuf_fd = uv_fd;
    buffer->uv_map = uv_map;
    buffer->plane = plane;
    buffer->next = plane->buffers;
    plane->buffers = buffer;
    buffer->drm_rotation = plane->drm_rotation;
    return buffer;

free_buffer:
    free(buffer);
free_uv:
    munmap(uv_map, uv_size);
    close(uv_fd);
    memset(&destroy, 0, sizeof(destroy));
    destroy.handle = uv_handle;
    drmIoctl(display->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
free_y:
    munmap(y_map, y_size);
    close(y_fd);
    memset(&destroy, 0, sizeof(destroy));
    destroy.handle = y_handle;
    drmIoctl(display->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    return NULL;
}

/*
 * Bytes per line of the first plane, when the caller did not say.
 */
static uint32_t default_stride(uint32_t fourcc, uint32_t width) {
    switch (fourcc) {
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV21:
        case DRM_FORMAT_NV16:
        case DRM_FORMAT_NV61:
            return width;
        case DRM_FORMAT_RGB565:
        case DRM_FORMAT_BGR565:
            return width * 2;
        case DRM_FORMAT_BGR888:
        case DRM_FORMAT_RGB888:
            return width * 3;
        default:
            return width * 4;
    }
}

struct display_buffer* display_import_buffer(struct display_plane* plane, int dmabuf_fd,
                                             uint32_t width, uint32_t height, uint32_t stride) {
    return display_import_buffer_planes(plane, &dmabuf_fd, 1, width, height, stride);
}

struct display_buffer* display_import_buffer_planes(struct display_plane* plane,
                                                    const int* dmabuf_fds, unsigned nfds,
                                                    uint32_t width, uint32_t height,
                                                    uint32_t stride) {
    return display_import_buffer_window(plane, dmabuf_fds, nfds, 0, 0, width, height, height,
                                        stride);
}

struct display_buffer* display_import_buffer_window(struct display_plane* plane,
                                                    const int* dmabuf_fds, unsigned nfds,
                                                    uint32_t x, uint32_t y, uint32_t width,
                                                    uint32_t height, uint32_t frame_height,
                                                    uint32_t stride) {
    struct drm_prime_handle prime;
    struct drm_gem_close gem_close;
    uint32_t handles[4] = {0, 0, 0, 0}, pitches[4] = {0, 0, 0, 0}, offsets[4] = {0, 0, 0, 0};
    const struct display* display = plane->display;
    struct display_buffer* buffer;
    uint32_t uv_handle = 0;
    uint32_t bpp, uv_y;
    bool semiplanar;

    if (dmabuf_fds == NULL || nfds < 1 || nfds > 2 || dmabuf_fds[0] < 0 || width == 0 ||
        height == 0) {
        pr("import: bad arguments (nfds=%u fd=%d %ux%u)", nfds,
           dmabuf_fds != NULL ? dmabuf_fds[0] : -1, width, height);
        return NULL;
    }

    if (frame_height < y + height) {
        frame_height = y + height;
    }

    if (stride == 0) {
        stride = default_stride(plane->fourcc, x + width);
    }

    bpp = default_stride(plane->fourcc, 1);

    switch (plane->fourcc) {
        case DRM_FORMAT_NV12:
        case DRM_FORMAT_NV21:
        case DRM_FORMAT_NV16:
        case DRM_FORMAT_NV61:
            semiplanar = true;
            break;
        default:
            semiplanar = false;
            break;
    }

    if (nfds == 2 && !semiplanar) {
        pr("import: fourcc %08x has nothing to put in a second fd", plane->fourcc);
        return NULL;
    }

    if (semiplanar && ((x | y) & 1)) {
        pr("import: a %08x window has to start on an even pixel, not (%u,%u)", plane->fourcc, x,
           y);
        return NULL;
    }

    if (semiplanar && chroma_height(plane->fourcc, y, &uv_y) != 0) {
        pr("import: fourcc %08x has no chroma layout", plane->fourcc);
        return NULL;
    }

    memset(&prime, 0, sizeof(prime));
    prime.fd = dmabuf_fds[0];
    CKE(ioctl(display->fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &prime), error);

    handles[0] = prime.handle;
    pitches[0] = stride;
    offsets[0] = y * stride + x * bpp;

    if (semiplanar && nfds == 2) {
        /* Chroma in an allocation of its own, starting at its own offset 0 */
        struct drm_prime_handle uv_prime;

        memset(&uv_prime, 0, sizeof(uv_prime));
        uv_prime.fd = dmabuf_fds[1];
        CKE(ioctl(display->fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &uv_prime), close_handle);

        uv_handle = uv_prime.handle;
        handles[1] = uv_handle;
        pitches[1] = stride;
        offsets[1] = uv_y * stride + x * bpp;
    } else if (semiplanar) {
        /*
         * Semiplanar YUV in a single allocation: both planes point at the same
         * GEM object, the second one offset by a whole luma plane. Same layout
         * display_allocate_buffer() produces, and the same one a V4L2 capture
         * device hands out for NV12.
         */
        handles[1] = prime.handle;
        pitches[1] = stride;
        offsets[1] = stride * frame_height + uv_y * stride + x * bpp;
    }

    buffer = malloc(sizeof(struct display_buffer));
    if (buffer == NULL) {
        goto close_uv_handle;
    }
    memset(buffer, 0, sizeof(struct display_buffer));

    CKE(drmModeAddFB2(display->fd, width, height, plane->fourcc, handles, pitches, offsets, &buffer->id, 0), free_buffer);

    buffer->handle = prime.handle;
    buffer->stride = stride;
    buffer->width = width;
    buffer->height = height;
    buffer->size = 0;
    buffer->dmabuf_fd = dmabuf_fds[0];
    buffer->map = NULL;
    buffer->uv_handle = uv_handle;
    buffer->uv_dmabuf_fd = nfds == 2 ? dmabuf_fds[1] : -1;
    buffer->uv_size = 0;
    buffer->uv_map = NULL;
    buffer->imported = true;
    buffer->plane = plane;
    buffer->next = plane->buffers;
    plane->buffers = buffer;
    buffer->drm_rotation = plane->drm_rotation;

    return buffer;

free_buffer:
    free(buffer);
close_uv_handle:
    if (uv_handle != 0) {
        memset(&gem_close, 0, sizeof(gem_close));
        gem_close.handle = uv_handle;
        drmIoctl(display->fd, DRM_IOCTL_GEM_CLOSE, &gem_close);
    }
close_handle:
    memset(&gem_close, 0, sizeof(gem_close));
    gem_close.handle = prime.handle;
    drmIoctl(display->fd, DRM_IOCTL_GEM_CLOSE, &gem_close);
error:
    return NULL;
}

void display_free_buffer(struct display_buffer* buffer) {
    if (buffer == NULL)
        return;

    struct display_plane* p = buffer->plane;
    struct display* d = p->display;
    struct drm_mode_destroy_dumb destroy;

    if (buffer->map != NULL) {
        munmap(buffer->map, buffer->size);
    }
    if (buffer->uv_map != NULL) {
        munmap(buffer->uv_map, buffer->uv_size);
    }
    if (buffer->id != 0) {
        drmModeRmFB(d->fd, buffer->id);
    }

    if (buffer->imported) {
        /* The memory is the exporter's. Drop our GEM reference only, and
         * leave the fd alone: it is still the caller's to close. */
        struct drm_gem_close gem_close;

        memset(&gem_close, 0, sizeof(gem_close));
        gem_close.handle = buffer->handle;
        drmIoctl(d->fd, DRM_IOCTL_GEM_CLOSE, &gem_close);
        buffer->dmabuf_fd = -1;

        if (buffer->uv_handle != 0) {
            memset(&gem_close, 0, sizeof(gem_close));
            gem_close.handle = buffer->uv_handle;
            drmIoctl(d->fd, DRM_IOCTL_GEM_CLOSE, &gem_close);
            buffer->uv_handle = 0;
        }
        buffer->uv_dmabuf_fd = -1;
    } else {
        if (buffer->dmabuf_fd >= 0) {
            close(buffer->dmabuf_fd);
            buffer->dmabuf_fd = -1;
        }
        memset(&destroy, 0, sizeof(destroy));
        destroy.handle = buffer->handle;
        drmIoctl(d->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);

        /* The chroma allocation, when there is a separate one */
        if (buffer->uv_dmabuf_fd >= 0) {
            close(buffer->uv_dmabuf_fd);
            buffer->uv_dmabuf_fd = -1;
        }
        if (buffer->uv_handle != 0) {
            memset(&destroy, 0, sizeof(destroy));
            destroy.handle = buffer->uv_handle;
            drmIoctl(d->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
            buffer->uv_handle = 0;
        }
    }

    // remove from list
    struct display_buffer* b = p->buffers;
    if (b == buffer) {
        p->buffers = b->next;
    } else {
        while (b != NULL) {
            if (b->next == buffer) {
                b->next = buffer->next;
                break;
            }
            b = b->next;
        }
    }

    free(buffer);
}

static uint32_t get_plane_property_id(const struct display_plane* plane, const char* name) {
    for (unsigned i = 0; i < plane->props_count; i++) {
        if (strcmp(name, plane->props[i]->name) == 0) {
            return plane->props[i]->prop_id;
        }
    }
    pr("plane prop %s not found", name);
    return 0xDEADDEAD;
}

static bool plane_has_property(const struct display_plane* plane, const char* name) {
    for (unsigned i = 0; i < plane->props_count; i++) {
        if (plane->props[i] && strcmp(name, plane->props[i]->name) == 0) {
            return true;
        }
    }

    return false;
}

static uint32_t get_crtc_property_id(const struct display* display, const char* name) {
    for (unsigned i = 0; i < display->crtc_props_count; i++) {
        if (strcmp(name, display->crtc_props[i]->name) == 0) {
            return display->crtc_props[i]->prop_id;
        }
    }
    pr("crtc prop %s not found", name);
    return 0xDEADDEAD;
}

static uint32_t get_conn_property_id(const struct display* display, const char* name) {
    for (unsigned i = 0; i < display->conn_props_count; i++) {
        if (strcmp(name, display->conn_props[i]->name) == 0) {
            return display->conn_props[i]->prop_id;
        }
    }
    pr("conn prop %s not found", name);
    return 0xDEADDEAD;
}

static int drm_add_plane_property(const struct display_plane* plane, drmModeAtomicReqPtr req, const char *name, uint64_t value)
{
    int ret;
    uint32_t prop_id = get_plane_property_id(plane, name);

    if (prop_id == 0xDEADDEAD) {
        return -1;
    }

    ret = drmModeAtomicAddProperty(req, plane->plane_id, prop_id, value);
    if (ret < 0) {
        pr("drmModeAtomicAddProperty (%s,%lu) failed: %d(%s)", name, value, ret, strerror(errno));
        return ret;
    }

    return 0;
}

static uint64_t drm_rotation_property_value(enum drm_rotation rotation) {
    switch (rotation) {
        case rotation_0:
            return DRM_MODE_ROTATE_0;
        case rotation_90:
            return DRM_MODE_ROTATE_90;
        case rotation_180:
            return DRM_MODE_ROTATE_180;
        case rotation_270:
            return DRM_MODE_ROTATE_270;
        case rotation_reflect_x:
            return DRM_MODE_ROTATE_0 | DRM_MODE_REFLECT_X;
        case rotation_reflect_y:
            return DRM_MODE_ROTATE_0 | DRM_MODE_REFLECT_Y;
        default:
            return DRM_MODE_ROTATE_0;
    }
}

static int drm_add_crtc_property(const struct display* display, drmModeAtomicReqPtr req, const char *name, uint64_t value)
{
    int ret;
    uint32_t prop_id = get_crtc_property_id(display, name);

    if (prop_id == 0xDEADDEAD) {
        return -1;
    }

    ret = drmModeAtomicAddProperty(req, display->crtc_id, prop_id, value);
    if (ret < 0) {
        pr("drmModeAtomicAddProperty (%s,%lu) failed: %d(%s)", name, value, ret, strerror(errno));
        return ret;
    }

    return 0;
}

static int drm_add_conn_property(const struct display* display, drmModeAtomicReqPtr req, const char *name, uint64_t value)
{
    int ret;
    uint32_t prop_id = get_conn_property_id(display, name);

    if (prop_id == 0xDEADDEAD) {
        return -1;
    }

    ret = drmModeAtomicAddProperty(req, display->conn_id, prop_id, value);
    if (ret < 0) {
        pr("drmModeAtomicAddProperty (%s,%lu) failed: %d(%s)", name, value, ret, strerror(errno));
        return ret;
    }

    return 0;
}

int display_update_buffer(struct display_buffer* buffer, uint32_t x, uint32_t y) {
    struct display_plane* plane = buffer->plane;
    struct display* display = plane->display;
    display->commitFlags |= DRM_MODE_PAGE_FLIP_EVENT;

    if (display->req == NULL) {
        display->req = drmModeAtomicAlloc();
    }
    if (plane->first) {
        drm_add_conn_property(display, display->req, "CRTC_ID", display->crtc_id);

        drm_add_crtc_property(display, display->req, "MODE_ID", display->blob_id);
        drm_add_crtc_property(display, display->req, "ACTIVE", 1);

        display->commitFlags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
        plane->first = false;
    }
    drm_add_plane_property(plane, display->req, "FB_ID", buffer->id);
    drm_add_plane_property(plane, display->req, "CRTC_ID", display->crtc_id);
    drm_add_plane_property(plane, display->req, "SRC_X", 0);
    drm_add_plane_property(plane, display->req, "SRC_Y", 0);
    drm_add_plane_property(plane, display->req, "SRC_W", buffer->width << 16);
    drm_add_plane_property(plane, display->req, "SRC_H", buffer->height << 16);
    drm_add_plane_property(plane, display->req, "CRTC_X", x);
    drm_add_plane_property(plane, display->req, "CRTC_Y", y);
    drm_add_plane_property(plane, display->req, "CRTC_W", buffer->width);
    drm_add_plane_property(plane, display->req, "CRTC_H", buffer->height);

    if (plane_has_property(plane, "rotation")) {
        drm_add_plane_property(plane, display->req, "rotation",
                drm_rotation_property_value(buffer->drm_rotation));
    }

    return 0;
}

int display_commit(struct display* display) {
    int ret;
    if (display->req == NULL) {
        display->req = drmModeAtomicAlloc();
    }
    ret = drmModeAtomicCommit(display->fd, display->req, display->commitFlags, NULL);
    display->commitFlags = DRM_MODE_PAGE_FLIP_EVENT;
    if (ret) {
        printf("drmModeAtomicCommit ret is %d \n", ret);
        drmModeAtomicFree(display->req);
        display->req = NULL;
        return -1;

    }

    return 0;
}

int display_commit_buffer(const struct display_buffer* buffer, uint32_t x, uint32_t y) {
    uint32_t flags = DRM_MODE_PAGE_FLIP_EVENT;
    struct display_plane* plane = buffer->plane;
    struct display* display = plane->display;
    drmModeAtomicReqPtr req = NULL;


    if(display->req == NULL)
        display->req = drmModeAtomicAlloc();
    if (!display->req) {
        printf("malloc error\n");
        return -ENOMEM;
    }

    req = display->req;

    if (plane->first) {
        drm_add_conn_property(display, req, "CRTC_ID", display->crtc_id);

        drm_add_crtc_property(display, req, "MODE_ID", display->blob_id);
        drm_add_crtc_property(display, req, "ACTIVE", 1);

        flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
        plane->first = false;
    }
    drm_add_plane_property(plane, req, "FB_ID", buffer->id);
    drm_add_plane_property(plane, req, "CRTC_ID", display->crtc_id);
    drm_add_plane_property(plane, req, "SRC_X", 0);
    drm_add_plane_property(plane, req, "SRC_Y", 0);
    drm_add_plane_property(plane, req, "SRC_W", buffer->width << 16);
    drm_add_plane_property(plane, req, "SRC_H", buffer->height << 16);
    drm_add_plane_property(plane, req, "CRTC_X", x);
    drm_add_plane_property(plane, req, "CRTC_Y", y);
    drm_add_plane_property(plane, req, "CRTC_W", buffer->width);
    drm_add_plane_property(plane, req, "CRTC_H", buffer->height);

    if (plane_has_property(plane, "rotation")) {
        drm_add_plane_property(plane, req, "rotation",
                drm_rotation_property_value(buffer->drm_rotation));
    }

    CKE(drmModeAtomicCommit(display->fd, req, flags, NULL), error);

    return 0;

error:
    drmModeAtomicFree(req);
    display->req = NULL;
    return -1;
}

// not recomand, select display fd instead
void display_wait_vsync(struct display* display) {
    int ret;
    fd_set fds;

    if (display->req) {
        FD_ZERO(&fds);
        FD_SET(display->fd, &fds);

        do {
            ret = select(display->fd + 1, &fds, NULL, NULL, NULL);
        } while (ret == -1 && errno == EINTR);

        if (ret < 0) {
            pr("%s:select failed: %s",__func__,strerror(errno));
            drmModeAtomicFree(display->req);
            display->req = NULL;
            return;
        }

        if (FD_ISSET(display->fd, &fds)) {
            drmHandleEvent(display->fd, &display->drm_event_ctx);
        }

        drmModeAtomicFree(display->req);
        display->req = NULL;
    }
}

void display_handle_vsync(struct display* display) {
    drmHandleEvent(display->fd, &display->drm_event_ctx);
    drmModeAtomicFree(display->req);
    display->req = NULL;
}

// 等待下一帧 vsync
static int wait_for_next_vblank(int fd) {
    drmVBlank vblank = {};
    vblank.request.type = DRM_VBLANK_RELATIVE;
    vblank.request.sequence = 1;  // 等待下一个 vblank
    vblank.request.signal = 0;
    return drmWaitVBlank(fd, &vblank);
}

int display_commit_buffer_noblock(const struct display_buffer* buffer, uint32_t x, uint32_t y) {
    int ret = 0;
    uint32_t flags = DRM_MODE_ATOMIC_NONBLOCK;
    struct display_plane* plane = buffer->plane;
    struct display* display = plane->display;
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    assert(req);

    if (plane->first) {
        drm_add_conn_property(display, req, "CRTC_ID", display->crtc_id);
        drm_add_crtc_property(display, req, "MODE_ID", display->blob_id);
        drm_add_crtc_property(display, req, "ACTIVE", 1);
        flags = DRM_MODE_ATOMIC_ALLOW_MODESET;
        plane->first = false;
    }
    drm_add_plane_property(plane, req, "FB_ID", buffer->id);
    drm_add_plane_property(plane, req, "CRTC_ID", display->crtc_id);
    drm_add_plane_property(plane, req, "SRC_X", 0);
    drm_add_plane_property(plane, req, "SRC_Y", 0);
    drm_add_plane_property(plane, req, "SRC_W", buffer->width << 16);
    drm_add_plane_property(plane, req, "SRC_H", buffer->height << 16);
    drm_add_plane_property(plane, req, "CRTC_X", x);
    drm_add_plane_property(plane, req, "CRTC_Y", y);
    drm_add_plane_property(plane, req, "CRTC_W", buffer->width);
    drm_add_plane_property(plane, req, "CRTC_H", buffer->height);

    if(-EBUSY == drmModeAtomicCommit(display->fd, req, flags, NULL)){
        wait_for_next_vblank(display->fd);
        CKE(drmModeAtomicCommit(display->fd, req, flags, NULL), error);
    }

    drmModeAtomicFree(req);
    return 0;

error:
    drmModeAtomicFree(req);
    return -1;
}
