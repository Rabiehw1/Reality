/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - cart.c                                                  *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2017 Bobby Smiles                                       *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "cart.h"

#include "api/callbacks.h"
#include "api/m64p_types.h"

#include "main/rom.h"
#include "osal/files.h"
#include <errno.h>

#include "device/r4300/r4300_core.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void process_cart_command(void* jbd,
    const uint8_t* tx, const uint8_t* tx_buf,
    uint8_t* rx, uint8_t* rx_buf)
{
    struct cart* cart = (struct cart*)jbd;

    uint8_t cmd = tx_buf[0];

    switch (cmd)
    {
    case JCMD_RESET:
        /* TODO: perform internal reset */
        /* fall through */
    case JCMD_STATUS: {
        JOYBUS_CHECK_COMMAND_FORMAT(1, 3)

        if (cart->eeprom.type) {
            /* set type, status, and extra */
            rx_buf[0] = (uint8_t)(cart->eeprom.type >> 0);
            rx_buf[1] = (uint8_t)(cart->eeprom.type >> 8);
            rx_buf[2] = 0x00;
        }
        else {
            *rx |= 0x80;
        }
    } break;

    case JCMD_EEPROM_READ: {
        JOYBUS_CHECK_COMMAND_FORMAT(2, 8)
        eeprom_read_block(&cart->eeprom, tx_buf[1], &rx_buf[0]);
    } break;

    case JCMD_EEPROM_WRITE: {
        JOYBUS_CHECK_COMMAND_FORMAT(10, 1)
        eeprom_write_block(&cart->eeprom, tx_buf[1], &tx_buf[2], &rx_buf[0]);
    } break;

    case JCMD_AF_RTC_STATUS: {
        JOYBUS_CHECK_COMMAND_FORMAT(1, 3)

        /* set type and status */
        rx_buf[0] = (uint8_t)(JDT_AF_RTC >> 0);
        rx_buf[1] = (uint8_t)(JDT_AF_RTC >> 8);
        rx_buf[2] = 0x00;
    } break;

    case JCMD_AF_RTC_READ: {
        JOYBUS_CHECK_COMMAND_FORMAT(2, 9)
        af_rtc_read_block(&cart->af_rtc, tx_buf[1], &rx_buf[0], &rx_buf[8]);
    } break;

    case JCMD_AF_RTC_WRITE: {
        JOYBUS_CHECK_COMMAND_FORMAT(10, 1)
        af_rtc_write_block(&cart->af_rtc, tx_buf[1], &tx_buf[2], &rx_buf[0]);
    } break;

    default:
        DebugMessage(M64MSG_WARNING, "cart: Unknown command %02x %02x %02x",
            *tx, *rx, cmd);
    }
}

const struct joybus_device_interface
    g_ijoybus_device_cart =
{
    NULL,
    process_cart_command,
    NULL
};

void init_cart(struct cart* cart,
               /* AF-RTC */
               void* af_rtc_clock, const struct clock_backend_interface* iaf_rtc_clock,
               /* cart ROM */
               uint8_t* rom, size_t rom_size,
               struct r4300_core* r4300,
               struct pi_controller* pi,
               /* eeprom */
               uint16_t eeprom_type,
               void* eeprom_storage, const struct storage_backend_interface* ieeprom_storage,
               /* flashram */
               uint32_t flashram_type,
               void* flashram_storage, const struct storage_backend_interface* iflashram_storage,
               const uint8_t* dram,
               /* sram */
               void* sram_storage, const struct storage_backend_interface* isram_storage)
{
    init_af_rtc(&cart->af_rtc,
        af_rtc_clock, iaf_rtc_clock);

    init_cart_rom(&cart->cart_rom,
        rom, rom_size,
        r4300,
        pi);

    init_eeprom(&cart->eeprom,
        eeprom_type, eeprom_storage, ieeprom_storage);

    init_flashram(&cart->flashram,
        flashram_type,
        flashram_storage, iflashram_storage, r4300->rdram);

    init_sram(&cart->sram,
        sram_storage, isram_storage, r4300->rdram);

    memset(cart->smartmedia, 0, sizeof(cart->smartmedia));

    if (ROM_SETTINGS.savetype == SAVETYPE_SRAM)
        cart->use_flashram = -1;
    else if (ROM_SETTINGS.savetype == SAVETYPE_FLASH_RAM)
        cart->use_flashram = 1;
    else
        cart->use_flashram = 0;
}


