#include "vnc_sink.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
# include <arpa/inet.h>
#endif

#include "android/input.h"
#include "control_msg.h"
#include "util/log.h"

/** Downcast frame_sink to sc_vnc_sink */
#define DOWNCAST(SINK) container_of(SINK, struct sc_vnc_sink, frame_sink)

#define SC_VNC_BYTES_PER_PIXEL 4

// Size of the framebuffer until the first frame is received
#define SC_VNC_INITIAL_SIZE 32

// Only the tiles which changed are sent to the clients
#define SC_VNC_TILE_SIZE 64

// Delay between two checks for a new frame (it impacts the latency)
#define SC_VNC_POLL_US 5000
#define SC_VNC_POLL_IDLE_US 50000 // without clients

// Disconnect a client if writing to its socket blocks for too long, because it
// also blocks the other clients
#define SC_VNC_MAX_CLIENT_WAIT_MS 3000

static void
sc_vnc_log(enum sc_log_level level, const char *fmt, va_list ap) {
    char msg[512];
    vsnprintf(msg, sizeof(msg), fmt, ap);
    msg[strcspn(msg, "\n")] = '\0'; // libvncserver adds a trailing '\n'
    sc_log(level, "[VNC] %s", msg);
}

static void
sc_vnc_log_info(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sc_vnc_log(SC_LOG_LEVEL_DEBUG, fmt, ap);
    va_end(ap);
}

static void
sc_vnc_log_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sc_vnc_log(SC_LOG_LEVEL_WARN, fmt, ap);
    va_end(ap);
}

static void
sc_vnc_inject_touch(struct sc_vnc_sink *vs,
                    enum android_motionevent_action action) {
    struct sc_control_msg msg = {
        .type = SC_CONTROL_MSG_TYPE_INJECT_TOUCH_EVENT,
        .inject_touch_event = {
            .action = action,
            .pointer_id = SC_POINTER_ID_GENERIC_FINGER,
            .position = vs->touch_position,
            .pressure = action == AMOTION_EVENT_ACTION_UP ? 0.f : 1.f,
        },
    };

    if (!sc_controller_push_msg(vs->controller, &msg)) {
        LOGW("Could not request 'inject VNC touch event'");
    }
}

static void
sc_vnc_on_pointer(int button_mask, int x, int y, rfbClientRec *client) {
    struct sc_vnc_sink *vs = client->screen->screenData;
    assert(vs->controller);

    // Only the left button is handled
    bool down = button_mask & rfbButton1Mask;
    bool was_down = vs->touch_client == client;

    if (vs->touch_client && !was_down) {
        // Another client is already touching the screen
        return;
    }

    if (down || was_down) {
        int width = client->screen->width;
        int height = client->screen->height;
        vs->touch_position = (struct sc_position) {
            .screen_size = {width, height},
            .point = {CLAMP(x, 0, width - 1), CLAMP(y, 0, height - 1)},
        };

        vs->touch_client = down ? client : NULL;
        sc_vnc_inject_touch(vs, !down ? AMOTION_EVENT_ACTION_UP
                                      : was_down ? AMOTION_EVENT_ACTION_MOVE
                                                 : AMOTION_EVENT_ACTION_DOWN);
    }

    // Update the cursor position for the other clients
    rfbDefaultPtrAddEvent(button_mask, x, y, client);
}

static void
sc_vnc_on_client_gone(rfbClientRec *client) {
    struct sc_vnc_sink *vs = client->screen->screenData;
    LOGI("VNC client disconnected: %s", client->host);

    if (vs->touch_client == client) {
        // Do not leave the finger pressed on the device
        vs->touch_client = NULL;
        sc_vnc_inject_touch(vs, AMOTION_EVENT_ACTION_UP);
    }
}

static enum rfbNewClientAction
sc_vnc_on_new_client(rfbClientRec *client) {
    LOGI("VNC client connected: %s", client->host);
    client->clientGoneHook = sc_vnc_on_client_gone;
    return RFB_CLIENT_ACCEPT;
}

