/*
 * Minimal devmem replacement for systems (e.g. Debian-based rootfs) that
 * don't ship busybox's devmem applet.
 *
 * Usage: devmem ADDRESS [WIDTH [VALUE]]
 *   ADDRESS  physical address to read/write (e.g. 0x80230000)
 *   WIDTH    access width in bits: 8, 16, 32 or 64 (default 32)
 *   VALUE    value to write; if omitted, ADDRESS is read instead
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#define DEVMEM_PATH "/dev/mem"

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s ADDRESS [WIDTH [VALUE]]\n"
		"  ADDRESS  address to read/write (e.g. 0x80230000)\n"
		"  WIDTH    access width in bits: 8, 16, 32 or 64 (default 32)\n"
		"  VALUE    value to write (if omitted, ADDRESS is read)\n",
		prog);
}

int main(int argc, char *argv[])
{
	if (argc < 2 || argc > 4) {
		usage(argv[0]);
		return 1;
	}

	unsigned long long address = strtoull(argv[1], NULL, 0);
	unsigned int width = 32;
	int do_write = 0;
	unsigned long long value = 0;

	if (argc >= 3) {
		width = (unsigned int)strtoul(argv[2], NULL, 0);
		if (width != 8 && width != 16 && width != 32 && width != 64) {
			fprintf(stderr, "Invalid width '%s': must be 8, 16, 32 or 64\n", argv[2]);
			return 1;
		}
	}
	if (argc == 4) {
		value = strtoull(argv[3], NULL, 0);
		do_write = 1;
	}

	int fd = open(DEVMEM_PATH, (do_write ? O_RDWR : O_RDONLY) | O_SYNC);
	if (fd < 0) {
		fprintf(stderr, "open(%s) failed: %s\n", DEVMEM_PATH, strerror(errno));
		return 1;
	}

	long page_size = sysconf(_SC_PAGESIZE);
	unsigned long long page_mask = (unsigned long long)page_size - 1;
	off_t page_base = (off_t)(address & ~page_mask);
	off_t page_offset = (off_t)(address & page_mask);
	size_t map_size = (size_t)page_offset + (width / 8);
	if (map_size < (size_t)page_size)
		map_size = (size_t)page_size;

	void *map = mmap(NULL, map_size, do_write ? (PROT_READ | PROT_WRITE) : PROT_READ,
			  MAP_SHARED, fd, page_base);
	if (map == MAP_FAILED) {
		fprintf(stderr, "mmap failed: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	volatile void *vaddr = (char *)map + page_offset;

	switch (width) {
	case 8: {
		volatile uint8_t *p = (volatile uint8_t *)vaddr;
		if (do_write)
			*p = (uint8_t)value;
		else
			printf("0x%02X\n", *p);
		break;
	}
	case 16: {
		volatile uint16_t *p = (volatile uint16_t *)vaddr;
		if (do_write)
			*p = (uint16_t)value;
		else
			printf("0x%04X\n", *p);
		break;
	}
	case 32: {
		volatile uint32_t *p = (volatile uint32_t *)vaddr;
		if (do_write)
			*p = (uint32_t)value;
		else
			printf("0x%08X\n", *p);
		break;
	}
	case 64: {
		volatile uint64_t *p = (volatile uint64_t *)vaddr;
		if (do_write)
			*p = (uint64_t)value;
		else
			printf("0x%016llX\n", (unsigned long long)*p);
		break;
	}
	}

	munmap(map, map_size);
	close(fd);
	return 0;
}
