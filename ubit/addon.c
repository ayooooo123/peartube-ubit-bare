#include <assert.h>
#include <bare.h>
#include <js.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "ubit_bare.h"

typedef enum {
  UBIT_EV_INFO_DONE = 1,
  UBIT_EV_PROGRESS = 2,
  UBIT_EV_DOWNLOAD_DONE = 3
} ubit_ev_kind_t;

typedef struct bare_ubit_env bare_ubit_env_t;

typedef struct ubit_req {
  bare_ubit_env_t *owner;
  js_deferred_t *deferred;
  js_ref_t *on_progress_ref;
} ubit_req_t;

typedef struct ubit_ev {
  struct ubit_ev *next;
  ubit_ev_kind_t kind;
  ubit_req_t *req;
  int32_t status;
  char *err;
  char *json;
  char *path;
  int64_t size;
  uint64_t bytes;
  int64_t total;
} ubit_ev_t;

struct bare_ubit_env {
  uv_async_t async;
  uv_mutex_t lock;
  ubit_ev_t *head;
  ubit_ev_t *tail;
  uint32_t pending_ops;
  js_env_t *env;
  js_deferred_teardown_t *teardown;
  bool closing;
};

static char *
dup_cstr(const char *s) {
  if (s == NULL) return NULL;
  size_t len = strlen(s);
  char *copy = (char *) malloc(len + 1);
  if (copy != NULL) {
    memcpy(copy, s, len + 1);
  }
  return copy;
}

static char *
get_js_utf8(js_env_t *env, js_value_t *val) {
  size_t len = 0;
  int err = js_get_value_string_utf8(env, val, NULL, 0, &len);
  if (err != 0) return NULL;
  char *buf = (char *) malloc(len + 1);
  if (buf == NULL) return NULL;
  err = js_get_value_string_utf8(env, val, (utf8_t *) buf, len + 1, NULL);
  if (err != 0) {
    free(buf);
    return NULL;
  }
  buf[len] = '\0';
  return buf;
}

static void
set_str_prop(js_env_t *env, js_value_t *obj, const char *key, const char *val) {
  js_value_t *v;
  int err = js_create_string_utf8(env, (const utf8_t *) (val ? val : ""), (size_t) -1, &v);
  assert(err == 0);
  err = js_set_named_property(env, obj, key, v);
  assert(err == 0);
}

static void
set_opt_i64_prop(js_env_t *env, js_value_t *obj, const char *key, int64_t val) {
  js_value_t *v;
  int err;
  if (val < 0) {
    err = js_get_null(env, &v);
  } else {
    err = js_create_int64(env, val, &v);
  }
  assert(err == 0);
  err = js_set_named_property(env, obj, key, v);
  assert(err == 0);
}

static js_value_t *
build_error_value(js_env_t *env, int32_t status, const char *msg) {
  js_value_t *code;
  js_value_t *message;
  js_value_t *err_val;
  int err = js_create_string_utf8(env, (const utf8_t *) "UBIT_ERR", (size_t) -1, &code);
  assert(err == 0);
  err = js_create_string_utf8(env, (const utf8_t *) (msg ? msg : "ubit error"), (size_t) -1, &message);
  assert(err == 0);
  err = js_create_error(env, code, message, &err_val);
  assert(err == 0);
  if (status > 0) {
    js_value_t *st;
    err = js_create_int32(env, status, &st);
    assert(err == 0);
    err = js_set_named_property(env, err_val, "status", st);
    assert(err == 0);
  }
  return err_val;
}

static void
free_event(ubit_ev_t *ev) {
  if (ev == NULL) return;
  free(ev->err);
  free(ev->json);
  free(ev->path);
  free(ev);
}

static void
enqueue_event(bare_ubit_env_t *e, ubit_ev_t *ev) {
  uv_mutex_lock(&e->lock);
  if (e->closing) {
    uv_mutex_unlock(&e->lock);
    if (ev->req != NULL && (ev->kind == UBIT_EV_INFO_DONE || ev->kind == UBIT_EV_DOWNLOAD_DONE)) {
      free(ev->req);
      ev->req = NULL;
    }
    free_event(ev);
    return;
  }
  ev->next = NULL;
  if (e->tail != NULL) {
    e->tail->next = ev;
  } else {
    e->head = ev;
  }
  e->tail = ev;
  uv_mutex_unlock(&e->lock);

  uv_async_send(&e->async);
}

static void
begin_pending_op(bare_ubit_env_t *e) {
  if (e->pending_ops == 0 && !e->closing) {
    uv_ref((uv_handle_t *) &e->async);
  }
  e->pending_ops++;
}