static bool
sc_vnc_resize(struct sc_vnc_sink *vs, int width, int height) {
    size_t size = (size_t) width * height * SC_VNC_BYTES_PER_PIXEL;
    char *framebuffer = calloc(1, size);
    uint8_t *rgb = av_malloc(size);
    if (!framebuffer || !rgb) {
        LOG_OOM();
        free(framebuffer);
        av_free(rgb);
        return false;
    }

    char *old_framebuffer = vs->screen->frameBuffer;
    rfbNewFramebuffer(vs->screen, framebuffer, width, height, 8, 3,
                      SC_VNC_BYTES_PER_PIXEL);
    free(old_framebuffer);

    av_free(vs->rgb);
    vs->rgb = rgb;

    LOGD("VNC framebuffer: %dx%d", width, height);
    return true;
}

// Copy the converted frame to the framebuffer, and mark the tiles which changed
static void
sc_vnc_update_framebuffer(struct sc_vnc_sink *vs) {
    int width = vs->screen->width;
    int height = vs->screen->height;
    size_t stride = (size_t) width * SC_VNC_BYTES_PER_PIXEL;
    uint8_t *framebuffer = (uint8_t *) vs->screen->frameBuffer;

    for (int y = 0; y < height; y += SC_VNC_TILE_SIZE) {
        int h = MIN(SC_VNC_TILE_SIZE, height - y);
        for (int x = 0; x < width; x += SC_VNC_TILE_SIZE) {
            int w = MIN(SC_VNC_TILE_SIZE, width - x);
            size_t len = (size_t) w * SC_VNC_BYTES_PER_PIXEL;
            size_t offset = y * stride + (size_t) x * SC_VNC_BYTES_PER_PIXEL;

            bool changed = false;
            for (int i = 0; i < h; ++i, offset += stride) {
                if (changed || memcmp(&framebuffer[offset], &vs->rgb[offset],
                                      len)) {
                    memcpy(&framebuffer[offset], &vs->rgb[offset], len);
                    changed = true;
                }
            }

            if (changed) {
                rfbMarkRectAsModified(vs->screen, x, y, x + w, y + h);
            }
        }
    }
}

static bool
sc_vnc_convert_frame(struct sc_vnc_sink *vs) {
    const AVFrame *frame = vs->frame;
    assert(frame->width == vs->screen->width);
    assert(frame->height == vs->screen->height);

    vs->sws_ctx = sws_getCachedContext(vs->sws_ctx,
                                       frame->width, frame->height,
                                       frame->format,
                                       frame->width, frame->height,
                                       AV_PIX_FMT_RGBA, SWS_FAST_BILINEAR,
                                       NULL, NULL, NULL);
    if (!vs->sws_ctx) {
        LOGE("Could not create VNC color conversion context");
        return false;
    }

    int colorspace = frame->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709
                                                          : SWS_CS_ITU601;
    int full_range = frame->color_range == AVCOL_RANGE_JPEG;
    sws_setColorspaceDetails(vs->sws_ctx, sws_getCoefficients(colorspace),
                             full_range, sws_getCoefficients(SWS_CS_DEFAULT),
                             1, 0, 1 << 16, 1 << 16);

    uint8_t *const data[] = {vs->rgb};
    const int linesize[] = {frame->width * SC_VNC_BYTES_PER_PIXEL};
    sws_scale(vs->sws_ctx, (const uint8_t *const *) frame->data,
              frame->linesize, 0, frame->height, data, linesize);

    sc_vnc_update_framebuffer(vs);
    return true;
}