enum { SMARTMEDIA_IMAGE_SIZE = 0x108000 * 8 };

static void put16(uint8_t* bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static uint8_t parity(uint32_t value)
{
    uint8_t result = 0;
    for (; value; value >>= 1)
        result ^= value & 1;
    return result;
}

static uint32_t page_ecc(const uint8_t* data)
{
    static const uint8_t columns[8] = { 0x55, 0x56, 0x59, 0x5a, 0x65, 0x66, 0x69, 0x6a };
    uint8_t col = 0, row = 0, inverse_row = 0;
    for (uint32_t i = 0; i < 256; ++i) {
        uint8_t bits = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            if (data[i] & (1u << bit))
                bits ^= columns[bit];
        }
        col ^= (uint8_t)((bits & 0x3f) << 2);
        if (bits & 0x40) {
            row ^= (uint8_t)i;
            inverse_row ^= (uint8_t)~i;
        }
    }
    uint32_t ecc = (uint8_t)~col;
    for (unsigned i = 0; i < 8; ++i) {
        ecc |= (((~row >> (7 - i)) & 1u) << (23 - 2 * i));
        ecc |= (((~inverse_row >> (7 - i)) & 1u) << (22 - 2 * i));
    }
    return ecc;
}

static void store_ecc(uint8_t* bytes, uint32_t ecc)
{
    bytes[0] = (uint8_t)(ecc >> 8);
    bytes[1] = (uint8_t)(ecc >> 16);
    bytes[2] = (uint8_t)ecc;
}

static uint32_t load_ecc(const uint8_t* bytes)
{
    return (uint32_t)bytes[1] << 16 | (uint32_t)bytes[0] << 8 | bytes[2];
}

static void format_card(uint8_t* image)
{
    /* SSFDC 8 MiB / 512-byte pages with 16 spare bytes, FAT12 geometry.
     * Physical block zero holds the card information signature. */
    enum { PAGE = 528, PAGES_PER_BLOCK = 16, PARTITION = 25, ROOT_END = 48 };
    static const uint8_t signature[] = { 1, 3, 0xd9, 1, 0xff, 0x18, 2, 0xdf, 1, 0x20 };
    memset(image, 0xff, SMARTMEDIA_IMAGE_SIZE);
    memcpy(image, signature, sizeof(signature));
    memcpy(image + 256, signature, sizeof(signature));
    memset(image + 518, 0, 2);
    memset(image + 523, 0, 2);
    store_ecc(image + 525, page_ecc(image));
    store_ecc(image + 520, page_ecc(image + 256));

    for (unsigned lba = 0; lba < ROOT_END; ++lba) {
        uint8_t* p = image + (lba + PAGES_PER_BLOCK) * PAGE;
        memset(p, 0, 512);
        if (lba == 0) {
            p[0x1be] = 0x80;
            p[0x1bf] = 1;
            p[0x1c0] = 10;
            p[0x1c2] = 1;
            p[0x1c3] = 3;
            p[0x1c4] = 16;
            p[0x1c5] = 249;
            put16(p + 0x1c6, PARTITION);
            put16(p + 0x1ca, 16000 - PARTITION);
        } else if (lba == PARTITION) {
            p[0] = 0xeb;
            p[1] = 0x3c;
            p[2] = 0x90;
            memcpy(p + 3, "MSDOS5.0", 8);
            put16(p + 11, 512);
            p[13] = 16;
            p[14] = 1;
            p[16] = 2;
            put16(p + 17, 256);
            put16(p + 19, 16000 - PARTITION);
            p[21] = 0xf8;
            p[22] = 3;
            p[24] = 16;
            p[26] = 4;
            p[28] = PARTITION;
            p[38] = 0x29;
            memcpy(p + 43, "PHOTOPI    FAT12   ", 19);
        } else if (lba == 26 || lba == 29) {
            p[0] = 0xf8;
            p[1] = p[2] = 0xff;
        } else if (lba < PARTITION) {
            memset(p, 0xff, 512);
        }
        if (lba == 0 || lba == PARTITION) {
            p[510] = 0x55;
            p[511] = 0xaa;
        }

        const uint16_t address = (uint16_t)(0x1000 | ((lba / PAGES_PER_BLOCK) << 1));
        p[518] = p[523] = (uint8_t)(address >> 8);
        p[519] = p[524] = (uint8_t)address | parity(address);
        store_ecc(p + 525, page_ecc(p));
        store_ecc(p + 520, page_ecc(p + 256));
    }
}

