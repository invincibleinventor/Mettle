/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef METTLE_VM_PAGE_SIZE_H
#define METTLE_VM_PAGE_SIZE_H

#include <unistd.h>

#define vm_page_size ((size_t)sysconf(_SC_PAGESIZE))

#endif
