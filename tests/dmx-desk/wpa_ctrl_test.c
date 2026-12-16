// SOURCES: desk_wifi_request.c wpa_ctrl_dial.c wpa_ctrl_redial.c wpa_ctrl_reattach.c wpa_ctrl_transact.c wpa_ctrl.c wpa_ctrl_begin.c wpa_ctrl_request_fd.c wpa_ctrl_reply.c wpa_ctrl_abandon.c wpa_ctrl_request.c wpa_ctrl_event_fd.c wpa_ctrl_event.c wpa_ctrl_drop_event.c wpa_ctrl_close.c
// A fake wpa_supplicant on a unix datagram socket, serviced in the same
// process helper: it answers PING and STATUS, acknowledges ATTACH, and after SCAN
// pushes the scan-results event to whoever attached. No call may block
// longer than its timeout.
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "wpa_ctrl.h"
#include "desk_wifi_request.h"

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

struct fake {
    int fd;
    char path[108];
    struct sockaddr_un attached;
    int has_attached;
    int scans;
    struct sockaddr_un late;
    int has_late;
    int drop_status;
    int refuse_attach;
};

static void fake_open(struct fake *k) {
    memset(k, 0, sizeof *k);
    snprintf(k->path, sizeof k->path, "./output/dmxdesk-fake-wpa-%d", (int)getpid());
    unlink(k->path);
    k->fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    assert(k->fd >= 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, k->path);
    assert(bind(k->fd, (struct sockaddr *)&a, sizeof a) == 0);
}

// Answers every datagram waiting, like the daemon would; `silent` drops a
// command instead, to exercise the client's timeout.
static void fake_service(struct fake *k, const char *silent) {
    for (;;) {
        char cmd[256];
        struct sockaddr_un from;
        socklen_t flen = sizeof from;
        struct pollfd p = { .fd = k->fd, .events = POLLIN, .revents = 0 };
        if (poll(&p, 1, 5) <= 0)
            return;
        ssize_t n = recvfrom(k->fd, cmd, sizeof cmd - 1, 0, (struct sockaddr *)&from, &flen);
        if (n <= 0)
            return;
        cmd[n] = '\0';
        const char *reply = NULL;
        if (silent && strcmp(cmd, silent) == 0)
            continue;
        if (strcmp(cmd, "ATTACH") == 0 && k->refuse_attach > 0) {
            k->refuse_attach--;
            reply = "FAIL\n";
        } else if (strcmp(cmd, "ATTACH") == 0) {
            k->attached = from;
            k->has_attached = 1;
            reply = "OK\n";
        } else if (strcmp(cmd, "DETACH") == 0) {
            reply = "OK\n";
        } else if (strcmp(cmd, "LATE") == 0) {
            k->late = from;
            k->has_late = 1;
            continue;
        } else if (strcmp(cmd, "PING") == 0) {
            if (k->has_late) {
                sendto(k->fd, "STALE\n", 6, 0, (struct sockaddr *)&k->late, sizeof k->late);
                k->has_late = 0;
            }
            reply = "PONG\n";
        } else if (strcmp(cmd, "DROP_STATUS") == 0) {
            k->drop_status = 1;
            reply = "OK\n";
        } else if (strcmp(cmd, "STATUS") == 0) {
            if (k->drop_status) continue;
            reply = "bssid=00:00:5e:00:53:01\nfreq=2437\nssid=TestNet\nid=0\nwpa_state=COMPLETED\n"
                    "ip_address=192.168.1.71\n";
        } else if (strcmp(cmd, "SCAN") == 0) {
            k->scans++;
            reply = "OK\n";
            ssize_t sent = sendto(k->fd, reply, strlen(reply), 0, (struct sockaddr *)&from, flen);
        assert(sent >= 0 || errno != EMSGSIZE);
            if (k->has_attached) {
                const char *ev = "<3>CTRL-EVENT-SCAN-RESULTS ";
                sendto(k->fd, ev, strlen(ev), 0, (struct sockaddr *)&k->attached, sizeof k->attached);
            }
            continue;
        } else if (strcmp(cmd, "SCAN_RESULTS") == 0) {
            reply = "bssid / frequency / signal level / flags / ssid\n";
        } else if (strcmp(cmd, "BIG") == 0) {
            static char big[1024];
            memset(big, 'x', sizeof big - 1);
            big[sizeof big - 1] = '\0';
            reply = big;
        } else {
            reply = "FAIL\n";
        }
        ssize_t sent = sendto(k->fd, reply, strlen(reply), 0, (struct sockaddr *)&from, flen);
        assert(sent >= 0 || errno != EMSGSIZE);
    }
}

