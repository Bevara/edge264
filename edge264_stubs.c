/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * aligned_alloc is exported by mm_solver_minimal but not by the full solvers,
 * which do export memalign, from the same allocator: what it returns is
 * released with the solver's free, as edge264 does.
 */
#include <stddef.h>

void *memalign(size_t alignment, size_t size);

void *aligned_alloc(size_t alignment, size_t size)
{
	return memalign(alignment, size);
}
