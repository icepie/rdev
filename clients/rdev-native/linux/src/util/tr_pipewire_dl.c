#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pipewire/pipewire.h>

#define TR_PW_HIDDEN __attribute__((visibility("hidden")))

typedef struct {
    void *so;
    bool ok;
    void (*init)(int *argc, char **argv[]);
    struct pw_properties *(*properties_new_dict)(const struct spa_dict *dict);
    struct pw_thread_loop *(*thread_loop_new)(const char *name, const struct spa_dict *props);
    void (*thread_loop_destroy)(struct pw_thread_loop *loop);
    struct pw_loop *(*thread_loop_get_loop)(struct pw_thread_loop *loop);
    void (*thread_loop_lock)(struct pw_thread_loop *loop);
    void (*thread_loop_unlock)(struct pw_thread_loop *loop);
    int (*thread_loop_start)(struct pw_thread_loop *loop);
    void (*thread_loop_stop)(struct pw_thread_loop *loop);
    struct pw_context *(*context_new)(struct pw_loop *main_loop, struct pw_properties *props,
                                      size_t user_data_size);
    void (*context_destroy)(struct pw_context *context);
    struct pw_core *(*context_connect_fd)(struct pw_context *context, int fd,
                                          struct pw_properties *properties,
                                          size_t user_data_size);
    int (*core_disconnect)(struct pw_core *core);
    struct pw_stream *(*stream_new)(struct pw_core *core, const char *name,
                                    struct pw_properties *props);
    struct pw_stream *(*stream_new_simple)(struct pw_loop *loop, const char *name,
                                           struct pw_properties *props,
                                           const struct pw_stream_events *events, void *data);
    void (*stream_destroy)(struct pw_stream *stream);
    void (*stream_add_listener)(struct pw_stream *stream, struct spa_hook *listener,
                                const struct pw_stream_events *events, void *data);
    int (*stream_connect)(struct pw_stream *stream, enum pw_direction direction, uint32_t target_id,
                          enum pw_stream_flags flags, const struct spa_pod **params,
                          uint32_t n_params);
    int (*stream_disconnect)(struct pw_stream *stream);
    enum pw_stream_state (*stream_get_state)(struct pw_stream *stream, const char **error);
    struct pw_buffer *(*stream_dequeue_buffer)(struct pw_stream *stream);
    int (*stream_queue_buffer)(struct pw_stream *stream, struct pw_buffer *buffer);
    int (*stream_update_params)(struct pw_stream *stream, const struct spa_pod **params,
                                uint32_t n_params);
} tr_pw_lib_t;

static tr_pw_lib_t g_pw;
static pthread_once_t g_pw_once = PTHREAD_ONCE_INIT;

