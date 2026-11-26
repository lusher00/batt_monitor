/* What the voice says, and how often.
 *
 * The alarm's whole value is that it speaks at the right moments: too eager
 * and it gets ignored, too quiet and the pack dies unannounced. So this runs
 * the real speak_policy() against a real unix socket standing in for
 * robot-link, and checks the transcript.
 *
 *   make test
 */
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define main batt_monitor_program_main
#include "../batt_monitor.c"
#undef main

#define SOCK_PATH "/tmp/batt_speak_test.sock"

static int listen_fd = -1;

/* Every line the fake robot-link received, in order. */
static char heard[16][256];
static int heard_n;

static void fake_link_up(void)
{
    unlink(SOCK_PATH);
    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(listen_fd >= 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCK_PATH);
    assert(bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listen_fd, 4) == 0);
}

static void fake_link_down(void)
{
    if (listen_fd >= 0)
        close(listen_fd);
    listen_fd = -1;
    unlink(SOCK_PATH);
}

/* Accept whatever the monitor sent since the last drain, answer each the way
 * the daemon does, and record it. */
static void drain(void)
{
    struct timeval tv = { .tv_sec = 0, .tv_usec = 50000 };
    for (;;) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(listen_fd, &r);
        struct timeval t = tv;
        if (select(listen_fd + 1, &r, NULL, NULL, &t) <= 0)
            return;
        int fd = accept(listen_fd, NULL, NULL);
        if (fd < 0)
            return;
        char buf[256] = {0};
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        if (n > 0 && heard_n < 16)
            snprintf(heard[heard_n++], sizeof(heard[0]), "%s", buf);
        const char *ok = "{\"ok\":true}\n";
        (void)!write(fd, ok, strlen(ok));
        close(fd);
    }
}

static void reset(void)
{
    cfg.speak_enabled = 1;
    snprintf(cfg.speak_socket, sizeof(cfg.speak_socket), "%s", SOCK_PATH);
    cfg.v_warning = 10.5f;
    cfg.v_low = 9.9f;
    cfg.v_critical = 9.6f;
    snprintf(spoken_level, sizeof(spoken_level), "ok");
    spoken_at = 0;
    heard_n = 0;
}

static int said(int i, const char *needle)
{
    return i < heard_n && strstr(heard[i], needle) != NULL;
}

int main(void)
{
    /* The FAKE daemon writes its acknowledgement after the monitor has given
     * up waiting and closed, which earns this process an EPIPE. That is the
     * stub's problem, not the monitor's — the monitor itself sends with
     * MSG_NOSIGNAL precisely so a daemon vanishing mid-write cannot kill it.
     */
    signal(SIGPIPE, SIG_IGN);
    fake_link_up();

    /* Entering each level announces it, once. */
    reset();
    speak_policy(10.4f, "warning");
    speak_policy(10.4f, "warning");
    speak_policy(10.3f, "warning");
    drain();
    assert(heard_n == 1);
    assert(said(0, "Battery warning"));
    assert(said(0, "10.4 volts"));

    /* Low repeats, but not every sample: the interval governs. */
    reset();
    speak_policy(9.8f, "low");
    speak_policy(9.8f, "low");
    drain();
    assert(heard_n == 1);
    spoken_at -= LOW_REPEAT_S;          /* time passes */
    speak_policy(9.7f, "low");
    drain();
    assert(heard_n == 2);
    assert(said(1, "Battery low"));

    /* Critical repeats faster than low. */
    reset();
    speak_policy(9.5f, "critical");
    drain();
    spoken_at -= CRIT_REPEAT_S;
    speak_policy(9.5f, "critical");
    drain();
    assert(heard_n == 2);
    assert(said(0, "Battery critical"));
    assert(said(1, "Shutting down"));

    /* A pack swap is acknowledged out loud — silence could also mean the
     * monitor died. */
    reset();
    speak_policy(9.8f, "low");
    drain();
    speak_policy(12.4f, "ok");
    drain();
    assert(heard_n == 2);
    assert(said(1, "Battery recovered"));
    /* ...and then it shuts up. */
    speak_policy(12.4f, "ok");
    speak_policy(12.4f, "ok");
    drain();
    assert(heard_n == 2);

    /* With the Pi off there is nobody to tell. The monitor must not wedge,
     * and must still announce the transition once the link comes back. */
    reset();
    fake_link_down();
    speak_policy(9.8f, "low");          /* no socket: fails, stays unspoken */
    fake_link_up();
    speak_policy(9.8f, "low");          /* same level, still unannounced */
    drain();
    assert(heard_n == 1);
    assert(said(0, "Battery low"));

    /* --speak off means silence. */
    reset();
    cfg.speak_enabled = 0;
    speak_policy(9.5f, "critical");
    drain();
    assert(heard_n == 0);

    fake_link_down();
    puts("battery spoken alarm tests passed");
    return 0;
}
