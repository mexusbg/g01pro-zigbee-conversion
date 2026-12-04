#ifndef G01PRO_BRIDGE_ROLLBACK_H
#define G01PRO_BRIDGE_ROLLBACK_H

#include <string.h>
#include "ameba_soc.h"
#include "device_lock.h"
#include "mbedtls/sha256.h"
#include "g01pro-previous-image.h"

enum {
    G01PRO_ROLLBACK_HOLD_TICKS = 3500 / G01PRO_BUTTON_SAMPLE_MS,
    G01PRO_SECTOR_SIZE = 4096,
    G01PRO_CHECK_CHUNK = 512,
};

static int g01pro_verify_previous_body(u32 previous, u8 *buffer,
                                       const g01pro_previous_image_t *image)
{
    u8 digest[32];
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    for (u32 offset = G01PRO_SECTOR_SIZE; offset < image->size;) {
        u32 length = image->size - offset;
        if (length > G01PRO_CHECK_CHUNK) {
            length = G01PRO_CHECK_CHUNK;
        }
        if (ota_readstream_user(previous + offset, length, buffer) != 1) {
            mbedtls_sha256_free(&sha);
            return 0;
        }
        mbedtls_sha256_update(&sha, buffer, length);
        offset += length;
        vTaskDelay(1);
    }
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    return memcmp(digest, image->body_sha256, sizeof(digest)) == 0;
}

static int g01pro_restore_previous_sector(u32 previous, u8 *sector,
                                          const g01pro_previous_image_t *image)
{
    const u32 signature_size = 8;
    memcpy(sector, image->sector, G01PRO_SECTOR_SIZE);
    FLASH_EraseXIP(EraseSector, previous);
    if (FLASH_WriteStream(previous + signature_size, G01PRO_SECTOR_SIZE - signature_size,
                          sector + signature_size) != 1) {
        return 0;
    }
    if (ota_readstream_user(previous + signature_size, G01PRO_SECTOR_SIZE - signature_size,
                            sector + signature_size) != 1 ||
        memcmp(sector + signature_size, image->sector + signature_size,
               G01PRO_SECTOR_SIZE - signature_size) != 0) {
        return 0;
    }

    /* Publish the restored slot only after its application bytes are verified. */
    return FLASH_WriteStream(previous, signature_size, sector) == 1 &&
           ota_readstream_user(previous, signature_size, sector) == 1 &&
           memcmp(sector, image->sector, signature_size) == 0;
}

static int g01pro_restore_previous_bridge(void)
{
    const u32 slot1 = LS_IMG2_OTA1_ADDR - SPI_FLASH_BASE;
    const u32 slot2 = LS_IMG2_OTA2_ADDR - SPI_FLASH_BASE;
    const u32 index = ota_get_cur_index();
    const u32 current = index == OTA_INDEX_1 ? slot1 : slot2;
    const u32 previous = index == OTA_INDEX_1 ? slot2 : slot1;
    u32 inactive_marker = 0;
    u32 signature = ~inactive_marker;
    u8 *sector = pvPortMalloc(G01PRO_SECTOR_SIZE);
    if (!sector) {
        printf("\n[G01Pro] Bridge rollback skipped: out of memory\n");
        return 0;
    }

    device_mutex_lock(RT_DEV_LOCK_FLASH);
    const g01pro_previous_image_t *verified = NULL;
    for (size_t i = 0; i < sizeof(g01pro_previous_images) / sizeof(g01pro_previous_images[0]); i++) {
        if (g01pro_verify_previous_body(previous, sector, &g01pro_previous_images[i])) {
            verified = &g01pro_previous_images[i];
            break;
        }
    }
    int switched = verified && g01pro_restore_previous_sector(previous, sector, verified) &&
                   FLASH_WriteStream(current, sizeof(inactive_marker), (u8 *)&inactive_marker) == 1 &&
                   ota_readstream_user(current, sizeof(signature), (u8 *)&signature) == 1 &&
                   signature == inactive_marker;
    device_mutex_unlock(RT_DEV_LOCK_FLASH);
    vPortFree(sector);

    if (switched) {
        printf("\n[G01Pro] Previous bridge verified, release button to reboot\n");
    } else {
        printf("\n[G01Pro] Bridge rollback was not completed\n");
    }
    return switched;
}

#endif