#define TR_PW_LOAD(field, sym)                                           \
    do {                                                                 \
        *(void **)(&g_pw.field) = dlsym(g_pw.so, #sym);                  \
        if (!g_pw.field) {                                               \
            dlclose(g_pw.so);                                            \
            g_pw.so = NULL;                                              \
            return;                                                      \
        }                                                                \
    } while (0)

static void tr_pw_load_once(void) {
    g_pw.so = dlopen("libpipewire-0.3.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!g_pw.so) return;

    TR_PW_LOAD(init, pw_init);
    TR_PW_LOAD(properties_new_dict, pw_properties_new_dict);
    TR_PW_LOAD(thread_loop_new, pw_thread_loop_new);
    TR_PW_LOAD(thread_loop_destroy, pw_thread_loop_destroy);
    TR_PW_LOAD(thread_loop_get_loop, pw_thread_loop_get_loop);
    TR_PW_LOAD(thread_loop_lock, pw_thread_loop_lock);
    TR_PW_LOAD(thread_loop_unlock, pw_thread_loop_unlock);
    TR_PW_LOAD(thread_loop_start, pw_thread_loop_start);
    TR_PW_LOAD(thread_loop_stop, pw_thread_loop_stop);
    TR_PW_LOAD(context_new, pw_context_new);
    TR_PW_LOAD(context_destroy, pw_context_destroy);
    TR_PW_LOAD(context_connect_fd, pw_context_connect_fd);
    TR_PW_LOAD(core_disconnect, pw_core_disconnect);
    TR_PW_LOAD(stream_new, pw_stream_new);
    TR_PW_LOAD(stream_new_simple, pw_stream_new_simple);
    TR_PW_LOAD(stream_destroy, pw_stream_destroy);
    TR_PW_LOAD(stream_add_listener, pw_stream_add_listener);
    TR_PW_LOAD(stream_connect, pw_stream_connect);
    TR_PW_LOAD(stream_disconnect, pw_stream_disconnect);
    TR_PW_LOAD(stream_get_state, pw_stream_get_state);
    TR_PW_LOAD(stream_dequeue_buffer, pw_stream_dequeue_buffer);
    TR_PW_LOAD(stream_queue_buffer, pw_stream_queue_buffer);
    TR_PW_LOAD(stream_update_params, pw_stream_update_params);

    g_pw.ok = true;
}

static bool tr_pw_ready(void) {
    pthread_once(&g_pw_once, tr_pw_load_once);
    return g_pw.ok;
}

TR_PW_HIDDEN void pw_init(int *argc, char **argv[]) {
    if (!tr_pw_ready()) return;
    g_pw.init(argc, argv);
}

TR_PW_HIDDEN struct pw_properties *pw_properties_new(const char *key, ...) {
    if (!tr_pw_ready()) return NULL;
    struct spa_dict_item items[32];
    uint32_t n = 0;
    va_list ap;
    va_start(ap, key);
    for (const char *k = key; k != NULL; k = va_arg(ap, const char *)) {
        const char *v = va_arg(ap, const char *);
        if (n < 32) {
            items[n].key = k;
            items[n].value = v;
            n++;
        }
    }
    va_end(ap);
    struct spa_dict dict = {
        .flags = 0,
        .n_items = n,
        .items = items,
    };
    return g_pw.properties_new_dict(&dict);
}

TR_PW_HIDDEN struct pw_thread_loop *pw_thread_loop_new(const char *name,
                                                       const struct spa_dict *props) {
    if (!tr_pw_ready()) return NULL;
    return g_pw.thread_loop_new(name, props);
}

TR_PW_HIDDEN void pw_thread_loop_destroy(struct pw_thread_loop *loop) {
    if (!tr_pw_ready() || !loop) return;
    g_pw.thread_loop_destroy(loop);
}

TR_PW_HIDDEN struct pw_loop *pw_thread_loop_get_loop(struct pw_thread_loop *loop) {
    if (!tr_pw_ready() || !loop) return NULL;
    return g_pw.thread_loop_get_loop(loop);
}

TR_PW_HIDDEN void pw_thread_loop_lock(struct pw_thread_loop *loop) {
    if (!tr_pw_ready() || !loop) return;
    g_pw.thread_loop_lock(loop);
}

TR_PW_HIDDEN void pw_thread_loop_unlock(struct pw_thread_loop *loop) {
    if (!tr_pw_ready() || !loop) return;
    g_pw.thread_loop_unlock(loop);
}

TR_PW_HIDDEN int pw_thread_loop_start(struct pw_thread_loop *loop) {
    if (!tr_pw_ready() || !loop) return -ENOSYS;
    return g_pw.thread_loop_start(loop);
}

TR_PW_HIDDEN void pw_thread_loop_stop(struct pw_thread_loop *loop) {
    if (!tr_pw_ready() || !loop) return;
    g_pw.thread_loop_stop(loop);
}

TR_PW_HIDDEN struct pw_context *pw_context_new(struct pw_loop *main_loop,
                                               struct pw_properties *props,
                                               size_t user_data_size) {
    if (!tr_pw_ready()) return NULL;
    return g_pw.context_new(main_loop, props, user_data_size);
}

TR_PW_HIDDEN void pw_context_destroy(struct pw_context *context) {
    if (!tr_pw_ready() || !context) return;
    g_pw.context_destroy(context);
}

TR_PW_HIDDEN struct pw_core *pw_context_connect_fd(struct pw_context *context, int fd,
                                                   struct pw_properties *properties,
                                                   size_t user_data_size) {
    if (!tr_pw_ready() || !context) return NULL;
    return g_pw.context_connect_fd(context, fd, properties, user_data_size);
}

TR_PW_HIDDEN int pw_core_disconnect(struct pw_core *core) {
    if (!tr_pw_ready() || !core) return -ENOSYS;
    return g_pw.core_disconnect(core);
}

TR_PW_HIDDEN struct pw_stream *pw_stream_new(struct pw_core *core, const char *name,
                                             struct pw_properties *props) {
    if (!tr_pw_ready()) return NULL;
    return g_pw.stream_new(core, name, props);
}

TR_PW_HIDDEN struct pw_stream *pw_stream_new_simple(struct pw_loop *loop, const char *name,
                                                    struct pw_properties *props,
                                                    const struct pw_stream_events *events,
                                                    void *data) {
    if (!tr_pw_ready()) return NULL;
    return g_pw.stream_new_simple(loop, name, props, events, data);
}

TR_PW_HIDDEN void pw_stream_destroy(struct pw_stream *stream) {
    if (!tr_pw_ready() || !stream) return;
    g_pw.stream_destroy(stream);
}

TR_PW_HIDDEN void pw_stream_add_listener(struct pw_stream *stream, struct spa_hook *listener,
                                         const struct pw_stream_events *events, void *data) {
    if (!tr_pw_ready() || !stream) return;
    g_pw.stream_add_listener(stream, listener, events, data);
}

TR_PW_HIDDEN int pw_stream_connect(struct pw_stream *stream, enum pw_direction direction,
                                   uint32_t target_id, enum pw_stream_flags flags,
                                   const struct spa_pod **params, uint32_t n_params) {
    if (!tr_pw_ready() || !stream) return -ENOSYS;
    return g_pw.stream_connect(stream, direction, target_id, flags, params, n_params);
}

TR_PW_HIDDEN int pw_stream_disconnect(struct pw_stream *stream) {
    if (!tr_pw_ready() || !stream) return -ENOSYS;
    return g_pw.stream_disconnect(stream);
}

TR_PW_HIDDEN enum pw_stream_state pw_stream_get_state(struct pw_stream *stream,
                                                      const char **error) {
    if (!tr_pw_ready() || !stream) {
        if (error) *error = "PipeWire unavailable";
        return PW_STREAM_STATE_ERROR;
    }
    return g_pw.stream_get_state(stream, error);
}

TR_PW_HIDDEN struct pw_buffer *pw_stream_dequeue_buffer(struct pw_stream *stream) {
    if (!tr_pw_ready() || !stream) return NULL;
    return g_pw.stream_dequeue_buffer(stream);
}

TR_PW_HIDDEN int pw_stream_queue_buffer(struct pw_stream *stream, struct pw_buffer *buffer) {
    if (!tr_pw_ready() || !stream) return -ENOSYS;
    return g_pw.stream_queue_buffer(stream, buffer);
}

TR_PW_HIDDEN int pw_stream_update_params(struct pw_stream *stream, const struct spa_pod **params,
                                         uint32_t n_params) {
    if (!tr_pw_ready() || !stream) return -ENOSYS;
    return g_pw.stream_update_params(stream, params, n_params);
}