static void
end_pending_op(bare_ubit_env_t *e) {
  if (e->pending_ops > 0) {
    e->pending_ops--;
    if (e->pending_ops == 0 && !e->closing) {
      uv_unref((uv_handle_t *) &e->async);
    }
  }
}

/* ========================= Rust -> Queue Bridges ========================= */

static void
rust_info_done_bridge(void *ctx, int32_t status, const char *err, const char *json) {
  ubit_req_t *req = (ubit_req_t *) ctx;
  if (req == NULL) return;
  ubit_ev_t *ev = (ubit_ev_t *) calloc(1, sizeof(ubit_ev_t));
  if (ev == NULL) {
    free(req);
    return;
  }
  ev->kind = UBIT_EV_INFO_DONE;
  ev->req = req;
  ev->status = status;
  ev->err = dup_cstr(err);
  ev->json = dup_cstr(json);
  enqueue_event(req->owner, ev);
}

static void
rust_progress_bridge(void *ctx, uint64_t bytes, int64_t total) {
  ubit_req_t *req = (ubit_req_t *) ctx;
  if (req == NULL) return;
  ubit_ev_t *ev = (ubit_ev_t *) calloc(1, sizeof(ubit_ev_t));
  if (ev == NULL) return;
  ev->kind = UBIT_EV_PROGRESS;
  ev->req = req;
  ev->bytes = bytes;
  ev->total = total;
  enqueue_event(req->owner, ev);
}

static void
rust_download_done_bridge(void *ctx, int32_t status, const char *err, const char *path, int64_t size) {
  ubit_req_t *req = (ubit_req_t *) ctx;
  if (req == NULL) return;
  ubit_ev_t *ev = (ubit_ev_t *) calloc(1, sizeof(ubit_ev_t));
  if (ev == NULL) {
    free(req);
    return;
  }
  ev->kind = UBIT_EV_DOWNLOAD_DONE;
  ev->req = req;
  ev->status = status;
  ev->err = dup_cstr(err);
  ev->path = dup_cstr(path);
  ev->size = size;
  enqueue_event(req->owner, ev);
}

/* ========================= Event Loop Drain ========================= */

static void
drain_events_on_loop(uv_async_t *handle) {
  bare_ubit_env_t *e = (bare_ubit_env_t *) handle->data;
  if (e == NULL) return;

  uv_mutex_lock(&e->lock);
  ubit_ev_t *list = e->head;
  e->head = NULL;
  e->tail = NULL;
  bool closing = e->closing;
  uv_mutex_unlock(&e->lock);

  js_env_t *env = e->env;
  js_handle_scope_t *scope;
  int err = js_open_handle_scope(env, &scope);
  assert(err == 0);

  while (list != NULL) {
    ubit_ev_t *ev = list;
    list = ev->next;

    if (closing) {
      if (ev->req != NULL && (ev->kind == UBIT_EV_INFO_DONE || ev->kind == UBIT_EV_DOWNLOAD_DONE)) {
        if (ev->req->on_progress_ref != NULL) {
          js_delete_reference(env, ev->req->on_progress_ref);
        }
        free(ev->req);
      }
      free_event(ev);
      continue;
    }

    switch (ev->kind) {
      case UBIT_EV_INFO_DONE: {
        ubit_req_t *req = ev->req;
        if (ev->err != NULL) {
          js_value_t *e_val = build_error_value(env, ev->status, ev->err);
          js_reject_deferred(env, req->deferred, e_val);
        } else {
          js_value_t *jstr;
          err = js_create_string_utf8(env, (const utf8_t *) (ev->json ? ev->json : "{}"), (size_t) -1, &jstr);
          assert(err == 0);
          js_resolve_deferred(env, req->deferred, jstr);
        }
        free(req);
        end_pending_op(e);
        break;
      }

      case UBIT_EV_PROGRESS: {
        ubit_req_t *req = ev->req;
        if (req != NULL && req->on_progress_ref != NULL) {
          js_value_t *fn;
          if (js_get_reference_value(env, req->on_progress_ref, &fn) == 0 && fn != NULL) {
            js_value_t *obj;
            err = js_create_object(env, &obj);
            assert(err == 0);
            set_opt_i64_prop(env, obj, "bytes", (int64_t) ev->bytes);
            set_opt_i64_prop(env, obj, "total", ev->total);
            js_value_t *recv;
            js_get_undefined(env, &recv);
            js_value_t *argv[1] = { obj };
            js_call_function_with_checkpoint(env, recv, fn, 1, argv, NULL);
          }
        }
        break;
      }

      case UBIT_EV_DOWNLOAD_DONE: {
        ubit_req_t *req = ev->req;
        if (req->on_progress_ref != NULL) {
          js_delete_reference(env, req->on_progress_ref);
          req->on_progress_ref = NULL;
        }
        if (ev->err != NULL) {
          js_value_t *e_val = build_error_value(env, ev->status, ev->err);
          js_reject_deferred(env, req->deferred, e_val);
        } else {
          js_value_t *obj;
          err = js_create_object(env, &obj);
          assert(err == 0);
          set_str_prop(env, obj, "path", ev->path ? ev->path : "");
          set_opt_i64_prop(env, obj, "size", ev->size);
          js_resolve_deferred(env, req->deferred, obj);
        }
        free(req);
        end_pending_op(e);
        break;
      }
    }

    free_event(ev);
  }

  err = js_close_handle_scope(env, scope);
  assert(err == 0);
}

