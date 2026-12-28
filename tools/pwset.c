/* tools/pwset.c - send one filter-chain control live via PipeWire Props.
 *
 *   pwset --list <node-name>          print the node's current Props params
 *   pwset <node-name> <key> <value>   set one param (Int or Float)
 *
 * The filter-chain capture node carries its slot controls in the
 * SPA_PARAM_Props `params` list as "<slotnode>:<port name>" pairs (e.g.
 * "s0:Bypass"). A set first enumerates the node's Props and refuses a key
 * that is not listed (pw-cli silently ignores unknown keys, rc 0); then it
 * sends a Props object with just that pair. Node lookup is by node.name in
 * the registry — never a session-manager id.
 *
 * Exit codes: 0 sent (and key verified) / --list ok, 1 transport or timeout,
 * 2 unknown key or bad usage.
 */
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <pipewire/pipewire.h>
#include <spa/param/param.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <spa/pod/parser.h>

#define TIMEOUT_SEC 3

struct Param {
    char *key;
    char *val;
};

struct App {
    struct pw_main_loop *loop;
    struct pw_context *context;
    struct pw_core *core;
    struct pw_registry *registry;
    struct pw_node *node;
    struct spa_hook core_listener;
    struct spa_hook registry_listener;
    struct spa_hook node_listener;
    struct spa_source *timer;

    const char *target;
    const char *want_key;
    bool list_mode;
    bool set_int;
    int32_t set_ival;
    float set_fval;

    uint32_t node_global_id;
    uint32_t node_bound_id;
    int enum_seq;
    int sync_seq;
    enum { SYNC_NONE, SYNC_REGISTRY, SYNC_ENUM, SYNC_SET } sync_what;

    struct Param *params;
    size_t n_params;
    size_t cap_params;

    bool quit;
    int rc;
};

static void errmsg(const char *msg)
{
    fprintf(stderr, "pwset: %s\n", msg);
}

static void socket_desc(char *buf, size_t n)
{
    const char *rt = getenv("PIPEWIRE_RUNTIME_DIR");
    if (!rt || !*rt) rt = getenv("XDG_RUNTIME_DIR");
    const char *rem = getenv("PIPEWIRE_REMOTE");
    if (!rem || !*rem) rem = "pipewire-0";
    if (rt && *rt) snprintf(buf, n, "%s/%s", rt, rem);
    else snprintf(buf, n, "%s", rem);
}

static void finish(struct App *app, int rc)
{
    if (!app->quit) {
        app->rc = rc;
        app->quit = true;
    }
    pw_main_loop_quit(app->loop);
}

#define MAX_PARAMS 4096

static void add_param(struct App *app, const char *key, const char *val)
{
    if (app->n_params >= MAX_PARAMS) return;
    if (app->n_params == app->cap_params) {
        size_t cap = app->cap_params ? app->cap_params * 2 : 32;
        struct Param *p = realloc(app->params, cap * sizeof(*p));
        if (!p) return;
        app->params = p;
        app->cap_params = cap;
    }
    struct Param *p = &app->params[app->n_params];
    p->key = strdup(key ? key : "");
    p->val = strdup(val ? val : "");
    if (p->key && p->val) app->n_params++;
    else { free(p->key); free(p->val); }
}

