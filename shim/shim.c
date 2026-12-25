#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>

#include "protocol.h"

#define INTERPOSE(repl, orig)                                          \
    __attribute__((used)) static const struct {                        \
        const void *r, *o;                                             \
    } ip_##orig __attribute__((section("__DATA,__interpose"))) = {     \
        (const void *)(uintptr_t)&repl, (const void *)(uintptr_t)&orig \
    }

typedef struct SDL_Window SDL_Window;
typedef struct SDL_Joystick SDL_Joystick;
typedef union {
    uint32_t type;
    struct {
        uint32_t type, timestamp, windowID;
        uint8_t event;
    } window;
    uint8_t raw[56];
} SDL_Event;
typedef struct {
    uint16_t version, type, naxes, nbuttons, nhats, vendor_id, product_id, padding;
    uint32_t button_mask, axis_mask;
    const char *name;
    void *userdata, *update, *set_player_index, *rumble, *rumble_triggers, *set_led, *send_effect;
} SDL_VirtualJoystickDesc;

extern int SDL_Init(uint32_t);
extern uint32_t SDL_WasInit(uint32_t);
extern int SDL_SetHint(const char *, const char *);
extern SDL_Window *SDL_CreateWindow(const char *, int, int, int, int, uint32_t);
extern uint32_t SDL_GetWindowFlags(SDL_Window *);
extern int SDL_SetWindowFullscreen(SDL_Window *, uint32_t);
extern void SDL_SetWindowGrab(SDL_Window *, int);
extern int SDL_SetRelativeMouseMode(int);
extern int SDL_ShowCursor(int);
extern int SDL_ShowSimpleMessageBox(uint32_t, const char *, const char *, SDL_Window *);
extern int SDL_GL_SetSwapInterval(int);
extern void SDL_GL_SwapWindow(SDL_Window *);
extern void SDL_GL_GetDrawableSize(SDL_Window *, int *, int *);
extern int SDL_PollEvent(SDL_Event *);
extern int SDL_JoystickAttachVirtualEx(const SDL_VirtualJoystickDesc *);
extern SDL_Joystick *SDL_JoystickOpen(int);
extern int SDL_JoystickSetVirtualAxis(SDL_Joystick *, int, int16_t);
extern int SDL_JoystickSetVirtualButton(SDL_Joystick *, int, uint8_t);
extern const char *SDL_GetError(void);
extern uint32_t SDL_GetWindowID(SDL_Window *);
extern uint32_t SDL_GetMouseState(int *, int *);
extern int SDL_PushEvent(SDL_Event *);
extern void *SteamInternal_FindOrCreateUserInterface(int, const char *);

enum {
    SDL_INIT_JOYSTICK = 0x200,
    SDL_INIT_GAMECONTROLLER = 0x2000,
    SDL_WINDOW_SHOWN = 0x4,
    SDL_WINDOW_HIDDEN = 0x8,
    SDL_WINDOW_MINIMIZED = 0x40,
    SDL_WINDOW_INPUT_FOCUS = 0x200,
    SDL_WINDOW_MOUSE_FOCUS = 0x400,
    SDL_WINDOWEVENT = 0x200,
    TICK_NS = 16666667,
};

static FILE *g_log;
static char g_dir[512];
static int g_sync, g_hidden, g_vtime, g_npads = 1;
static int g_sock = -1, g_tried_connect;
static int g_skipdraw;
static int g_hold;
static uint8_t *g_map;
static size_t g_map_len;
static uint32_t g_map_w, g_map_h, g_slot;
static uint64_t g_frame;
static SDL_Joystick *g_pads[CC_MAX_PADS];
static int g_pads_ready;
static uintptr_t g_text_lo, g_text_hi;
static mach_timebase_info_data_t g_tb;
static uint64_t g_real_base;
static _Atomic int64_t g_virt_extra;
static _Atomic int g_virt_on;

