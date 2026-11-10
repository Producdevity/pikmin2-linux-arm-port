#ifndef PIKMIN2_NATIVE_GX_FIFO_H
#define PIKMIN2_NATIVE_GX_FIFO_H

/* The write-gather pipe at 0xCC008000. Writes append big-endian command bytes
 * to the current CPU FIFO target: a staging chunk the GPU thread decodes, or a
 * display list being recorded. */

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct P2GxStage {
    uint8_t* cur;
    uint8_t* end;
} P2GxStage;

extern P2GxStage p2_gx_stage;

/* Arrays of 32-bit numbers the game fills natively for GXSetArray (not file
 * data): the GX converts them to canonical order while the registration lasts.
 * Release before the memory is reused. */
void p2_gx_host_order_array(const void* base, unsigned long bytes);
void p2_gx_release_array(const void* base);

/* Makes room for bytes more bytes (submits the chunk, or flags list overflow). */
void p2_gx_reserve(unsigned bytes);

static inline void p2_gx_u8(uint8_t value)
{
    if (p2_gx_stage.end - p2_gx_stage.cur < 1) p2_gx_reserve(1);
    *p2_gx_stage.cur++ = value;
}

static inline void p2_gx_u16(uint16_t value)
{
    if (p2_gx_stage.end - p2_gx_stage.cur < 2) p2_gx_reserve(2);
    p2_gx_stage.cur[0] = (uint8_t)(value >> 8);
    p2_gx_stage.cur[1] = (uint8_t)value;
    p2_gx_stage.cur += 2;
}

static inline void p2_gx_u32(uint32_t value)
{
    if (p2_gx_stage.end - p2_gx_stage.cur < 4) p2_gx_reserve(4);
    p2_gx_stage.cur[0] = (uint8_t)(value >> 24);
    p2_gx_stage.cur[1] = (uint8_t)(value >> 16);
    p2_gx_stage.cur[2] = (uint8_t)(value >> 8);
    p2_gx_stage.cur[3] = (uint8_t)value;
    p2_gx_stage.cur += 4;
}

static inline void p2_gx_f32(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof bits);
    p2_gx_u32(bits);
}

#ifdef __cplusplus
}
#endif

/* The SDK's matrix writers take the pipe's address as a destination they ignore. */
#define GXWGFifo p2_gx_stage

#define GX_WRITE_U8(val)  p2_gx_u8((uint8_t)(val))
#define GX_WRITE_S8(val)  p2_gx_u8((uint8_t)(int8_t)(val))
#define GX_WRITE_U16(val) p2_gx_u16((uint16_t)(val))
#define GX_WRITE_S16(val) p2_gx_u16((uint16_t)(int16_t)(val))
#define GX_WRITE_U32(val) p2_gx_u32((uint32_t)(val))
#define GX_WRITE_S32(val) p2_gx_u32((uint32_t)(int32_t)(val))
#define GX_WRITE_F32(val) p2_gx_f32((float)(val))

#endif
