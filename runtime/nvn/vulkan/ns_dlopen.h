#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
// Opens the shared object `path` in a linker namespace that reaches the platform's libraries. NULL (with a reason in
// `err`, empty when this build has no such loader) if it fails.
void *vk_ns_dlopen(const char *path, char *err, size_t errsz);
#ifdef __cplusplus
}
#endif