static int
run_vnc_sink(void *data) {
    struct sc_vnc_sink *vs = data;

    // All the calls to libvncserver are made from this thread, so there is no
    // concurrent access to the framebuffer
    for (;;) {
        sc_mutex_lock(&vs->mutex);
        if (vs->stopped) {
            sc_mutex_unlock(&vs->mutex);
            break;
        }

        if (sc_frame_buffer_has_frame(&vs->fb)) {
            av_frame_unref(vs->frame);
            sc_frame_buffer_consume(&vs->fb, vs->frame);
            vs->must_convert = true;
        }
        sc_mutex_unlock(&vs->mutex);

        bool has_client = vs->screen->clientHead;

        if (vs->must_convert) {
            const AVFrame *frame = vs->frame;
            if (frame->width != vs->screen->width
                    || frame->height != vs->screen->height) {
                if (!sc_vnc_resize(vs, frame->width, frame->height)) {
                    goto error;
                }
            }

            // Do not waste CPU if nobody is watching
            if (has_client) {
                if (!sc_vnc_convert_frame(vs)) {
                    goto error;
                }
                vs->must_convert = false;
            }
        }

        rfbProcessEvents(vs->screen, has_client ? SC_VNC_POLL_US
                                                : SC_VNC_POLL_IDLE_US);
    }

    LOGD("VNC thread ended");
    return 0;

error:
    LOGE("VNC server stopped");
    // Reject further frames
    sc_mutex_lock(&vs->mutex);
    vs->stopped = true;
    sc_mutex_unlock(&vs->mutex);
    return 0;
}

static bool
sc_vnc_frame_sink_open(struct sc_frame_sink *sink, const AVCodecContext *ctx,
                       const struct sc_stream_session *session) {
    (void) sink;
    (void) ctx;
    (void) session;
    // The size and format are read from the frames
    return true;
}

static void
sc_vnc_frame_sink_close(struct sc_frame_sink *sink) {
    (void) sink;
}

static enum sc_sink_result
sc_vnc_frame_sink_push(struct sc_frame_sink *sink, const AVFrame *frame) {
    struct sc_vnc_sink *vs = DOWNCAST(sink);

    sc_mutex_lock(&vs->mutex);
    if (vs->stopped) {
        sc_mutex_unlock(&vs->mutex);
        return SC_SINK_STOPPED;
    }

    // If the previous frame has not been consumed, it is replaced
    bool ok = sc_frame_buffer_push(&vs->fb, frame);
    sc_mutex_unlock(&vs->mutex);

    return ok ? SC_SINK_OK : SC_SINK_KO;
}

static bool
sc_vnc_init_screen(struct sc_vnc_sink *vs, uint32_t host, uint16_t port) {
    rfbLog = sc_vnc_log_info;
    rfbErr = sc_vnc_log_error;

    rfbScreenInfo *screen =
        rfbGetScreen(NULL, NULL, SC_VNC_INITIAL_SIZE, SC_VNC_INITIAL_SIZE, 8, 3,
                     SC_VNC_BYTES_PER_PIXEL);
    if (!screen) {
        LOGE("Could not create VNC screen");
        return false;
    }

    screen->frameBuffer = calloc(SC_VNC_INITIAL_SIZE * SC_VNC_INITIAL_SIZE,
                                 SC_VNC_BYTES_PER_PIXEL);
    if (!screen->frameBuffer) {
        LOG_OOM();
        rfbScreenCleanup(screen);
        return false;
    }

    screen->screenData = vs;
    screen->desktopName = vs->desktop_name;
    screen->alwaysShared = true;
    screen->cursor = NULL; // the pointer is drawn by the client
    screen->deferUpdateTime = 0; // minimize latency
    screen->maxClientWait = SC_VNC_MAX_CLIENT_WAIT_MS;
    screen->newClientHook = sc_vnc_on_new_client;
    if (vs->passwords[0]) {
        screen->authPasswdData = vs->passwords;
        screen->authPasswdFirstViewOnly = 1; // the first one gives full access
        screen->passwordCheck = rfbCheckPasswordByList;
    }
    if (vs->controller) {
        screen->ptrAddEvent = sc_vnc_on_pointer;
    }

    screen->autoPort = false;
    screen->port = port;
    screen->listenInterface = htonl(host);
    // By default, libvncserver also listens on all the IPv6 interfaces
    screen->ipv6port = 0;

    rfbInitServer(screen);
    if (screen->listenSock == RFB_INVALID_SOCKET) {
        LOGE("Could not start VNC server on port %" PRIu16, port);
        free(screen->frameBuffer);
        rfbScreenCleanup(screen);
        return false;
    }

    vs->screen = screen;
    return true;
}

