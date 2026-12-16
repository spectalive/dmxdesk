#ifndef WPA_CTRL_DROP_EVENT_H
#define WPA_CTRL_DROP_EVENT_H

struct wpa_ctrl;

// Closes the event socket and removes its local address, leaving event_fd
// at -1 so the next request's redial attaches a fresh one.
void wpa_ctrl_drop_event(struct wpa_ctrl *c);

#endif