// The fake is serviced by a forked helper, so a request here is answered
// while this process waits in the client's own poll.
static int ask(struct wpa_ctrl *c, const char *cmd, char *buf, size_t cap) {
    return wpa_ctrl_request(c, cmd, buf, cap, 300);
}

// Asks for a scan and waits for its results event on the event socket: the
// only way to see that a daemon has this client attached.
static int scan_event(struct wpa_ctrl *c, char *buf, size_t cap) {
    if (wpa_ctrl_request(c, "SCAN", buf, cap, 300) != 3)
        return 0;
    for (int i = 0; i < 100; i++) {
        struct pollfd p = { .fd = wpa_ctrl_event_fd(c), .events = POLLIN, .revents = 0 };
        poll(&p, 1, 10);
        if (wpa_ctrl_event(c, buf, cap) == 1)
            return strcmp(buf, "CTRL-EVENT-SCAN-RESULTS") == 0;
    }
    return 0;
}

int main(void) {
    struct fake k;
    fake_open(&k);
    // The client's open ATTACHes and waits for OK: fork a helper that
    // services the fake while this process opens and asks.
    pid_t helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        alarm(30);
        for (;;)
            fake_service(&k, "SLOW");
        _exit(0);
    }
    struct wpa_ctrl *c = wpa_ctrl_open(k.path);
    assert(c);
    char buf[512];
    assert(ask(c, "PING", buf, sizeof buf) == 5 && strcmp(buf, "PONG\n") == 0);
    assert(ask(c, "STATUS", buf, sizeof buf) > 0 && strstr(buf, "ssid=TestNet"));
    // A command the daemon never answers times out in about its timeout.
    int64_t t0 = now_ms();
    assert(wpa_ctrl_request(c, "SLOW", buf, sizeof buf, 200) == -1);
    int64_t took = now_ms() - t0;
    assert(took >= 180 && took < 800);
    // A reply that would not fit is refused, not cut.
    char small[64];
    assert(wpa_ctrl_request(c, "BIG", small, sizeof small, 300) == -1);
    // A scan ends on the event, on the attached socket, with the prefix off.
    assert(wpa_ctrl_request(c, "SCAN", buf, sizeof buf, 300) == 3);
    int got = 0;
    for (int i = 0; i < 100 && !got; i++) {
        struct pollfd p = { .fd = wpa_ctrl_event_fd(c), .events = POLLIN, .revents = 0 };
        poll(&p, 1, 10);
        got = wpa_ctrl_event(c, buf, sizeof buf);
    }
    assert(got == 1 && strcmp(buf, "CTRL-EVENT-SCAN-RESULTS") == 0);
    assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    // Async replies, exclusive ownership, and transport isolation for late replies.
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 0);
    assert(wpa_ctrl_begin(c, "PING") == 0);
    assert(wpa_ctrl_begin(c, "STATUS") == -1);
    assert(ask(c, "STATUS", buf, sizeof buf) == -1);
    struct pollfd request = { .fd = wpa_ctrl_request_fd(c), .events = POLLIN };
    assert(poll(&request, 1, 300) == 1);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 1 && strcmp(buf, "PONG\n") == 0);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 0);
    assert(wpa_ctrl_begin(c, "LATE") == 0);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 0);
    wpa_ctrl_abandon(c);
    assert(wpa_ctrl_begin(c, "PING") == 0);
    request.fd = wpa_ctrl_request_fd(c);
    assert(poll(&request, 1, 300) == 1);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 1 && strcmp(buf, "PONG\n") == 0);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 0);
    assert(wpa_ctrl_begin(c, "BIG") == 0);
    assert(poll(&request, 1, 300) == 1);
    assert(wpa_ctrl_reply(c, small, sizeof small) == -1);
    assert(ask(c, "PING", buf, sizeof buf) == 5);
    // Card work queues behind a join and never consumes the join's reply.
    struct desk_wifi_request card = { .results_queued = 1, .scan_queued = 1 };
    assert(wpa_ctrl_begin(c, "PING") == 0);
    assert(desk_wifi_request_step(&card, c, 1000, 1, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_NONE && card.results_queued && card.scan_queued);
    assert(poll(&request, 1, 300) == 1);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 1 && strcmp(buf, "PONG\n") == 0);
    assert(desk_wifi_request_step(&card, c, 1000, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_RESULTS && card.scan_queued);
    assert(poll(&request, 1, 300) == 1);
    // A newly queued join waits for the already outstanding card request.
    assert(desk_wifi_request_step(&card, c, 1010, 1, 1, buf, sizeof buf) == DESK_WIFI_RESULTS);
    assert(card.result == 1 && strstr(buf, "bssid"));
    assert(desk_wifi_request_step(&card, c, 1020, 1, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_NONE && card.scan_queued);
    assert(desk_wifi_request_step(&card, c, 1020, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_SCAN);
    assert(poll(&request, 1, 300) == 1);
    assert(desk_wifi_request_step(&card, c, 1030, 0, 1, buf, sizeof buf) == DESK_WIFI_SCAN);
    assert(card.result == 1 && strcmp(buf, "OK\n") == 0);
    assert(desk_wifi_request_step(&card, c, 2000, 0, 0, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_NONE);
    assert(desk_wifi_request_step(&card, c, 2000, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_STATUS);
    assert(poll(&request, 1, 300) == 1);
    assert(desk_wifi_request_step(&card, c, 2010, 0, 1, buf, sizeof buf) == DESK_WIFI_STATUS);
    assert(card.result == 1 && strstr(buf, "wpa_state="));
    assert(desk_wifi_request_step(&card, c, 2999, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(card.pending == DESK_WIFI_NONE);
    // A reply already waiting wins over an advanced logical deadline.
    assert(desk_wifi_request_step(&card, c, 3000, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(poll(&request, 1, 300) == 1);
    assert(desk_wifi_request_step(&card, c, 3600, 0, 1, buf, sizeof buf) == DESK_WIFI_STATUS);
    assert(card.result == 1 && strstr(buf, "wpa_state="));
    // Advancing the test clock cannot suppress a real reply. Arm the fake
    // and wait for its acknowledgement before testing an absent response.
    assert(ask(c, "DROP_STATUS", buf, sizeof buf) == 3);
    assert(desk_wifi_request_step(&card, c, 4000, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    assert(desk_wifi_request_step(&card, c, 4600, 0, 1, buf, sizeof buf) == DESK_WIFI_STATUS);
    assert(card.result == -1 && card.pending == DESK_WIFI_NONE);
    card.scan_queued = 1;
    assert(desk_wifi_request_step(&card, c, 4610, 0, 1, buf, sizeof buf) == DESK_WIFI_NONE);
    request.fd = wpa_ctrl_request_fd(c);
    assert(poll(&request, 1, 300) == 1);
    assert(desk_wifi_request_step(&card, c, 4620, 0, 1, buf, sizeof buf) == DESK_WIFI_SCAN);
    assert(card.result == 1 && strcmp(buf, "OK\n") == 0);
    // The card's scans above queued their results events; read them now, so
    // an event after the restart can only come from the new daemon.
    for (int i = 0; i < 20; i++) {
        struct pollfd p = { .fd = wpa_ctrl_event_fd(c), .events = POLLIN, .revents = 0 };
        poll(&p, 1, 10);
        while (wpa_ctrl_event(c, buf, sizeof buf) == 1)
            ;
    }
    // The daemon restarting (2026-10-19): an abandon while it is gone cannot
    // redial, and the next request dials again instead of finding the
    // channel dead for the rest of the run. While it is still gone, a
    // request makes one attempt and fails at once rather than waiting.
    // The card's scans above left their events queued; drain them so only
    // the new daemon's events count below.
    while (wpa_ctrl_event(c, buf, sizeof buf) == 1)
        ;
    kill(helper, 9);
    waitpid(helper, NULL, 0);
    close(k.fd);
    unlink(k.path);
    wpa_ctrl_abandon(c);
    assert(wpa_ctrl_request_fd(c) < 0);
    t0 = now_ms();
    assert(wpa_ctrl_begin(c, "PING") == -1);
    assert(wpa_ctrl_request(c, "PING", buf, sizeof buf, 300) == -1);
    assert(wpa_ctrl_request_fd(c) < 0 && now_ms() - t0 < 100);
    fake_open(&k);
    helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        alarm(30);
        for (;;)
            fake_service(&k, NULL);
        _exit(0);
    }
    assert(wpa_ctrl_begin(c, "PING") == 0);
    request.fd = wpa_ctrl_request_fd(c);
    assert(request.fd >= 0 && poll(&request, 1, 300) == 1);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 1 && strcmp(buf, "PONG\n") == 0);
    assert(ask(c, "PING", buf, sizeof buf) == 5 && strcmp(buf, "PONG\n") == 0);
    // The new daemon never saw our ATTACH (2026-10-19 review, fixed
    // 2026-11-02): the request that redialled also dials and attaches the
    // event socket, or a scan's results never arrive again.
    assert(scan_event(c, buf, sizeof buf));
    assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    // The daemon restarting while nothing is pending (2026-10-19 review): no
    // abandon runs, so the socket is still connected to the dead peer and
    // its send fails. The begin that meets that failure redials once and
    // the request goes through to the new daemon.
    kill(helper, 9);
    waitpid(helper, NULL, 0);
    close(k.fd);
    unlink(k.path);
    fake_open(&k);
    helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        alarm(30);
        for (;;)
            fake_service(&k, NULL);
        _exit(0);
    }
    assert(wpa_ctrl_begin(c, "PING") == 0);
    request.fd = wpa_ctrl_request_fd(c);
    assert(request.fd >= 0 && poll(&request, 1, 300) == 1);
    assert(wpa_ctrl_reply(c, buf, sizeof buf) == 1 && strcmp(buf, "PONG\n") == 0);
    assert(ask(c, "PING", buf, sizeof buf) == 5 && strcmp(buf, "PONG\n") == 0);
    assert(scan_event(c, buf, sizeof buf));
    assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    // The daemon restarting while a request is pending (2026-11-02): the
    // caller abandons it at its deadline, the abandon's dial reaches the new
    // daemon at once, and no later send fails, so only the abandon can tell
    // the new daemon to send us events. LATE is never answered.
    assert(wpa_ctrl_begin(c, "LATE") == 0);
    kill(helper, 9);
    waitpid(helper, NULL, 0);
    close(k.fd);
    unlink(k.path);
    fake_open(&k);
    helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        alarm(30);
        for (;;)
            fake_service(&k, NULL);
        _exit(0);
    }
    wpa_ctrl_abandon(c);
    assert(wpa_ctrl_request_fd(c) >= 0);
    assert(scan_event(c, buf, sizeof buf));
    assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    // An abandon against a daemon that never went away attaches again and
    // still gets one event per scan: nothing arrives on the old socket.
    // (This fake keeps one attachment, so it cannot show the DETACH.)
    assert(wpa_ctrl_begin(c, "LATE") == 0);
    wpa_ctrl_abandon(c);
    assert(scan_event(c, buf, sizeof buf));
    for (int i = 0; i < 20; i++) {
        struct pollfd p = { .fd = wpa_ctrl_event_fd(c), .events = POLLIN, .revents = 0 };
        poll(&p, 1, 10);
        assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    }
    // A restarted daemon that refuses the re-attach (2026-11-01 review): the
    // refused event socket is dropped rather than kept deaf, and the next
    // request, which succeeds, attaches a fresh one that hears the scan.
    kill(helper, 9);
    waitpid(helper, NULL, 0);
    close(k.fd);
    unlink(k.path);
    fake_open(&k);
    k.refuse_attach = 1;
    helper = fork();
    assert(helper >= 0);
    if (helper == 0) {
        alarm(30);
        for (;;)
            fake_service(&k, NULL);
        _exit(0);
    }
    assert(ask(c, "PING", buf, sizeof buf) == 5 && strcmp(buf, "PONG\n") == 0);
    assert(wpa_ctrl_event_fd(c) >= 0);
    for (int i = 0; i < 100 && wpa_ctrl_event_fd(c) >= 0; i++) {
        struct pollfd p = { .fd = wpa_ctrl_event_fd(c), .events = POLLIN, .revents = 0 };
        poll(&p, 1, 10);
        assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    }
    assert(wpa_ctrl_event_fd(c) < 0);
    assert(ask(c, "PING", buf, sizeof buf) == 5 && strcmp(buf, "PONG\n") == 0);
    assert(wpa_ctrl_event_fd(c) >= 0);
    assert(scan_event(c, buf, sizeof buf));
    assert(wpa_ctrl_event(c, buf, sizeof buf) == 0);
    wpa_ctrl_close(c);
    kill(helper, 9);
    waitpid(helper, NULL, 0);
    close(k.fd);
    unlink(k.path);
    printf("wpa_ctrl ok\n");
    return 0;
}
