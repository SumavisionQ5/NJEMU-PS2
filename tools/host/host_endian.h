/* Keep this file named host_endian.h, not endian.h. The host tools add this
 * directory to the compiler's -I path; a file called endian.h would shadow
 * the system <endian.h> that glibc's <ctype.h> includes, leaving __BYTE_ORDER
 * undefined. ctype.h then picks its big-endian bit layout and isalpha(),
 * isdigit() and isspace() silently return wrong results on little-endian
 * hosts, which breaks every resource generator. */
#ifndef NJEMU_HOST_ENDIAN_H
#define NJEMU_HOST_ENDIAN_H

#include <stdint.h>

#include "file.h"

int host_append_le16(host_buffer_t *buffer, uint16_t value);
int host_append_le32(host_buffer_t *buffer, uint32_t value);
uint16_t host_read_le16(const uint8_t *data);
uint32_t host_read_le32(const uint8_t *data);

#endif
