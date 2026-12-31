// SPDX-License-Identifier: MIT
// Apply the compositor's global window opacity to Wayland toplevel surfaces
// through wp-alpha-modifier-v1, for clients (Qt/DTK, GTK, ...) that do not
// implement the protocol themselves. Used with LD_PRELOAD on Treeland.

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#include "alpha-modifier-v1-client-protocol.h"

#define MAX_REGISTRIES 16
#define MAX_SURFACES 512
#define MAX_PENDING 64

typedef void (*wl_global_cb)(void *, struct wl_registry *, uint32_t,
                             const char *, uint32_t);
typedef void (*wl_global_remove_cb)(void *, struct wl_registry *, uint32_t);

struct reg_rec {
    struct wl_display *display;
    struct wl_proxy *registry;
    uint32_t am_name;
    uint32_t am_version;
    struct wl_proxy *am;
    wl_global_cb orig_global;
    wl_global_remove_cb orig_global_remove;
    void *orig_data;
    int listener_wrapped;
};

struct surf_pair {
    struct wl_proxy *xdg_surface;
    struct wl_proxy *wl_surface;
};

struct surf_state {
    struct wl_proxy *surface;
    struct wl_proxy *am_surface;
    int committed;
};

struct pending_surf {
    struct wl_display *display;
    struct wl_proxy *surface;
};

static struct reg_rec g_regs[MAX_REGISTRIES];
static int g_nregs;
static struct surf_pair g_pairs[MAX_SURFACES];
static int g_pair_next;
static struct pending_surf g_pending[MAX_PENDING];
static int g_npending;
static struct surf_state g_states[MAX_SURFACES];
static int g_nstates;
static uint32_t g_last_mult;
static struct timespec g_last_check;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_watch_thread;
static int g_watch_started;
static __thread int tls_busy;

static struct wl_proxy *(*real_array_flags)(struct wl_proxy *, uint32_t,
                                            const struct wl_interface *,
                                            uint32_t, uint32_t,
                                            union wl_argument *);
static struct wl_proxy *(*real_array_ctor_ver)(struct wl_proxy *, uint32_t,
                                               union wl_argument *,
                                               const struct wl_interface *,
                                               uint32_t);
static struct wl_proxy *(*real_array_ctor)(struct wl_proxy *, uint32_t,
                                           union wl_argument *,
                                           const struct wl_interface *);
static int (*real_add_listener)(struct wl_proxy *, void (**)(void), void *);
static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;

static void init_real(void)
{
    real_array_flags = dlsym(RTLD_NEXT, "wl_proxy_marshal_array_flags");
    real_array_ctor_ver =
        dlsym(RTLD_NEXT, "wl_proxy_marshal_array_constructor_versioned");
    real_array_ctor = dlsym(RTLD_NEXT, "wl_proxy_marshal_array_constructor");
    real_add_listener = dlsym(RTLD_NEXT, "wl_proxy_add_listener");
}

static int debug_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("DDE_WL_OPACITY_DEBUG");
        cached = (v && *v && strcmp(v, "0") != 0) ? 1 : 0;
    }
    return cached;
}

static void dbg(const char *fmt, ...)
{
    if (!debug_enabled())
        return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[dde-wl-opacity] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static uint32_t read_multiplier(void)
{
    double opacity = 1.0;
    char buf[64] = { 0 };
    int have = 0;

    const char *env = getenv("DDE_WL_OPACITY");
    if (env && *env) {
        snprintf(buf, sizeof(buf), "%s", env);
        have = 1;
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            char path[512];
            snprintf(path, sizeof(path), "%s/dde-wl-opacity", rt);
            int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                ssize_t n = read(fd, buf, sizeof(buf) - 1);
                close(fd);
                if (n > 0)
                    have = 1;
            }
        }
    }

    if (have) {
        char *end = NULL;
        double v = strtod(buf, &end);
        if (end != buf) {
            if (v > 1.0)
                v /= 100.0;
            if (v < 0.0)
                v = 0.0;
            if (v > 1.0)
                v = 1.0;
            opacity = v;
        }
    }

    if (opacity >= 0.9999)
        return UINT32_MAX;
    return (uint32_t)(opacity * 4294967295.0 + 0.5);
}