static void
on_async_closed(uv_handle_t *handle) {
  bare_ubit_env_t *e = (bare_ubit_env_t *) handle->data;
  if (e == NULL) return;
  uv_mutex_lock(&e->lock);
  ubit_ev_t *cur = e->head;
  e->head = NULL;
  e->tail = NULL;
  uv_mutex_unlock(&e->lock);
  while (cur != NULL) {
    ubit_ev_t *next = cur->next;
    free_event(cur);
    cur = next;
  }
  uv_mutex_destroy(&e->lock);
  if (e->teardown != NULL) {
    js_finish_deferred_teardown_callback(e->teardown);
  }
  free(e);
}

static void
on_env_teardown(js_deferred_teardown_t *handle, void *data) {
  (void) handle;
  bare_ubit_env_t *e = (bare_ubit_env_t *) data;
  if (e == NULL) return;
  uv_mutex_lock(&e->lock);
  if (e->closing) {
    uv_mutex_unlock(&e->lock);
    return;
  }
  e->closing = true;
  uv_mutex_unlock(&e->lock);
  uv_ref((uv_handle_t *) &e->async);
  uv_close((uv_handle_t *) &e->async, on_async_closed);
}

/* ========================= Cancel External ========================= */

static void
finalize_cancel(js_env_t *env, void *data, void *hint) {
  (void) env;
  (void) hint;
  if (data != NULL) {
    ubit_bare_cancel_free((ubit_bare_cancel_t *) data);
  }
}

static ubit_bare_cancel_t *
maybe_unwrap_cancel(js_env_t *env, js_value_t *val) {
  bool is_ext = false;
  if (js_is_external(env, val, &is_ext) != 0 || !is_ext) return NULL;
  void *ptr = NULL;
  if (js_get_value_external(env, val, &ptr) != 0) return NULL;
  return (ubit_bare_cancel_t *) ptr;
}

/* ========================= Exported JS Functions ========================= */

static js_value_t *
bare_ubit_create_cancel(js_env_t *env, js_callback_info_t *info) {
  (void) info;
  ubit_bare_cancel_t *cancel = ubit_bare_cancel_new();
  if (cancel == NULL) {
    js_throw_error(env, "ENOMEM", "Out of memory");
    return NULL;
  }
  js_value_t *ext;
  int err = js_create_external(env, cancel, finalize_cancel, NULL, &ext);
  assert(err == 0);
  return ext;
}

static js_value_t *
bare_ubit_trip_cancel(js_env_t *env, js_callback_info_t *info) {
  size_t argc = 1;
  js_value_t *argv[1];
  int err = js_get_callback_info(env, info, &argc, argv, NULL, NULL);
  assert(err == 0);
  if (argc >= 1) {
    ubit_bare_cancel_t *cancel = maybe_unwrap_cancel(env, argv[0]);
    if (cancel != NULL) ubit_bare_cancel_trip(cancel);
  }
  return NULL;
}

static js_value_t *
bare_ubit_info(js_env_t *env, js_callback_info_t *info) {
  size_t argc = 4;
  js_value_t *argv[4];
  void *data = NULL;
  int err = js_get_callback_info(env, info, &argc, argv, NULL, &data);
  assert(err == 0);
  bare_ubit_env_t *e = (bare_ubit_env_t *) data;
  if (argc < 1) {
    js_throw_error(env, "EINVAL", "info(url[, configDir, timeoutMs, cancel]) requires a url");
    return NULL;
  }

  char *url = get_js_utf8(env, argv[0]);
  if (url == NULL) {
    js_throw_error(env, "EINVAL", "url must be a string");
    return NULL;
  }
  char *config_dir = argc >= 2 ? get_js_utf8(env, argv[1]) : NULL;
  int64_t timeout_ms = 45000;
  if (argc >= 3) {
    bool is_num = false;
    js_is_number(env, argv[2], &is_num);
    if (is_num) js_get_value_int64(env, argv[2], &timeout_ms);
  }
  if (timeout_ms < 0) timeout_ms = 0;
  ubit_bare_cancel_t *cancel = argc >= 4 ? maybe_unwrap_cancel(env, argv[3]) : NULL;

  js_deferred_t *deferred;
  js_value_t *promise;
  err = js_create_promise(env, &deferred, &promise);
  assert(err == 0);

  ubit_req_t *req = (ubit_req_t *) calloc(1, sizeof(ubit_req_t));
  req->owner = e;
  req->deferred = deferred;

  begin_pending_op(e);
  ubit_bare_info_async(
    url,
    config_dir ? config_dir : "",
    (uint64_t) timeout_ms,
    cancel,
    rust_info_done_bridge,
    req
  );

  free(url);
  free(config_dir);
  return promise;
}

