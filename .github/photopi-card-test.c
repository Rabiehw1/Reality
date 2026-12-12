
#include <assert.h>
#include <share.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "device/cart/cart.h"
#include "main/rom.h"

m64p_rom_header ROM_HEADER;

void DebugMessage(int level, const char* message, ...)
{
    (void)level;
    (void)message;
}

FILE* osal_file_open_locked(const char* path, const char* mode)
{
    return _fsopen(path, mode, _SH_DENYWR);
}

static void wr(struct cart* cart, uint32_t reg, uint8_t value)
{
    write_cart_smartmedia(cart, 0x0fe70100 + reg * 4, value, 0xffffffff);
}

static uint32_t rd(struct cart* cart, uint32_t reg)
{
    uint32_t value = 0;
    read_cart_smartmedia(cart, 0x0fe70100 + reg * 4, &value);
    return value;
}

static void unlock(struct cart* cart)
{
    wr(cart, 15, 1);
    wr(cart, 15, 0);
    assert(rd(cart, 8) == 0xf0);
    assert(rd(cart, 9) == 0xff);
    wr(cart, 8, 0x94);
    wr(cart, 9, 0x59);
    assert(rd(cart, 0) == 0x43);
}

static void page_address(struct cart* cart, uint16_t page)
{
    wr(cart, 2, 0);
    wr(cart, 2, (uint8_t)page);
    wr(cart, 2, (uint8_t)(page >> 8));
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    const char* path = argv[1];
    struct cart cart = {0};
    struct cart other = {0};
    open_cart_smartmedia(&cart, path);
    assert(cart.smartmedia[0].image_size == 8650752);
    open_cart_smartmedia(&other, path);
    assert(other.smartmedia[0].image_size == 0);
    close_cart_smartmedia(&other);
    poweron_cart_smartmedia(&cart);
    unlock(&cart);
    wr(&cart, 1, 0x90);
    wr(&cart, 2, 0);
    assert(rd(&cart, 3) == 0x98);
    assert(rd(&cart, 3) == 0xed);

    wr(&cart, 1, 0);
    page_address(&cart, 16);
    for (unsigned i = 0; i < 510; ++i) (void)rd(&cart, 3);
    assert(rd(&cart, 3) == 0x55);
    assert(rd(&cart, 3) == 0xaa);

    wr(&cart, 1, 0);
    wr(&cart, 1, 0x80);
    page_address(&cart, 512);
    for (unsigned i = 0; i < 528; ++i) wr(&cart, 3, i == 16 ? 0x7b : i < 512 ? 0x6a : 0xff);
    wr(&cart, 1, 0x10);
    wr(&cart, 1, 0x70);
    assert(rd(&cart, 3) == 0xc0);
    close_cart_smartmedia(&cart);

    open_cart_smartmedia(&cart, path);
    poweron_cart_smartmedia(&cart);
    unlock(&cart);
    wr(&cart, 1, 0);
    page_address(&cart, 512);
    for (unsigned i = 0; i < 512; ++i) assert(rd(&cart, 3) == (i == 16 ? 0x7b : 0x6a));
    for (unsigned i = 0; i < 16; ++i) (void)rd(&cart, 3);
    assert(rd(&cart, 4) == 0);
    assert(rd(&cart, 5) == 0);
    assert(rd(&cart, 6) == 0);
    assert(rd(&cart, 7) == 0);

    wr(&cart, 1, 0x60);
    wr(&cart, 2, 0);
    wr(&cart, 2, 2);
    wr(&cart, 1, 0xd0);
    close_cart_smartmedia(&cart);
    open_cart_smartmedia(&cart, path);
    poweron_cart_smartmedia(&cart);
    unlock(&cart);
    wr(&cart, 1, 0);
    page_address(&cart, 512);
    for (unsigned i = 0; i < 528; ++i) assert(rd(&cart, 3) == 0xff);
    close_cart_smartmedia(&cart);
    puts("SmartMedia create, writer exclusion, program, reload, ECC and erase verified");
    return 0;
}