static void logf_(const char *fmt, ...) {
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static int env_int(const char *k, int d) {
    const char *v = getenv(k);
    return v ? atoi(v) : d;
}

__attribute__((constructor)) static void shim_init(void) {
    const char *d = getenv("CCRL_DIR");
    if (!d) return;
    snprintf(g_dir, sizeof g_dir, "%s", d);
    char p[600];
    snprintf(p, sizeof p, "%s/shim.log", g_dir);
    g_log = fopen(p, "a");
    g_sync = env_int("CCRL_SYNC", 1);
    g_hidden = env_int("CCRL_HIDDEN", 1);
    g_vtime = env_int("CCRL_VTIME", g_sync);
    g_npads = env_int("CCRL_PADS", 1);
    g_skipdraw = env_int("CCRL_SKIPDRAW", 1);
    if (g_npads > CC_MAX_PADS) g_npads = CC_MAX_PADS;
    unsigned long sz = 0;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(0);
    uint8_t *t = getsegmentdata(mh, "__TEXT", &sz);
    g_text_lo = (uintptr_t)t;
    g_text_hi = g_text_lo + sz;
    mach_timebase_info(&g_tb);
    logf_("shim up pid=%d sync=%d hidden=%d vtime=%d pads=%d", getpid(), g_sync, g_hidden, g_vtime, g_npads);
}

static uint64_t real_ns(void) { return mach_absolute_time() * g_tb.numer / g_tb.denom; }

static int from_game(void *ra) { return (uintptr_t)ra >= g_text_lo && (uintptr_t)ra < g_text_hi; }

static int64_t virt_offset(void) {
    if (!atomic_load(&g_virt_on)) return 0;
    int64_t extra = atomic_fetch_add(&g_virt_extra, 1000) + 1000;
    return extra - (int64_t)(real_ns() - g_real_base);
}

static uint64_t my_mach_absolute_time(void) {
    uint64_t r = mach_absolute_time();
    if (!from_game(__builtin_return_address(0))) return r;
    return r + virt_offset() * (int64_t)g_tb.denom / (int64_t)g_tb.numer;
}
INTERPOSE(my_mach_absolute_time, mach_absolute_time);

static int my_clock_gettime(clockid_t id, struct timespec *ts) {
    int rc = clock_gettime(id, ts);
    if (rc || !from_game(__builtin_return_address(0))) return rc;
    int64_t ns = (int64_t)ts->tv_sec * 1000000000LL + ts->tv_nsec + virt_offset();
    ts->tv_sec = ns / 1000000000LL;
    ts->tv_nsec = ns % 1000000000LL;
    return 0;
}
INTERPOSE(my_clock_gettime, clock_gettime);

static int my_gettimeofday(struct timeval *tv, void *tz) {
    int rc = gettimeofday(tv, tz);
    if (rc || !tv || !from_game(__builtin_return_address(0))) return rc;
    int64_t us = (int64_t)tv->tv_sec * 1000000LL + tv->tv_usec + virt_offset() / 1000;
    tv->tv_sec = us / 1000000LL;
    tv->tv_usec = (int)(us % 1000000LL);
    return 0;
}
INTERPOSE(my_gettimeofday, gettimeofday);

static int my_usleep(useconds_t us) {
    if (atomic_load(&g_virt_on) && pthread_main_np() && from_game(__builtin_return_address(0))) {
        atomic_fetch_add(&g_virt_extra, (int64_t)us * 1000);
        return 0;
    }
    return usleep(us);
}
INTERPOSE(my_usleep, usleep);

static const char *redirect(const char *path, char *buf, size_t n) {
    static const char *names[] = {"settings.ini", "cc_save.dat", "cc_save.dat.bak", "ccpbp_config.dat", "imgui.ini"};
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(base, names[i])) {
            snprintf(buf, n, "%s/save/%s", g_dir, base);
            return buf;
        }
    return path;
}

static FILE *my_fopen(const char *path, const char *mode) {
    if (!g_dir[0] || !path || !from_game(__builtin_return_address(0))) return fopen(path, mode);
    char buf[700];
    const char *p = redirect(path, buf, sizeof buf);
    if (p != path || strpbrk(mode, "wa+")) logf_("fopen %s [%s] -> %s", path, mode, p);
    return fopen(p, mode);
}
INTERPOSE(my_fopen, fopen);

static void save_path(const char *name, char *buf, size_t n) {
    const char *base = strrchr(name, '/');
    snprintf(buf, n, "%s/save/%s", g_dir, base ? base + 1 : name);
}