static js_value_t *
bare_ubit_download(js_env_t *env, js_callback_info_t *info) {
  size_t argc = 7;
  js_value_t *argv[7];
  void *data = NULL;
  int err = js_get_callback_info(env, info, &argc, argv, NULL, &data);
  assert(err == 0);
  bare_ubit_env_t *e = (bare_ubit_env_t *) data;
  if (argc < 2) {
    js_throw_error(env, "EINVAL", "download(url, outDir[, configDir, stallTimeoutMs, audio, cancel, onProgress]) requires 2+ arguments");
    return NULL;
  }

  char *url = get_js_utf8(env, argv[0]);
  char *out_dir = get_js_utf8(env, argv[1]);
  if (url == NULL || out_dir == NULL) {
    free(url);
    free(out_dir);
    js_throw_error(env, "EINVAL", "url and outDir must be strings");
    return NULL;
  }
  char *config_dir = argc >= 3 ? get_js_utf8(env, argv[2]) : NULL;
  int64_t stall_ms = 30000;
  if (argc >= 4) {
    bool is_num = false;
    js_is_number(env, argv[3], &is_num);
    if (is_num) js_get_value_int64(env, argv[3], &stall_ms);
  }
  if (stall_ms < 0) stall_ms = 0;

  bool audio = false;
  if (argc >= 5) {
    bool is_bool = false;
    js_is_boolean(env, argv[4], &is_bool);
    if (is_bool) js_get_value_bool(env, argv[4], &audio);
  }
  ubit_bare_cancel_t *cancel = argc >= 6 ? maybe_unwrap_cancel(env, argv[5]) : NULL;

  js_deferred_t *deferred;
  js_value_t *promise;
  err = js_create_promise(env, &deferred, &promise);
  assert(err == 0);

  ubit_req_t *req = (ubit_req_t *) calloc(1, sizeof(ubit_req_t));
  req->owner = e;
  req->deferred = deferred;

  ubit_bare_progress_cb prog_cb = NULL;
  if (argc >= 7) {
    bool is_fn = false;
    js_is_function(env, argv[6], &is_fn);
    if (is_fn) {
      err = js_create_reference(env, argv[6], 1, &req->on_progress_ref);
      assert(err == 0);
      prog_cb = rust_progress_bridge;
    }
  }

  begin_pending_op(e);
  ubit_bare_download_async(
    url,
    out_dir,
    config_dir ? config_dir : "",
    (uint64_t) stall_ms,
    audio ? 1 : 0,
    cancel,
    prog_cb,
    rust_download_done_bridge,
    req
  );

  free(url);
  free(out_dir);
  free(config_dir);
  return promise;
}

static js_value_t *
ubit_exports(js_env_t *env, js_value_t *exports) {
  uv_loop_t *loop = NULL;
  int err = js_get_env_loop(env, &loop);
  assert(err == 0);

  bare_ubit_env_t *e = (bare_ubit_env_t *) calloc(1, sizeof(bare_ubit_env_t));
  assert(e != NULL);
  err = uv_mutex_init(&e->lock);
  assert(err == 0);
  e->env = env;
  e->async.data = e;
  err = uv_async_init(loop, &e->async, drain_events_on_loop);
  assert(err == 0);
  uv_unref((uv_handle_t *) &e->async);

  err = js_add_deferred_teardown_callback(env, on_env_teardown, e, &e->teardown);
  assert(err == 0);

#define V(name, fn) \
  { \
    js_value_t *val; \
    err = js_create_function(env, name, (size_t) -1, fn, e, &val); \
    assert(err == 0); \
    err = js_set_named_property(env, exports, name, val); \
    assert(err == 0); \
  }

  V("createCancel", bare_ubit_create_cancel)
  V("tripCancel", bare_ubit_trip_cancel)
  V("info", bare_ubit_info)
  V("download", bare_ubit_download)
#undef V

  return exports;
}

BARE_MODULE(ubit, ubit_exports)
