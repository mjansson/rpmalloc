/* memalign for the Windows heap build, which has no shim. rptest allocates with memalign at alignments of 8 and 16
 * bytes and frees with free. The Windows heap aligns every block to MEMORY_ALLOCATION_ALIGNMENT, 16 bytes on x64, so
 * malloc serves those alignments. */

#include <stdlib.h>

void*
memalign(size_t alignment, size_t size) {
	if (alignment > 16)
		abort();
	return malloc(size);
}
