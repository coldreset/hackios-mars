#ifndef VOICE_TEST_LOCKS_H
#define VOICE_TEST_LOCKS_H
#include <stdint.h>
typedef struct { int unused; } lck_grp_t;
typedef struct { int unused; } lck_mtx_t;
#define LCK_GRP_DECLARE(name, text) lck_grp_t name __attribute__((unused))
#define LCK_MTX_DECLARE(name, group) lck_mtx_t name
static inline void lck_mtx_lock(lck_mtx_t *lock) { (void)lock; }
static inline void lck_mtx_unlock(lck_mtx_t *lock) { (void)lock; }
#endif