/* Best-effort format of one pod value for --list; false = undecodable. */
static bool format_value(const struct spa_pod *val, char *out, size_t n)
{
    switch (val->type) {
    case SPA_TYPE_String: {
        const char *s = (const char *)SPA_POD_CONTENTS_CONST(struct spa_pod_string, val);
        if (val->size == 0) return false;
        snprintf(out, n, "%.*s", (int)strnlen(s, val->size), s);
        return true;
    }
    case SPA_TYPE_Int:
        snprintf(out, n, "%d", SPA_POD_VALUE(struct spa_pod_int, val));
        return true;
    case SPA_TYPE_Float:
        snprintf(out, n, "%g", (double)SPA_POD_VALUE(struct spa_pod_float, val));
        return true;
    case SPA_TYPE_Double:
        snprintf(out, n, "%g", SPA_POD_VALUE(struct spa_pod_double, val));
        return true;
    case SPA_TYPE_Long:
        snprintf(out, n, "%lld", (long long)SPA_POD_VALUE(struct spa_pod_long, val));
        return true;
    case SPA_TYPE_Bool:
        snprintf(out, n, "%s", SPA_POD_VALUE(struct spa_pod_bool, val) ? "true" : "false");
        return true;
    case SPA_TYPE_Id:
        snprintf(out, n, "%u", SPA_POD_VALUE(struct spa_pod_id, val));
        return true;
    case SPA_TYPE_Array: {
        const uint32_t child_size = SPA_POD_ARRAY_VALUE_SIZE(val);
        const uint32_t child_type = SPA_POD_ARRAY_VALUE_TYPE(val);
        const uint32_t count = SPA_POD_ARRAY_N_VALUES(val);
        const uint8_t *data = (const uint8_t *)SPA_POD_ARRAY_VALUES(val);
        if (child_size == 0 || count == 0) {
            snprintf(out, n, "[]");
            return true;
        }
        size_t used = 0;
        used += (size_t)snprintf(out + used, used < n ? n - used : 0, "[");
        for (uint32_t i = 0; i < count && used < n; ++i) {
            const uint8_t *e = data + (size_t)i * child_size;
            int w = 0;
            if (child_type == SPA_TYPE_Int && child_size >= sizeof(int32_t)) {
                int32_t v;
                memcpy(&v, e, sizeof(v));
                w = snprintf(out + used, n - used, "%s%d", i ? " " : "", v);
            } else if (child_type == SPA_TYPE_Float && child_size >= sizeof(float)) {
                float v;
                memcpy(&v, e, sizeof(v));
                w = snprintf(out + used, n - used, "%s%g", i ? " " : "", (double)v);
            } else if (child_type == SPA_TYPE_Id && child_size >= sizeof(uint32_t)) {
                uint32_t v;
                memcpy(&v, e, sizeof(v));
                w = snprintf(out + used, n - used, "%s%u", i ? " " : "", v);
            } else {
                return false;
            }
            if (w < 0) return false;
            used += (size_t)w;
        }
        if (used < n) snprintf(out + used, n - used, "]");
        else out[n - 1] = '\0';
        return true;
    }
    default:
        return false;
    }
}

static void parse_props(struct App *app, const struct spa_pod *pod)
{
    if (!pod || pod->type != SPA_TYPE_Object) return;
    const struct spa_pod_object *obj = (const struct spa_pod_object *)pod;
    if (SPA_POD_OBJECT_TYPE(obj) != SPA_TYPE_OBJECT_Props) return;
    if (SPA_POD_OBJECT_ID(obj) != SPA_PARAM_Props) return;

    const struct spa_pod_prop *prop;
    SPA_POD_OBJECT_FOREACH(obj, prop) {
        if (prop->key != SPA_PROP_params) continue;
        const struct spa_pod *v = &prop->value;
        if (v->type != SPA_TYPE_Struct) continue;
        struct spa_pod_parser sp;
        spa_pod_parser_pod(&sp, v);
        struct spa_pod_frame frame;
        if (spa_pod_parser_push_struct(&sp, &frame) < 0) continue;
        for (;;) {
            const char *key = NULL;
            if (spa_pod_parser_get_string(&sp, &key) < 0) break;
            struct spa_pod *val = NULL;
            if (spa_pod_parser_get_pod(&sp, &val) < 0 || !val) break;
            char buf[512];
            if (format_value(val, buf, sizeof(buf)))
                add_param(app, key, buf);
            else
                add_param(app, key, "#");
        }
    }
}

static void on_node_param(void *data, int seq, uint32_t id, uint32_t index,
                          uint32_t next, const struct spa_pod *param)
{
    (void)index;
    (void)next;
    struct App *app = data;
    if (seq != app->enum_seq || id != SPA_PARAM_Props) return;
    parse_props(app, param);
}

static const struct pw_node_events node_events = {
    PW_VERSION_NODE_EVENTS,
    .param = on_node_param,
};