static void *opacity_watch_thread(void *arg)
{
    (void)arg;
    for (;;) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000000 };
        nanosleep(&ts, NULL);

        pthread_mutex_lock(&g_lock);
        if (g_nstates > 0) {
            uint32_t mult = read_multiplier();
            if (mult != g_last_mult) {
                tls_busy = 1;
                for (int i = 0; i < g_nstates; i++) {
                    struct wl_proxy *am = g_states[i].am_surface;
                    struct wl_proxy *surf = g_states[i].surface;
                    if (!am || !surf)
                        continue;
                    wp_alpha_modifier_surface_v1_set_multiplier(
                        (struct wp_alpha_modifier_surface_v1 *)am, mult);
                    if (g_states[i].committed)
                        wl_surface_commit((struct wl_surface *)surf);
                }
                g_last_mult = mult;
                dbg("pushed %d surface(s) to multiplier=0x%08x", g_nstates,
                    mult);
                tls_busy = 0;
            }
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void ensure_watch_thread_locked(void)
{
    if (g_watch_started)
        return;
    if (pthread_create(&g_watch_thread, NULL, opacity_watch_thread, NULL) == 0) {
        g_watch_started = 1;
        pthread_detach(g_watch_thread);
    }
}

static void untrack_state_locked(struct wl_proxy *surface,
                                 struct wl_proxy *am_surface)
{
    for (int i = 0; i < g_nstates;) {
        if ((surface && g_states[i].surface == surface) ||
            (am_surface && g_states[i].am_surface == am_surface)) {
            g_states[i] = g_states[g_nstates - 1];
            g_nstates--;
        } else {
            i++;
        }
    }
    if (surface) {
        for (int i = 0; i < g_npending; i++) {
            if (g_pending[i].surface == surface)
                g_pending[i].surface = NULL;
        }
    }
}

static void mark_committed_locked(struct wl_proxy *surface)
{
    for (int i = 0; i < g_nstates; i++) {
        if (g_states[i].surface == surface)
            g_states[i].committed = 1;
    }
}

static struct reg_rec *find_reg(struct wl_display *display)
{
    for (int i = 0; i < g_nregs; i++) {
        if (g_regs[i].display == display)
            return &g_regs[i];
    }
    return NULL;
}

static struct wl_proxy *ensure_am(struct reg_rec *rec)
{
    if (!rec || !rec->am_name)
        return NULL;
    if (!rec->am) {
        uint32_t ver = rec->am_version < 1 ? rec->am_version : 1;
        rec->am = (struct wl_proxy *)wl_registry_bind(
            (struct wl_registry *)rec->registry, rec->am_name,
            &wp_alpha_modifier_v1_interface, ver);
        dbg("bound wp_alpha_modifier_v1 name=%u version=%u -> %p",
            rec->am_name, ver, (void *)rec->am);
    }
    return rec->am;
}

static void set_surface_multiplier_locked(struct reg_rec *rec,
                                          struct wl_proxy *surface,
                                          uint32_t mult)
{
    struct surf_state *st = NULL;
    for (int i = 0; i < g_nstates; i++) {
        if (g_states[i].surface == surface) {
            st = &g_states[i];
            break;
        }
    }
    if (st && st->am_surface) {
        wp_alpha_modifier_surface_v1_set_multiplier(
            (struct wp_alpha_modifier_surface_v1 *)st->am_surface, mult);
        return;
    }

    struct wl_proxy *am = ensure_am(rec);
    if (!am)
        return;
    struct wp_alpha_modifier_surface_v1 *ams = wp_alpha_modifier_v1_get_surface(
        (struct wp_alpha_modifier_v1 *)am, (struct wl_surface *)surface);
    if (!ams)
        return;
    wp_alpha_modifier_surface_v1_set_multiplier(ams, mult);
    if (!st) {
        if (g_nstates < MAX_SURFACES) {
            g_states[g_nstates].surface = surface;
            g_states[g_nstates].am_surface = (struct wl_proxy *)ams;
            g_states[g_nstates].committed = 0;
            g_nstates++;
            ensure_watch_thread_locked();
        }
    } else {
        st->am_surface = (struct wl_proxy *)ams;
    }
}

static void apply_all_locked(uint32_t mult)
{
    for (int i = 0; i < g_nstates; i++) {
        if (g_states[i].am_surface) {
            wp_alpha_modifier_surface_v1_set_multiplier(
                (struct wp_alpha_modifier_surface_v1 *)g_states[i].am_surface,
                mult);
        }
    }
    g_last_mult = mult;
}

static void apply_alpha_locked(struct wl_display *display,
                               struct wl_proxy *surface)
{
    if (!surface || tls_busy)
        return;

    struct reg_rec *rec = find_reg(display);
    if (!rec || !rec->am_name) {
        dbg("surface %p: alpha modifier global not known yet, pending",
            (void *)surface);
        if (g_npending < MAX_PENDING) {
            g_pending[g_npending].display = display;
            g_pending[g_npending].surface = surface;
            g_npending++;
        }
        return;
    }

    tls_busy = 1;
    uint32_t mult = read_multiplier();
    if (g_nstates > 0 && mult != g_last_mult)
        apply_all_locked(mult);
    set_surface_multiplier_locked(rec, surface, mult);
    g_last_mult = mult;
    dbg("surface %p: multiplier=0x%08x (%.3f)", (void *)surface, mult,
        (double)mult / 4294967295.0);
    tls_busy = 0;
}

static void apply_pending_for(struct reg_rec *rec)
{
    if (!rec || !rec->am_name)
        return;
    for (int i = 0; i < g_npending; i++) {
        if (g_pending[i].display == rec->display && g_pending[i].surface) {
            struct wl_proxy *surface = g_pending[i].surface;
            g_pending[i].surface = NULL;
            tls_busy = 1;
            uint32_t mult = read_multiplier();
            if (g_nstates > 0 && mult != g_last_mult)
                apply_all_locked(mult);
            set_surface_multiplier_locked(rec, surface, mult);
            g_last_mult = mult;
            dbg("pending surface %p: multiplier=0x%08x", (void *)surface, mult);
            tls_busy = 0;
        }
    }
}

static void maybe_refresh(struct wl_proxy *surface_proxy)
{
    if (tls_busy || g_nstates == 0)
        return;

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long elapsed_ms = (now.tv_sec - g_last_check.tv_sec) * 1000 +
                      (now.tv_nsec - g_last_check.tv_nsec) / 1000000;
    if (elapsed_ms >= 0 && elapsed_ms < 300)
        return;
    g_last_check = now;

    struct wl_display *display = wl_proxy_get_display(surface_proxy);
    if (!display)
        return;
    struct reg_rec *rec = find_reg(display);
    if (!rec || !rec->am)
        return;

    uint32_t mult = read_multiplier();
    if (mult == g_last_mult)
        return;
    tls_busy = 1;
    apply_all_locked(mult);
    dbg("refreshed %d surface(s) to multiplier=0x%08x", g_nstates, mult);
    tls_busy = 0;
}

static void map_pair(struct wl_proxy *xdg_surface, struct wl_proxy *surface)
{
    g_pairs[g_pair_next].xdg_surface = xdg_surface;
    g_pairs[g_pair_next].wl_surface = surface;
    g_pair_next = (g_pair_next + 1) % MAX_SURFACES;
}

static struct wl_proxy *lookup_surface(struct wl_proxy *xdg_surface)
{
    for (int i = 0; i < MAX_SURFACES; i++) {
        if (g_pairs[i].xdg_surface == xdg_surface)
            return g_pairs[i].wl_surface;
    }
    return NULL;
}

static void our_registry_global(void *data, struct wl_registry *registry,
                                uint32_t name, const char *iface,
                                uint32_t version);

static void our_registry_global_remove(void *data, struct wl_registry *registry,
                                       uint32_t name)
{
    struct reg_rec *rec = data;
    if (rec && rec->orig_global_remove)
        rec->orig_global_remove(rec->orig_data, registry, name);
}

static void *g_wrapped_storage[2];

static void ensure_init_and_wrap(void)
{
    pthread_once(&g_init_once, init_real);
    g_wrapped_storage[0] = (void *)our_registry_global;
    g_wrapped_storage[1] = (void *)our_registry_global_remove;
}

static void our_registry_global(void *data, struct wl_registry *registry,
                                uint32_t name, const char *iface,
                                uint32_t version)
{
    struct reg_rec *rec = data;
    if (rec && iface && strcmp(iface, "wp_alpha_modifier_v1") == 0 &&
        rec->am_name == 0) {
        rec->am_name = name;
        rec->am_version = version;
        dbg("found wp_alpha_modifier_v1 global name=%u version=%u", name,
            version);
    }

    if (rec && rec->orig_global)
        rec->orig_global(rec->orig_data, registry, name, iface, version);

    if (rec && rec->am_name)
        apply_pending_for(rec);
}

int wl_proxy_add_listener(struct wl_proxy *proxy, void (**impl)(void),
                                 void *data)
{
    ensure_init_and_wrap();
    if (!real_add_listener)
        return -1;

    if (impl) {
        for (int i = 0; i < g_nregs; i++) {
            struct reg_rec *rec = &g_regs[i];
            if (rec->registry == proxy && !rec->listener_wrapped) {
                rec->orig_global = (wl_global_cb)impl[0];
                rec->orig_global_remove = (wl_global_remove_cb)impl[1];
                rec->orig_data = data;
                rec->listener_wrapped = 1;
                dbg("wrapped registry listener %p", (void *)proxy);
                return real_add_listener(proxy, (void (**)(void))g_wrapped_storage,
                                         rec);
            }
        }
    }
    return real_add_listener(proxy, impl, data);
}

static void after_marshal(struct wl_proxy *proxy,
                          const struct wl_interface *iface,
                          union wl_argument *args, void *ret)
{
    if (!iface || !ret || tls_busy)
        return;
    const char *name = iface->name;
    if (!name)
        return;

    if (strcmp(name, "wl_registry") == 0) {
        struct wl_display *display = proxy ? wl_proxy_get_display(proxy) : NULL;
        pthread_mutex_lock(&g_lock);
        if (g_nregs < MAX_REGISTRIES && display) {
            struct reg_rec *rec = &g_regs[g_nregs++];
            memset(rec, 0, sizeof(*rec));
            rec->display = display;
            rec->registry = ret;
            dbg("tracked registry %p display %p", ret, (void *)display);
        }
        pthread_mutex_unlock(&g_lock);
        return;
    }

    if (strcmp(name, "xdg_surface") == 0) {
        if (args && args[1].o) {
            pthread_mutex_lock(&g_lock);
            map_pair(ret, (struct wl_proxy *)args[1].o);
            pthread_mutex_unlock(&g_lock);
            dbg("xdg_surface %p -> wl_surface %p", ret, (void *)args[1].o);
        }
        return;
    }

    if (strcmp(name, "xdg_toplevel") == 0) {
        pthread_mutex_lock(&g_lock);
        struct wl_proxy *surface = lookup_surface(proxy);
        pthread_mutex_unlock(&g_lock);
        if (surface) {
            dbg("xdg_toplevel %p for wl_surface %p", ret, (void *)surface);
            struct wl_display *display = wl_proxy_get_display(surface);
            pthread_mutex_lock(&g_lock);
            apply_alpha_locked(display, surface);
            pthread_mutex_unlock(&g_lock);
        }
        return;
    }
}

struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy,
                                              uint32_t opcode,
                                              const struct wl_interface *interface,
                                              uint32_t version, uint32_t flags,
                                              union wl_argument *args)
{
    ensure_init_and_wrap();
    if (!real_array_flags)
        return NULL;
    int destroy_surface = 0;
    int destroy_am = 0;
    if (proxy && (flags & WL_MARSHAL_FLAG_DESTROY)) {
        const struct wl_interface *pi = wl_proxy_get_interface(proxy);
        if (pi && pi->name && opcode == 0) {
            if (strcmp(pi->name, "wl_surface") == 0)
                destroy_surface = 1;
            else if (strcmp(pi->name, "wp_alpha_modifier_surface_v1") == 0)
                destroy_am = 1;
        }
    }
    if (destroy_surface || destroy_am) {
        pthread_mutex_lock(&g_lock);
        if (destroy_surface)
            untrack_state_locked(proxy, NULL);
        if (destroy_am)
            untrack_state_locked(NULL, proxy);
        pthread_mutex_unlock(&g_lock);
    }
    if (!interface && opcode == 6 && proxy && !tls_busy) {
        const struct wl_interface *pi = wl_proxy_get_interface(proxy);
        if (pi && pi->name && strcmp(pi->name, "wl_surface") == 0) {
            pthread_mutex_lock(&g_lock);
            mark_committed_locked(proxy);
            maybe_refresh(proxy);
            pthread_mutex_unlock(&g_lock);
        }
    }
    struct wl_proxy *ret =
        real_array_flags(proxy, opcode, interface, version, flags, args);
    after_marshal(proxy, interface, args, ret);
    return ret;
}

struct wl_proxy *wl_proxy_marshal_array_constructor_versioned(
    struct wl_proxy *proxy, uint32_t opcode, union wl_argument *args,
    const struct wl_interface *interface, uint32_t version)
{
    ensure_init_and_wrap();
    if (!real_array_ctor_ver)
        return NULL;
    struct wl_proxy *ret =
        real_array_ctor_ver(proxy, opcode, args, interface, version);
    after_marshal(proxy, interface, args, ret);
    return ret;
}

struct wl_proxy *wl_proxy_marshal_array_constructor(
    struct wl_proxy *proxy, uint32_t opcode, union wl_argument *args,
    const struct wl_interface *interface)
{
    ensure_init_and_wrap();
    if (!real_array_ctor)
        return NULL;
    struct wl_proxy *ret = real_array_ctor(proxy, opcode, args, interface);
    after_marshal(proxy, interface, args, ret);
    return ret;
}
