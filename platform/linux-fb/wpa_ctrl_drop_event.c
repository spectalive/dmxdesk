#include "wpa_ctrl_drop_event.h"
#include <unistd.h>
#include "wpa_ctrl_private.h"

void wpa_ctrl_drop_event(struct wpa_ctrl *c) {
    if (c->event_fd >= 0)
        close(c->event_fd);
    c->event_fd = -1;
    if (c->local_event[0])
        unlink(c->local_event);
    c->local_event[0] = '\0';
    c->attach_pending = 0;
}
