#ifndef SC_VNC_SINK_H
#define SC_VNC_SINK_H

#include "common.h"

#include <stdbool.h>
#include <stdint.h>
#ifdef _WIN32
// rfb/rfb.h expects WIN32 to be defined, which is done by this header
# include <winsock2.h>
#endif
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
#include <rfb/rfb.h>

#include "controller.h"
#include "frame_buffer.h"
#include "trait/frame_sink.h"
#include "util/thread.h"

struct sc_vnc_sink {
    struct sc_frame_sink frame_sink; // frame sink trait

    struct sc_controller *controller; // NULL if control is disabled

    sc_thread thread;
    sc_mutex mutex;
    struct sc_frame_buffer fb; // protected by the mutex
    bool stopped; // protected by the mutex

    // The fields below are only used from the VNC thread (once started)

    char *desktop_name;
    char *passwords[2]; // NULL-terminated list
    rfbScreenInfo *screen;
    struct SwsContext *sws_ctx;
    AVFrame *frame; // the last frame received
    uint8_t *rgb; // the last frame converted, same size as the framebuffer
    bool must_convert; // the last frame has not been converted yet

    rfbClientRec *touch_client; // the client currently "touching" the screen
    struct sc_position touch_position;
};

/**
 * Start a VNC server listening on host:port (host is in host byte order)
 *
 * If password is not NULL, it is required to connect.
 *
 * The controller may be NULL, in that case the clients are view-only.
 */
bool
sc_vnc_sink_init(struct sc_vnc_sink *vs, const char *desktop_name,
                 uint32_t host, uint16_t port, const char *password,
                 struct sc_controller *controller);

void
sc_vnc_sink_destroy(struct sc_vnc_sink *vs);

#endif