static void start_enum(struct App *app)
{
    app->enum_seq = pw_node_enum_params(app->node, 1, SPA_PARAM_Props, 0, 0, NULL);
    app->sync_what = SYNC_ENUM;
    app->sync_seq = pw_core_sync(app->core, PW_ID_CORE, 2);
}

static void do_set(struct App *app)
{
    bool found = false;
    for (size_t i = 0; i < app->n_params; ++i) {
        if (strcmp(app->params[i].key, app->want_key) == 0) { found = true; break; }
    }
    if (!found) {
        char msg[512];
        snprintf(msg, sizeof(msg), "no such param '%s' on %s", app->want_key, app->target);
        errmsg(msg);
        finish(app, 2);
        return;
    }

    uint64_t buf[128];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    struct spa_pod_frame f_obj, f_struct;
    spa_pod_builder_push_object(&b, &f_obj, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_params, 0);
    spa_pod_builder_push_struct(&b, &f_struct);
    spa_pod_builder_string(&b, app->want_key);
    if (app->set_int)
        spa_pod_builder_int(&b, app->set_ival);
    else
        spa_pod_builder_float(&b, app->set_fval);
    spa_pod_builder_pop(&b, &f_struct);
    struct spa_pod *pod = spa_pod_builder_pop(&b, &f_obj);
    if (!pod) {
        errmsg("could not build Props pod");
        finish(app, 1);
        return;
    }
    int res = pw_node_set_param(app->node, SPA_PARAM_Props, 0, pod);
    if (res < 0) {
        errmsg("could not send Props");
        finish(app, 1);
        return;
    }
    app->sync_what = SYNC_SET;
    app->sync_seq = pw_core_sync(app->core, PW_ID_CORE, 3);
}

static void on_core_done(void *data, uint32_t id, int seq)
{
    struct App *app = data;
    if (id != PW_ID_CORE || seq != app->sync_seq) return;
    switch (app->sync_what) {
    case SYNC_REGISTRY:
        if (app->node_global_id == 0) {
            char msg[256];
            snprintf(msg, sizeof(msg), "node '%s' not found", app->target);
            errmsg(msg);
            finish(app, 1);
            return;
        }
        app->node = pw_registry_bind(app->registry, app->node_global_id,
                                     PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
        if (!app->node) {
            errmsg("could not bind node");
            finish(app, 1);
            return;
        }
        pw_node_add_listener(app->node, &app->node_listener, &node_events, app);
        start_enum(app);
        break;
    case SYNC_ENUM:
        app->sync_what = SYNC_NONE;
        if (app->list_mode) {
            for (size_t i = 0; i < app->n_params; ++i)
                printf("%s = %s\n", app->params[i].key, app->params[i].val);
            finish(app, 0);
        } else {
            do_set(app);
        }
        break;
    case SYNC_SET:
        app->sync_what = SYNC_NONE;
        finish(app, 0);
        break;
    default:
        break;
    }
}

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
    (void)id;
    (void)seq;
    (void)res;
    struct App *app = data;
    char msg[512];
    snprintf(msg, sizeof(msg), "PipeWire error: %s", message ? message : "unknown");
    errmsg(msg);
    finish(app, 1);
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .done = on_core_done,
    .error = on_core_error,
};

static void on_registry_global(void *data, uint32_t id, uint32_t permissions,
                               const char *type, uint32_t version,
                               const struct spa_dict *props)
{
    (void)permissions;
    (void)version;
    struct App *app = data;
    if (!type || strcmp(type, PW_TYPE_INTERFACE_Node) != 0) return;
    const char *name = props ? spa_dict_lookup(props, PW_KEY_NODE_NAME) : NULL;
    if (!name || strcmp(name, app->target) != 0) return;
    /* One node per name on the graph; keep the first we see. */
    if (app->node_global_id == 0) app->node_global_id = id;
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_registry_global,
};

static void on_timeout(void *data, uint64_t expirations)
{
    (void)expirations;
    struct App *app = data;
    char sock[256], msg[320];
    socket_desc(sock, sizeof(sock));
    snprintf(msg, sizeof(msg), "no answer from PipeWire at %s", sock);
    errmsg(msg);
    finish(app, 1);
}