static uint8_t rs_write(void *self, const char *name, const void *data, int32_t len) {
    char p[700];
    save_path(name, p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (!f) return 0;
    fwrite(data, 1, (size_t)len, f);
    fclose(f);
    logf_("cloud write %s (%d bytes) kept local", name, len);
    return 1;
}
static int32_t rs_read(void *self, const char *name, void *data, int32_t len) {
    char p[700];
    save_path(name, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    int32_t got = (int32_t)fread(data, 1, (size_t)len, f);
    fclose(f);
    return got;
}
static uint64_t rs_async_blocked(void *self) {
    logf_("cloud async call blocked");
    return 0;
}
static uint8_t rs_delete(void *self, const char *name) {
    char p[700];
    save_path(name, p, sizeof p);
    return unlink(p) == 0;
}
static uint8_t rs_exists(void *self, const char *name) {
    char p[700];
    save_path(name, p, sizeof p);
    return access(p, R_OK) == 0;
}
static int32_t rs_size(void *self, const char *name) {
    char p[700];
    struct stat st;
    save_path(name, p, sizeof p);
    return stat(p, &st) ? 0 : (int32_t)st.st_size;
}
static int64_t rs_time(void *self, const char *name) {
    char p[700];
    struct stat st;
    save_path(name, p, sizeof p);
    return stat(p, &st) ? 0 : (int64_t)st.st_mtime;
}
static uint8_t stat_ok(void *self) { return 1; }

static void patch_vtable(void *obj, const int *idx, void *const *fn, int n) {
    enum { SLOTS = 64 };
    void **copy = malloc(SLOTS * sizeof(void *));
    memcpy(copy, *(void ***)obj, SLOTS * sizeof(void *));
    for (int i = 0; i < n; i++) copy[idx[i]] = fn[i];
    *(void ***)obj = copy;
}

static void *my_find_iface(int user, const char *ver) {
    void *obj = SteamInternal_FindOrCreateUserInterface(user, ver);
    if (!g_dir[0] || !obj || !ver) return obj;
    static int did_rs, did_us;
    if (!did_rs && !strcmp(ver, "STEAMREMOTESTORAGE_INTERFACE_VERSION016")) {
        static const int idx[] = {0, 1, 2, 3, 5, 6, 9, 13, 14, 15, 16};
        static void *const fn[] = {rs_write, rs_read, rs_async_blocked, rs_async_blocked, rs_delete, rs_delete,
                                   rs_async_blocked, rs_exists, rs_exists, rs_size, rs_time};
        patch_vtable(obj, idx, fn, 11);
        did_rs = 1;
        logf_("cloud storage sandboxed");
    } else if (!did_us && !strcmp(ver, "STEAMUSERSTATS_INTERFACE_VERSION012")) {
        static const int idx[] = {3, 4, 5, 7, 10};
        static void *const fn[] = {stat_ok, stat_ok, stat_ok, stat_ok, stat_ok};
        patch_vtable(obj, idx, fn, 5);
        did_us = 1;
        logf_("stats and achievements blocked");
    }
    return obj;
}
INTERPOSE(my_find_iface, SteamInternal_FindOrCreateUserInterface);

static void make_pads(void) {
    if (g_pads_ready || !g_dir[0] || !(SDL_WasInit(0) & SDL_INIT_JOYSTICK)) return;
    g_pads_ready = 1;
    for (int i = 0; i < g_npads; i++) {
        char name[32];
        snprintf(name, sizeof name, "ccrl pad %d", i);
        SDL_VirtualJoystickDesc d = {0};
        d.version = 1;
        d.type = 1;
        d.naxes = 6;
        d.nbuttons = 15;
        d.vendor_id = 0xCC00;
        d.product_id = 0x0001;
        d.name = name;
        int dev = SDL_JoystickAttachVirtualEx(&d);
        g_pads[i] = dev < 0 ? NULL : SDL_JoystickOpen(dev);
        logf_("virtual pad %d: device %d handle %p %s", i, dev, (void *)g_pads[i], g_pads[i] ? "" : SDL_GetError());
        if (g_pads[i]) {
            SDL_JoystickSetVirtualAxis(g_pads[i], 4, -32768);
            SDL_JoystickSetVirtualAxis(g_pads[i], 5, -32768);
        }
    }
}

static int my_SDL_Init(uint32_t flags) {
    SDL_SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    int rc = SDL_Init(flags);
    logf_("SDL_Init(0x%x) = %d", flags, rc);
    make_pads();
    return rc;
}
INTERPOSE(my_SDL_Init, SDL_Init);

static int my_SDL_SetHint(const char *k, const char *v) {
    logf_("game hint %s=%s", k, v);
    if (g_dir[0] && !strcmp(k, "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS")) v = "1";
    return SDL_SetHint(k, v);
}
INTERPOSE(my_SDL_SetHint, SDL_SetHint);

static SDL_Window *my_SDL_CreateWindow(const char *t, int x, int y, int w, int h, uint32_t flags) {
    logf_("window %dx%d flags=0x%x", w, h, flags);
    if (g_dir[0] && g_hidden) flags = (flags | SDL_WINDOW_HIDDEN) & ~(uint32_t)SDL_WINDOW_SHOWN & ~1u & ~0x1000u;
    return SDL_CreateWindow(t, x, y, w, h, flags);
}
INTERPOSE(my_SDL_CreateWindow, SDL_CreateWindow);

static uint32_t my_SDL_GetWindowFlags(SDL_Window *w) {
    uint32_t f = SDL_GetWindowFlags(w);
    if (g_dir[0] && g_hidden)
        f = (f | SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_MOUSE_FOCUS) &
            ~(uint32_t)(SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED);
    return f;
}
INTERPOSE(my_SDL_GetWindowFlags, SDL_GetWindowFlags);

static int my_SDL_SetWindowFullscreen(SDL_Window *w, uint32_t f) {
    return g_dir[0] && g_hidden ? 0 : SDL_SetWindowFullscreen(w, f);
}
INTERPOSE(my_SDL_SetWindowFullscreen, SDL_SetWindowFullscreen);

static void my_SDL_SetWindowGrab(SDL_Window *w, int on) {
    if (!(g_dir[0] && g_hidden)) SDL_SetWindowGrab(w, on);
}
INTERPOSE(my_SDL_SetWindowGrab, SDL_SetWindowGrab);

static int my_SDL_SetRelativeMouseMode(int on) { return g_dir[0] && g_hidden ? 0 : SDL_SetRelativeMouseMode(on); }
INTERPOSE(my_SDL_SetRelativeMouseMode, SDL_SetRelativeMouseMode);

static int my_SDL_ShowCursor(int t) { return g_dir[0] && g_hidden ? 1 : SDL_ShowCursor(t); }
INTERPOSE(my_SDL_ShowCursor, SDL_ShowCursor);

static int my_SDL_ShowSimpleMessageBox(uint32_t f, const char *title, const char *msg, SDL_Window *w) {
    logf_("message box: %s: %s", title ? title : "", msg ? msg : "");
    return g_dir[0] && g_hidden ? 0 : SDL_ShowSimpleMessageBox(f, title, msg, w);
}
INTERPOSE(my_SDL_ShowSimpleMessageBox, SDL_ShowSimpleMessageBox);

static int my_SDL_GL_SetSwapInterval(int i) { return SDL_GL_SetSwapInterval(g_dir[0] && g_sync ? 0 : i); }
INTERPOSE(my_SDL_GL_SetSwapInterval, SDL_GL_SetSwapInterval);

static int my_SDL_PollEvent(SDL_Event *e) {
    for (;;) {
        int rc = SDL_PollEvent(e);
        if (!rc || !e || !(g_dir[0] && g_hidden)) return rc;
        if (e->type == SDL_WINDOWEVENT && (e->window.event == 2 || e->window.event == 7 || e->window.event == 13))
            continue;
        if (e->type >= 0x300 && e->type < 0x500) continue;
        return rc;
    }
}
INTERPOSE(my_SDL_PollEvent, SDL_PollEvent);

static uint32_t my_SDL_GetMouseState(int *x, int *y) {
    if (!(g_dir[0] && g_hidden)) return SDL_GetMouseState(x, y);
    if (x) *x = 0;
    if (y) *y = 0;
    return 0;
}
INTERPOSE(my_SDL_GetMouseState, SDL_GetMouseState);

static void private_sem_name(const char *name, char *buf, size_t n) { snprintf(buf, n, "%.18s.%d", name, getpid()); }

static sem_t *my_sem_open(const char *name, int oflag, ...) {
    va_list ap;
    va_start(ap, oflag);
    mode_t mode = (mode_t)va_arg(ap, int);
    unsigned value = va_arg(ap, unsigned);
    va_end(ap);
    char buf[64];
    if (g_dir[0]) {
        private_sem_name(name, buf, sizeof buf);
        static int n;
        if (n++ < 8) logf_("semaphore %s -> %s", name, buf);
        name = buf;
    }
    return sem_open(name, oflag, mode, value);
}
INTERPOSE(my_sem_open, sem_open);

static int my_sem_unlink(const char *name) {
    char buf[64];
    if (g_dir[0]) {
        private_sem_name(name, buf, sizeof buf);
        name = buf;
    }
    return sem_unlink(name);
}
INTERPOSE(my_sem_unlink, sem_unlink);

static int skip_draw(void) { return g_skipdraw && g_sync && g_sock >= 0 && g_hold > 1; }

static void my_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (!skip_draw()) glDrawArrays(mode, first, count);
}
INTERPOSE(my_glDrawArrays, glDrawArrays);

static void my_glClear(GLbitfield mask) {
    if (!skip_draw()) glClear(mask);
}
INTERPOSE(my_glClear, glClear);

static void try_connect(void) {
    g_tried_connect = 1;
    struct sockaddr_un a = {0};
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/ctl.sock", g_dir);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(s, (struct sockaddr *)&a, sizeof a)) {
        logf_("no controller at %s (%s), running free", a.sun_path, strerror(errno));
        close(s);
        return;
    }
    int big = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    g_sock = s;
    logf_("controller connected");
}

