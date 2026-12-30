/* SPDX-License-Identifier: GPL-3.0-only
 * Fetch only within the span validated by the caller. A split Thumb-2
 * opcode still leaves through run_xip. No persistent pointers or cache. */
static inline uint32_t fetch_v2(const uint8_t *p)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (!((uintptr_t)p & 1u)) {
        uint16_t op;
        __builtin_memcpy(&op,__builtin_assume_aligned(p,2),2);
        return op;
    }
#endif
    return p[0] | (uint32_t)p[1]<<8;
}

static inline int transfer_v2(uint32_t *reg, uint8_t *ram, size_t size,
    uint32_t address, unsigned width, int load, int sx)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint32_t off=address-UINT32_C(0x18000000);
    if (width==4 && off<size && size-off>=4 && !((uintptr_t)(ram+off)&3u)) {
        void *p=__builtin_assume_aligned(ram+off,4);
        if (load) __builtin_memcpy(reg,p,4);
        else __builtin_memcpy(p,reg,4);
        return 1;
    }
#endif
    return sram_transfer(reg,ram,size,address,width,load,sx);
}
