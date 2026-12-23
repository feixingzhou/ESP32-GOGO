#pragma once

#include <string.h>
#include "lwip/sys.h"

// Keep the SDK's zero-state test and teach it to accept allocation failure.
// netconn can then propagate ERR_MEM without dereferencing address zero.
static inline int gogo_lwip_sem_valid(const sys_sem_t* sem)
{
    const sys_sem_t empty = {0};
    return sem != NULL && memcmp(sem, &empty, sizeof(empty)) != 0;
}

#undef sys_sem_valid
#define sys_sem_valid(sem) gogo_lwip_sem_valid(sem)