static int ensure_map(uint32_t w, uint32_t h) {
    if (g_map && w == g_map_w && h == g_map_h) return 1;
    if (g_map) munmap(g_map, g_map_len);
    char p[600];
    snprintf(p, sizeof p, "%s/frame.bin", g_dir);
    int fd = open(p, O_RDWR | O_CREAT, 0600);
    g_map_len = (size_t)w * h * 4 * 2;
    if (fd < 0 || ftruncate(fd, (off_t)g_map_len)) return 0;
    g_map = mmap(NULL, g_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (g_map == MAP_FAILED) {
        g_map = NULL;
        return 0;
    }
    g_map_w = w;
    g_map_h = h;
    logf_("frame buffer %ux%u", w, h);
    return 1;
}

static int capture(SDL_Window *win) {
    int w = 0, h = 0;
    SDL_GL_GetDrawableSize(win, &w, &h);
    if (w <= 0 || h <= 0 || !ensure_map((uint32_t)w, (uint32_t)h)) return 0;
    GLint fb = 0, pbo = 0, align = 4, rowlen = 0, rb = GL_BACK;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &fb);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pbo);
    glGetIntegerv(GL_PACK_ALIGNMENT, &align);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &rowlen);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glGetIntegerv(GL_READ_BUFFER, &rb);
    glReadBuffer(GL_BACK);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    g_slot ^= 1;
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, g_map + (size_t)g_slot * w * h * 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, rowlen);
    glPixelStorei(GL_PACK_ALIGNMENT, align);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pbo);
    glReadBuffer((GLenum)rb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fb);
    while (glGetError() != GL_NO_ERROR) {}
    return 1;
}

