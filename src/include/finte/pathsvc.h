/* Path/namespace policy adapter and user-space FS service primitives.
 *
 * The legacy process ABI (native open/stat/exec and the Linux compatibility
 * layer) resolves paths through this explicit compatibility adapter. The
 * user-space filesystem service instead holds its own namespace capability,
 * normalizes client paths itself and calls the low-level service primitives
 * below to obtain object-bound file capabilities. Neither path is spread
 * across process.c. */
#ifndef FINTE_PATHSVC_H
#define FINTE_PATHSVC_H

#include "finte/object.h"
#include "finte/disk.h"

/* Pick a namespace capability from a Flow with the required rights. */
int finte_path_ns_lookup_flow(fflow_t *f, uint32_t need, const char **root_out);

/* Resolve a client-style path against a namespace root (normalizes slashes
 * and dot components, rejects escaping ".."). */
int finte_path_normalize(const char *root, const char *path, char *out,
                         size_t cap);

/* Compatibility adapter used by native/Linux path calls in process.c. */
int finte_path_resolve_flow(fflow_t *f, uint32_t need, const char *path,
                            char *full, size_t cap);
/* Resolve a normalized virtual path through an explicit namespace capability
 * (used by FS_RESOLVE and the user-space filesystem service). */
int finte_path_resolve_cap(fflow_t *f, uint16_t ns_cap, uint32_t need,
                           const char *path, char *full, size_t cap);
int finte_path_stat_resolved(const char *full, fdfs_stat_t *out);
int finte_path_stat_flow(fflow_t *f, const char *path, fdfs_stat_t *out);
int finte_path_is_canonical(const char *full);

/* Read the namespace view root for a held namespace capability. */
int finte_path_ns_root_copy(fflow_t *f, uint16_t ns_cap, char *out,
                            size_t cap);

/* User-space filesystem service primitives. The arguments are already
 * normalized by the service; the kernel still verifies the path stays inside
 * the namespace capability's view and checks the capability's rights, then
 * returns an object-bound file capability or stat data. */
int finte_path_service_open(fflow_t *f, uint16_t ns_cap, const char *full,
                            uint32_t flags, int *out_slot);
int finte_path_service_open_as(fflow_t *f, uint16_t ns_cap, const char *full,
                               uint32_t flags, uint32_t uid, uint32_t gid,
                               int *out_slot);
int finte_path_service_stat(fflow_t *f, uint16_t ns_cap, const char *full,
                            fdfs_stat_t *out);
int finte_path_service_rename(fflow_t *f, uint16_t ns_cap,
                              const char *from_full, const char *to_full);
int finte_path_service_unlink(fflow_t *f, uint16_t ns_cap,
                              const char *full);
int finte_path_ns_changes(fflow_t *f, uint16_t ns_cap, uint32_t need);

/* Kernel bridge for FS_BIND: routes legacy native/Linux path callers over an
 * explicitly bound FS service endpoint pair. */
int finte_path_fs_bound(const fflow_t *f);
int finte_path_fs_open(fflow_t *f, const char *path, uint32_t flags,
                       uint32_t uid, uint32_t gid, int *out_slot);
int finte_path_fs_stat(fflow_t *f, const char *path, fdfs_stat_t *out);
int finte_path_fs_read_image(fflow_t *f, const char *path,
                             const uint8_t **image, uint32_t *size,
                             void **owned, size_t *owned_bytes);

#endif /* FINTE_PATHSVC_H */