static int write_card_range(struct smartmedia_slot* slot, uint32_t offset, uint32_t size)
{
    return fseek(slot->file, (long)offset, SEEK_SET) == 0
        && fwrite(slot->image + offset, 1, size, slot->file) == size
        && fflush(slot->file) == 0;
}

void open_cart_smartmedia(struct cart* cart, const char* path)
{
    struct smartmedia_slot* slot = &cart->smartmedia[0];
    FILE* file = osal_file_open_locked(path, "r+b");
    int created = 0;
    if (file == NULL && errno == ENOENT) {
        file = osal_file_open_locked(path, "w+bx");
        created = file != NULL;
    }
    if (file == NULL) {
        DebugMessage(M64MSG_WARNING, "Could not open SmartMedia card %s", path);
        return;
    }

    const size_t size = SMARTMEDIA_IMAGE_SIZE;
    uint8_t* image = malloc(size);
    if (image == NULL) {
        fclose(file);
        DebugMessage(M64MSG_ERROR, "Could not allocate SmartMedia card");
        return;
    }

    slot->file = file;
    slot->image = image;
    slot->image_size = (uint32_t)size;
    int ready;
    if (created) {
        format_card(image);
        ready = write_card_range(slot, 0, slot->image_size);
    } else {
        ready = fread(image, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
    }
    if (!ready) {
        close_cart_smartmedia(cart);
        DebugMessage(M64MSG_WARNING, "SmartMedia card could not be initialized or has the wrong size: %s", path);
        return;
    }
    DebugMessage(M64MSG_INFO, "SmartMedia card %s: %s",
        created ? "created" : "loaded", path);
}

void close_cart_smartmedia(struct cart* cart)
{
    struct smartmedia_slot* slot = &cart->smartmedia[0];
    if (slot->file != NULL)
        fclose(slot->file);
    free(slot->image);
    slot->file = NULL;
    slot->image = NULL;
    slot->image_size = 0;
}

static void read_page_ecc(struct smartmedia_slot* slot, const uint8_t* page)
{
    for (unsigned half = 0; half < 2; ++half) {
        unsigned spare = half ? 520 : 525;
        uint32_t syndrome = page_ecc(page + half * 256) ^ load_ecc(page + spare);
        slot->ecc_byte[half] = 0;
        slot->ecc_bit[half] = 0;
        if (syndrome == 0)
            continue;
        if (((syndrome ^ (syndrome >> 1)) & 0x555554u) != 0x555554u) {
            slot->ecc_byte[half] = 0xff;
            slot->ecc_bit[half] = 0xff;
            continue;
        }
        for (unsigned i = 0; i < 8; ++i)
            slot->ecc_byte[half] |= (uint8_t)((syndrome >> (23 - 2 * i) & 1) << (7 - i));
        for (unsigned i = 0; i < 3; ++i)
            slot->ecc_bit[half] |= (uint8_t)((syndrome >> (7 - 2 * i) & 1) << (2 - i));
    }
}
enum {
    SMARTMEDIA_READ_PAGE = 0x00,
    SMARTMEDIA_READ_SECOND_HALF = 0x01,
    SMARTMEDIA_PROGRAM_CONFIRM = 0x10,
    SMARTMEDIA_READ_SPARE = 0x50,
    SMARTMEDIA_ERASE = 0x60,
    SMARTMEDIA_PROGRAM = 0x80,
    SMARTMEDIA_ERASE_CONFIRM = 0xd0,
    SMARTMEDIA_READ_STATUS = 0x70,
    SMARTMEDIA_READ_ID = 0x90,
    SMARTMEDIA_RESET = 0xff,
    SMARTMEDIA_PHYSICAL_PAGE = 528
};


static void smartmedia_program(struct smartmedia_slot* slot)
{
    if (slot->command != SMARTMEDIA_PROGRAM || slot->address_cycles != 3
        || slot->offset >= slot->image_size
        || slot->program_count > slot->image_size - slot->offset
        || slot->program_count > SMARTMEDIA_PHYSICAL_PAGE - slot->offset % SMARTMEDIA_PHYSICAL_PAGE) {
        slot->failed = 1;
        return;
    }
    for (uint32_t i = 0; i < slot->program_count; ++i)
        slot->image[slot->offset + i] &= slot->program_data[i];
    slot->failed = !write_card_range(slot, slot->offset, slot->program_count);
}

static void smartmedia_erase(struct smartmedia_slot* slot)
{
    const uint32_t block_size = SMARTMEDIA_PHYSICAL_PAGE * 16;
    const uint32_t address = (slot->page / 16) * block_size;
    if (slot->command != SMARTMEDIA_ERASE || slot->address_cycles != 2
        || address >= slot->image_size || block_size > slot->image_size - address) {
        slot->failed = 1;
        return;
    }
    memset(&slot->image[address], 0xff, block_size);
    slot->failed = !write_card_range(slot, address, block_size);
}
static void smartmedia_command(struct smartmedia_slot* slot, uint8_t command)
{
    if (command == SMARTMEDIA_PROGRAM_CONFIRM)
        smartmedia_program(slot);
    else if (command == SMARTMEDIA_ERASE_CONFIRM)
        smartmedia_erase(slot);
    else if (command == SMARTMEDIA_RESET)
        slot->failed = 0;
    slot->program_count = 0;
    slot->command = command;
    slot->address_cycles = 0;
    slot->page = 0;
    slot->offset = 0;
    if (command == SMARTMEDIA_READ_SECOND_HALF)
        slot->offset = 256;
    else if (command == SMARTMEDIA_READ_SPARE)
        slot->offset = 512;

}

static void smartmedia_address(struct smartmedia_slot* slot, uint8_t data)
{
    if (slot->command == SMARTMEDIA_READ_ID) {
        slot->address_cycles = 1;
        slot->offset = data;
        return;
    }
    if (slot->command == SMARTMEDIA_ERASE) {
        if (slot->address_cycles < 2) {
            slot->page |= (uint16_t)data << (slot->address_cycles * 8);
            ++slot->address_cycles;
        }
        return;
    }
    switch (slot->address_cycles) {
    case 0:
        slot->offset += data;
        break;
    case 1:
        slot->page = data;
        break;
    case 2:
        slot->page |= (uint16_t)data << 8;
        slot->offset += (uint32_t)slot->page * SMARTMEDIA_PHYSICAL_PAGE;
        break;
    default:
        return;
    }
    ++slot->address_cycles;
}

static uint8_t smartmedia_data(struct smartmedia_slot* slot)
{
    switch (slot->command) {
    case SMARTMEDIA_READ_ID:
        if (slot->address_cycles != 1)
            return 0xff;
        if (slot->offset == 0) {
            ++slot->offset;
            return 0x98; /* Toshiba. */
        }
        if (slot->offset == 1) {
            ++slot->offset;
            return 0xed; /* 8 MiB Toshiba NAND. */
        }
        break;
    case SMARTMEDIA_READ_STATUS:
        return 0xc0 | slot->failed;
    case SMARTMEDIA_READ_PAGE:
    case SMARTMEDIA_READ_SECOND_HALF:
    case SMARTMEDIA_READ_SPARE:
        if (slot->address_cycles == 3 && slot->offset < slot->image_size) {
            const uint32_t address = slot->offset++;
            const uint8_t result = slot->image[address];
            if (slot->command == SMARTMEDIA_READ_PAGE && !slot->ecc_disabled
                && slot->offset % SMARTMEDIA_PHYSICAL_PAGE == 0)
                read_page_ecc(slot, slot->image + slot->offset - SMARTMEDIA_PHYSICAL_PAGE);
            if (slot->command == SMARTMEDIA_READ_SPARE
                && slot->offset % SMARTMEDIA_PHYSICAL_PAGE == 0)
                slot->offset += 512;
            return result;
        }
        break;
    }
    return 0xff;
}
void poweron_cart(struct cart* cart)
{
    poweron_af_rtc(&cart->af_rtc);
    poweron_cart_rom(&cart->cart_rom);
    poweron_flashram(&cart->flashram);
    for (unsigned i = 0; i < 2; ++i) {
        struct smartmedia_slot* slot = &cart->smartmedia[i];
        FILE* file = slot->file;
        uint8_t* image = slot->image;
        uint32_t image_size = slot->image_size;
        memset(slot, 0, sizeof(*slot));
        slot->seed = i == 0 ? 0xfff0 : 0xc000;
        slot->file = file;
        slot->image = image;
        slot->image_size = image_size;
    }
}


/* Register layout and unlock protocol from LuigiBlood's ares SmartMedia
 * prototype (38781e7), based on hardware research with Zoinkity. */
static uint16_t smartmedia_response(uint16_t seed)
{
    uint32_t remainder = (uint32_t)seed << 15;
    uint32_t polynomial = 0x47d78000;
    for (uint32_t bit = 0x40000000; bit > 0x4001; bit >>= 1, polynomial >>= 1) {
        if (remainder & bit)
            remainder ^= polynomial;
    }
    uint16_t response = (uint16_t)(remainder << 1);
    uint16_t parity = 1;
    for (uint32_t bit = 0x8000; bit >= 2; bit >>= 1) {
        if (response & bit)
            parity ^= 1;
    }
    return response | parity;
}

int cart_has_smartmedia(void)
{
    const uint8_t* header = (const uint8_t*)&ROM_HEADER;
    return header[0x3b] == 'N' && header[0x3c] == 'M'
        && header[0x3d] == 'P' && header[0x3e] == 'J';
}

static struct smartmedia_slot* smartmedia_slot_at(struct cart* cart,
                                                  uint32_t address,
                                                  uint32_t* reg)
{
    const uint32_t offset = address - 0x0fe70100;
    if (offset >= 0x80)
        return NULL;
    *reg = (offset & 0x3f) >> 2;
    return &cart->smartmedia[offset >> 6];
}

void read_cart_smartmedia(void* opaque, uint32_t address, uint32_t* value)
{
    struct cart* cart = (struct cart*)opaque;
    uint32_t reg = 0;
    struct smartmedia_slot* slot = smartmedia_slot_at(cart, address, &reg);

    *value = address & 0xffff;
    *value |= *value << 16;
    if (slot == NULL)
        return;

    *value = 0;
    if (slot->challenge_phase == 2 && (reg == 8 || reg == 9))
        *value = (slot->seed >> ((reg - 8) * 8)) & 0xff;
    else if (slot->unlocked == 3) {
        if (reg == 0)
            *value = slot->image_size ? 0x43 : 0x47; /* Ready; card present is active low. */
        else if (reg == 1)
            *value = slot->image_size ? 4 : 0;
        else if (reg == 3 && slot->image_size)
            *value = smartmedia_data(slot);
        else if (reg == 4 || reg == 5)
            *value = slot->ecc_byte[5 - reg];
        else if (reg == 6 || reg == 7)
            *value = slot->ecc_bit[7 - reg];
        else if (reg == 2 || reg == 3)
            *value = 0xff;
    }

}

void write_cart_smartmedia(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct cart* cart = (struct cart*)opaque;
    uint32_t reg = 0;
    struct smartmedia_slot* slot = smartmedia_slot_at(cart, address, &reg);
    if (slot == NULL || !(mask & 0xff))
        return;

    const uint8_t data = (uint8_t)value;

    if (slot->unlocked == 3 && reg == 0) {
        slot->ecc_disabled = (data & 0x20) != 0;
        memset(slot->ecc_byte, 0, sizeof(slot->ecc_byte));
        memset(slot->ecc_bit, 0, sizeof(slot->ecc_bit));
    }
    else if (slot->unlocked == 3 && slot->image_size && reg == 1)
        smartmedia_command(slot, data);
    else if (slot->unlocked == 3 && slot->image_size && reg == 2)
        smartmedia_address(slot, data);
    else if (slot->unlocked == 3 && slot->image_size && reg == 3) {
        if (slot->command == SMARTMEDIA_PROGRAM && slot->address_cycles == 3
            && slot->program_count < SMARTMEDIA_PHYSICAL_PAGE)
            slot->program_data[slot->program_count++] = data;
    }
    else if (reg == 15) {
        if (data == 1 && slot->challenge_phase == 0)
            slot->challenge_phase = 1;
        else if (data == 0 && slot->challenge_phase == 1)
            slot->challenge_phase = 2;
        else
            slot->challenge_phase = 0;
    }
    else if ((reg == 8 || reg == 9) && slot->challenge_phase == 2) {
        const uint16_t response = smartmedia_response(slot->seed);
        if (data == ((response >> ((reg - 8) * 8)) & 0xff)) {
            slot->unlocked |= (uint8_t)(1u << (reg - 8));

        }
    }
}
void read_cart_dom2(void* opaque, uint32_t address, uint32_t* value)
{
    struct cart* cart = (struct cart*)opaque;

    if (cart->use_flashram == -1)
    {
        read_sram(&cart->sram, address, value);
    }
    else
    {
        if ((address & 0xffff) != 0)
        {
            DebugMessage(M64MSG_ERROR, "unknown read in read_cart_dom2()");
            return;
        }

        cart->use_flashram = 1;
        read_flashram(&cart->flashram, address, value);
    }
}

void write_cart_dom2(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct cart* cart = (struct cart*)opaque;

    if (cart->use_flashram == -1)
    {
        write_sram(&cart->sram, address, value, mask);
    }
    else
    {
        if ((address & 0xffff) != 0)
        {
            DebugMessage(M64MSG_ERROR, "unknown write in write_cart_dom2()");
            return;
        }

        cart->use_flashram = 1;
        write_flashram(&cart->flashram, address, value, mask);
    }
}

unsigned int cart_dom2_dma_read(void* opaque, const uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    struct cart* cart = (struct cart*)opaque;
    unsigned int cycles;

    if (cart->use_flashram != 1)
    {
        cycles = sram_dma_read(&cart->sram, dram, dram_addr, cart_addr, length);
        cart->use_flashram = -1;
    }
    else
    {
        cycles = flashram_dma_read(&cart->flashram, dram, dram_addr, cart_addr, length);
    }

    return cycles;
}

unsigned int cart_dom2_dma_write(void* opaque, uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    struct cart* cart = (struct cart*)opaque;
    unsigned int cycles;

    if (cart->use_flashram != 1)
    {
        cycles = sram_dma_write(&cart->sram, dram, dram_addr, cart_addr, length);
        cart->use_flashram = -1;
    }
    else
    {
        cycles = flashram_dma_write(&cart->flashram, dram, dram_addr, cart_addr, length);
    }

    return cycles;
}

unsigned int cart_dom3_dma_read(void* opaque, const uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    struct cart* cart = (struct cart*)opaque;
    return cart_rom_dma_read(&cart->cart_rom, dram, dram_addr, cart_addr, length);
}

unsigned int cart_dom3_dma_write(void* opaque, uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    struct cart* cart = (struct cart*)opaque;
    return cart_rom_dma_write(&cart->cart_rom, dram, dram_addr, cart_addr, length);
}