static void apply(const struct cc_act *a) {
    for (int i = 0; i < g_npads; i++) {
        if (!g_pads[i]) continue;
        for (int ax = 0; ax < 6; ax++) SDL_JoystickSetVirtualAxis(g_pads[i], ax, a->pads[i].axes[ax]);
        for (int b = 0; b < 15; b++) SDL_JoystickSetVirtualButton(g_pads[i], b, (a->pads[i].buttons >> b) & 1);
    }
}

static int recv_all(void *buf, size_t n, int flags) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = recv(g_sock, (char *)buf + got, n - got, got ? 0 : flags);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && !got) return 0;
        return -1;
    }
    return 1;
}

static void bye(const char *why) {
    logf_("exit: %s", why);
    _exit(0);
}

static void handle(const struct cc_act *a) {
    if (a->magic != CC_MAGIC) bye("bad message");
    if (a->cmd == CC_CMD_QUIT) bye("controller asked");
    apply(a);
    g_hold = a->repeat ? (int)a->repeat : 1;
}

static void exchange(SDL_Window *win) {
    struct cc_frame f = {CC_MAGIC, 0, 0, 0, g_frame, (uint64_t)atomic_load(&g_virt_extra)};
    if (capture(win)) {
        f.slot = g_slot;
        f.w = g_map_w;
        f.h = g_map_h;
    }
    struct cc_act a;
    if (g_sync) {
        if (send(g_sock, &f, sizeof f, 0) != sizeof f) bye("controller gone");
        if (recv_all(&a, sizeof a, 0) != 1) bye("controller gone");
        handle(&a);
        return;
    }
    if (send(g_sock, &f, sizeof f, MSG_DONTWAIT) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) bye("controller gone");
    for (;;) {
        int r = recv_all(&a, sizeof a, MSG_DONTWAIT);
        if (r < 0) bye("controller gone");
        if (!r) break;
        handle(&a);
    }
}

