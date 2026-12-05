/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef METTLE_SYS_SYSCTL_H
#define METTLE_SYS_SYSCTL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

static inline int
sysctlbyname(const char *name, void *out, size_t *len, const void *in, size_t in_len)
{
   (void)in;
   (void)in_len;

   if (!strcmp(name, "hw.memsize") && out && len && *len >= sizeof(uint64_t)) {
      *(uint64_t *)out = (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE);
      *len = sizeof(uint64_t);
      return 0;
   }
   return -1;
}

#endif
