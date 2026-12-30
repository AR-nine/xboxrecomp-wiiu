#ifndef HAL_TEXTURE_BYTES_H
#define HAL_TEXTURE_BYTES_H
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
typedef enum { HAL_TEX_BGRA8, HAL_TEX_RGBA8, HAL_TEX_BC1, HAL_TEX_BC2, HAL_TEX_BC3 } HalTexFormat;
typedef struct { HalTexFormat format; unsigned width,height; const void *data; size_t length,row_bytes; } HalTexImage;
typedef struct { size_t columns,rows,bytes_per_unit,row_bytes; } HalTexLayout;
/* BC units are 4x4 blocks; RGBA units are pixels. Source is linear and already untiled. */
bool hal_tex_layout(HalTexFormat format,unsigned width,unsigned height,HalTexLayout *out);
bool hal_tex_expand_bc(const HalTexImage *src,void *dst,size_t length,size_t pitch);
bool hal_tex_copy_linear(const HalTexImage *src,void *dest,size_t dest_length,size_t dest_row_bytes);
/* NV2A 2D Morton layout: power-of-two uncompressed dimensions, compact rectangular interleave. BC data is always linear in block rows. */
bool hal_tex_copy_morton(const HalTexImage *src,void *dest,size_t dest_length,size_t dest_row_bytes);
bool hal_tex_morton_offset(unsigned width,unsigned height,unsigned x,unsigned y,size_t *offset);
bool hal_tex_selftest(void);
#endif