static void fake_focus(SDL_Window *win) {
    static const uint8_t kinds[] = {1, 3, 10, 12};
    for (size_t i = 0; i < sizeof kinds; i++) {
        SDL_Event e = {0};
        e.window.type = SDL_WINDOWEVENT;
        e.window.windowID = SDL_GetWindowID(win);
        e.window.event = kinds[i];
        SDL_PushEvent(&e);
    }
}

static void my_SDL_GL_SwapWindow(SDL_Window *win) {
    if (g_dir[0]) {
        if (g_hidden && g_frame == 0) fake_focus(win);
        make_pads();
        if (!g_tried_connect) try_connect();
        if (g_sock >= 0 && (!g_sync || --g_hold <= 0)) exchange(win);
        if (g_vtime && g_sock >= 0) {
            if (!atomic_load(&g_virt_on)) {
                g_real_base = real_ns();
                atomic_store(&g_virt_on, 1);
            }
            atomic_fetch_add(&g_virt_extra, TICK_NS);
        }
        g_frame++;
        if (!g_sync && g_sock >= 0) {
            static uint64_t next;
            uint64_t now = real_ns();
            if (now < next) usleep((useconds_t)((next - now) / 1000));
            next = (now > next ? now : next) + TICK_NS;
        }
        if (g_hidden) {
            glFlush();
            return;
        }
    }
    SDL_GL_SwapWindow(win);
}
INTERPOSE(my_SDL_GL_SwapWindow, SDL_GL_SwapWindow);

extern int SDL_NumJoysticks(void);
extern int SDL_IsGameController(int);
extern void *SDL_GameControllerOpen(int);
extern uint8_t SDL_GameControllerGetButton(void *, int);
extern int SDL_GameControllerGetAttached(void *);

static int dbg_budget(int *n) { return g_log && getenv("CCRL_DEBUG") && (*n)++ < 12; }

static int my_SDL_NumJoysticks(void) {
    static int n;
    int r = SDL_NumJoysticks();
    if (dbg_budget(&n)) logf_("dbg NumJoysticks = %d", r);
    return r;
}
INTERPOSE(my_SDL_NumJoysticks, SDL_NumJoysticks);

static int my_SDL_IsGameController(int i) {
    static int n;
    int r = SDL_IsGameController(i);
    if (dbg_budget(&n)) logf_("dbg IsGameController(%d) = %d", i, r);
    return r;
}
INTERPOSE(my_SDL_IsGameController, SDL_IsGameController);

static void *my_SDL_GameControllerOpen(int i) {
    static int n;
    void *r = SDL_GameControllerOpen(i);
    if (dbg_budget(&n)) logf_("dbg GameControllerOpen(%d) = %p", i, r);
    return r;
}
INTERPOSE(my_SDL_GameControllerOpen, SDL_GameControllerOpen);

static uint8_t my_SDL_GameControllerGetButton(void *c, int b) {
    static int n, calls;
    uint8_t r = SDL_GameControllerGetButton(c, b);
    if (calls++ == 0 && g_log && getenv("CCRL_DEBUG")) logf_("dbg first GetButton(%p, %d)", c, b);
    if (r && dbg_budget(&n)) logf_("dbg GetButton(%p, %d) = 1", c, b);
    return r;
}
INTERPOSE(my_SDL_GameControllerGetButton, SDL_GameControllerGetButton);