static bool is_int_literal(const char *s)
{
    if (!s || !*s) return false;
    const char *p = s;
    if (*p == '-') p++;
    if (!*p) return false;
    for (; *p; ++p)
        if (*p < '0' || *p > '9') return false;
    return true;
}

static bool parse_int_literal(const char *s, int32_t *out)
{
    if (!is_int_literal(s)) return false;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno == ERANGE || !end || *end || v < INT32_MIN || v > INT32_MAX) return false;
    *out = (int32_t)v;
    return true;
}

static void usage(void)
{
    fprintf(stderr, "pwset: usage: pwset <node-name> <key> <value> | pwset --list <node-name>\n");
}

int main(int argc, char *argv[])
{
    struct App app;
    memset(&app, 0, sizeof(app));

    if (argc == 3 && strcmp(argv[1], "--list") == 0) {
        app.list_mode = true;
        app.target = argv[2];
    } else if (argc == 4) {
        app.target = argv[1];
        app.want_key = argv[2];
        if (is_int_literal(argv[3])) {
            if (!parse_int_literal(argv[3], &app.set_ival)) {
                errmsg("integer value out of range");
                return 2;
            }
            app.set_int = true;
        } else {
            errno = 0;
            char *end = NULL;
            float v = strtof(argv[3], &end);
            if (errno == ERANGE || !end || end == argv[3] || *end || !isfinite(v)) {
                usage();
                return 2;
            }
            app.set_fval = v;
        }
    } else {
        usage();
        return 2;
    }

    pw_init(NULL, NULL);
    pw_log_set_level(SPA_LOG_LEVEL_NONE);

    app.loop = pw_main_loop_new(NULL);
    if (!app.loop) {
        errmsg("cannot create main loop");
        pw_deinit();
        return 1;
    }
    app.context = pw_context_new(pw_main_loop_get_loop(app.loop), NULL, 0);
    if (!app.context) {
        errmsg("cannot create context");
        pw_main_loop_destroy(app.loop);
        pw_deinit();
        return 1;
    }
    app.core = pw_context_connect(app.context, NULL, 0);
    if (!app.core) {
        char sock[256], msg[320];
        socket_desc(sock, sizeof(sock));
        snprintf(msg, sizeof(msg), "cannot connect to PipeWire at %s", sock);
        errmsg(msg);
        pw_context_destroy(app.context);
        pw_main_loop_destroy(app.loop);
        pw_deinit();
        return 1;
    }

    pw_core_add_listener(app.core, &app.core_listener, &core_events, &app);
    app.registry = pw_core_get_registry(app.core, PW_VERSION_REGISTRY, 0);
    if (!app.registry) {
        errmsg("cannot get registry");
        pw_core_disconnect(app.core);
        pw_context_destroy(app.context);
        pw_main_loop_destroy(app.loop);
        pw_deinit();
        return 1;
    }
    pw_registry_add_listener(app.registry, &app.registry_listener, &registry_events, &app);

    app.timer = pw_loop_add_timer(pw_main_loop_get_loop(app.loop), on_timeout, &app);
    if (app.timer) {
        struct timespec ts = { TIMEOUT_SEC, 0 };
        pw_loop_update_timer(pw_main_loop_get_loop(app.loop), app.timer, &ts, NULL, false);
    }

    app.sync_what = SYNC_REGISTRY;
    app.sync_seq = pw_core_sync(app.core, PW_ID_CORE, 1);

    pw_main_loop_run(app.loop);

    int rc = app.quit ? app.rc : 1;
    if (app.timer) pw_loop_destroy_source(pw_main_loop_get_loop(app.loop), app.timer);
    for (size_t i = 0; i < app.n_params; ++i) {
        free(app.params[i].key);
        free(app.params[i].val);
    }
    free(app.params);
    pw_core_disconnect(app.core);
    pw_context_destroy(app.context);
    pw_main_loop_destroy(app.loop);
    pw_deinit();
    return rc;
}