static void
sc_vnc_destroy_screen(struct sc_vnc_sink *vs) {
    rfbShutdownServer(vs->screen, true);
    free(vs->screen->frameBuffer);
    rfbScreenCleanup(vs->screen);
}

bool
sc_vnc_sink_init(struct sc_vnc_sink *vs, const char *desktop_name,
                 uint32_t host, uint16_t port, const char *password,
                 struct sc_controller *controller) {
    vs->controller = controller;
    vs->stopped = false;
    vs->sws_ctx = NULL;
    vs->rgb = NULL;
    vs->must_convert = false;
    vs->touch_client = NULL;

    vs->passwords[0] = NULL;
    vs->passwords[1] = NULL;

    vs->desktop_name = strdup(desktop_name);
    if (!vs->desktop_name) {
        LOG_OOM();
        return false;
    }

    if (password) {
        vs->passwords[0] = strdup(password);
        if (!vs->passwords[0]) {
            LOG_OOM();
            goto error_free_name;
        }
    }

    vs->frame = av_frame_alloc();
    if (!vs->frame) {
        LOG_OOM();
        goto error_free_name;
    }

    if (!sc_frame_buffer_init(&vs->fb)) {
        goto error_free_frame;
    }

    if (!sc_mutex_init(&vs->mutex)) {
        goto error_destroy_frame_buffer;
    }

    if (!sc_vnc_init_screen(vs, host, port)) {
        goto error_destroy_mutex;
    }

    if (!sc_thread_create(&vs->thread, run_vnc_sink, "scrcpy-vnc", vs)) {
        LOGE("Could not start VNC thread");
        goto error_destroy_screen;
    }

    static const struct sc_frame_sink_ops ops = {
        .open = sc_vnc_frame_sink_open,
        .close = sc_vnc_frame_sink_close,
        .push = sc_vnc_frame_sink_push,
    };

    vs->frame_sink.ops = &ops;

    LOGI("VNC server listening on %u.%u.%u.%u:%" PRIu16,
         (unsigned) (host >> 24), (unsigned) (host >> 16) & 0xFF,
         (unsigned) (host >> 8) & 0xFF, (unsigned) host & 0xFF, port);
    if (host >> 24 != 127) {
        if (password) {
            LOGW("The VNC connection is not encrypted, only use it on a "
                 "trusted network");
        } else {
            LOGW("The VNC server has no password: anyone who can reach this "
                 "port can %s the device (use --vnc-password)",
                 controller ? "control" : "view");
        }
    }

    return true;

error_destroy_screen:
    sc_vnc_destroy_screen(vs);
error_destroy_mutex:
    sc_mutex_destroy(&vs->mutex);
error_destroy_frame_buffer:
    sc_frame_buffer_destroy(&vs->fb);
error_free_frame:
    av_frame_free(&vs->frame);
error_free_name:
    free(vs->passwords[0]);
    free(vs->desktop_name);

    return false;
}

void
sc_vnc_sink_destroy(struct sc_vnc_sink *vs) {
    sc_mutex_lock(&vs->mutex);
    vs->stopped = true;
    sc_mutex_unlock(&vs->mutex);

    sc_thread_join(&vs->thread, NULL);

    sc_vnc_destroy_screen(vs);
    sws_freeContext(vs->sws_ctx);
    av_free(vs->rgb);
    av_frame_free(&vs->frame);
    sc_frame_buffer_destroy(&vs->fb);
    sc_mutex_destroy(&vs->mutex);
    free(vs->passwords[0]);
    free(vs->desktop_name);
}
