#ifndef UBIT_BARE_H
#define UBIT_BARE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ubit_bare_cancel ubit_bare_cancel_t;

typedef void (*ubit_bare_info_cb)(
  void *ctx,
  int32_t status,
  const char *err,
  const char *json
);

typedef void (*ubit_bare_progress_cb)(
  void *ctx,
  uint64_t bytes,
  int64_t total
);

typedef void (*ubit_bare_download_cb)(
  void *ctx,
  int32_t status,
  const char *err,
  const char *path,
  int64_t size
);

ubit_bare_cancel_t *ubit_bare_cancel_new(void);
void ubit_bare_cancel_trip(ubit_bare_cancel_t *cancel);
void ubit_bare_cancel_free(ubit_bare_cancel_t *cancel);

void ubit_bare_info_async(
  const char *url,
  const char *config_dir,
  uint64_t timeout_ms,
  ubit_bare_cancel_t *cancel,
  ubit_bare_info_cb cb,
  void *ctx
);

void ubit_bare_download_async(
  const char *url,
  const char *out_dir,
  const char *config_dir,
  uint64_t stall_timeout_ms,
  int32_t audio,
  ubit_bare_cancel_t *cancel,
  ubit_bare_progress_cb prog_cb,
  ubit_bare_download_cb done_cb,
  void *ctx
);

#ifdef __cplusplus
}
#endif

#endif /* UBIT_BARE_H */
