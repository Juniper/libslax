/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 *
 * Internal to libpin: allocation helpers built on libxo's allocator.
 * All libpin memory comes from xo_realloc() and goes back through
 * xo_free(), so it can be traded with libxo (which allocates the
 * strings its evaluator returns the same way) and follows
 * xo_set_allocator().  Memory from libc, such as getline()'s buffer,
 * is still released with free().
 */

#ifndef LIBSLAX_PIN_ALLOC_H
#define LIBSLAX_PIN_ALLOC_H

#include <stdint.h>
#include <string.h>

#include <libxo/xo.h>
#include <libxo/xo_buf.h>

/*
 * Return 'count' zeroed elements of 'size' bytes, or NULL on overflow
 * or allocation failure.
 */
static inline void *
pin_calloc (size_t count, size_t size)
{
    if (size != 0 && count > SIZE_MAX / size)
	return NULL;

    size_t len = count * size;
    void *ptr = xo_realloc(NULL, len ? len : 1);
    if (ptr)
	memset(ptr, 0, len);

    return ptr;
}

/* Return a copy of the first 'len' bytes of 'str', NUL-terminated */
static inline char *
pin_strndup (const char *str, size_t len)
{
    size_t slen = strnlen(str, len);
    char *cp = xo_realloc(NULL, slen + 1);
    if (cp == NULL)
	return NULL;

    memcpy(cp, str, slen);
    cp[slen] = '\0';
    return cp;
}

/* Return a copy of 'str' */
static inline char *
pin_strdup (const char *str)
{
    return pin_strndup(str, strlen(str));
}

#endif /* LIBSLAX_PIN_ALLOC_H */
