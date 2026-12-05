#include "face_store.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"

static const char *TAG = "face_store";

#define PARTITION_LABEL "facedb"
#define STORE_MAGIC     0x46535431u  // "FST1"

// Layout in flash: header, then face_db_serialize() output
typedef struct {
    uint32_t magic;
    uint32_t len;  // bytes of data after the header
    uint32_t crc;  // CRC-32 of that data
} store_header_t;

static const esp_partition_t *find_partition(void)
{
    const esp_partition_t *p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PARTITION_LABEL);
    if (!p) ESP_LOGE(TAG, "no \"%s\" partition: check partitions.csv is the active table", PARTITION_LABEL);
    return p;
}

esp_err_t face_store_load(face_db_t *db)
{
    const esp_partition_t *part = find_partition();
    if (!part) return ESP_ERR_NOT_FOUND;

    store_header_t h;
    esp_err_t err = esp_partition_read(part, 0, &h, sizeof(h));
    if (err != ESP_OK) return err;
    size_t need = face_db_serialized_size();
    if (h.magic != STORE_MAGIC || h.len != need || sizeof(h) + h.len > part->size) {
        return ESP_ERR_NOT_FOUND;  // erased, or saved by a different firmware version
    }

    uint8_t *buf = heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return ESP_ERR_NO_MEM;
    err = esp_partition_read(part, sizeof(h), buf, need);
    if (err == ESP_OK && esp_rom_crc32_le(0, buf, need) != h.crc) {
        ESP_LOGW(TAG, "saved faces are corrupted (CRC mismatch), starting empty");
        err = ESP_ERR_NOT_FOUND;
    }
    if (err == ESP_OK && !face_db_deserialize(db, buf, need)) err = ESP_ERR_NOT_FOUND;
    free(buf);
    return err;
}

esp_err_t face_store_save(const face_db_t *db)
{
    const esp_partition_t *part = find_partition();
    if (!part) return ESP_ERR_NOT_FOUND;

    size_t need = face_db_serialized_size();
    size_t total = sizeof(store_header_t) + need;
    size_t erase = (total + part->erase_size - 1) / part->erase_size * part->erase_size;
    if (erase > part->size) return ESP_ERR_INVALID_SIZE;

    uint8_t *buf = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return ESP_ERR_NO_MEM;
    store_header_t h = {.magic = STORE_MAGIC, .len = (uint32_t)need};
    if (face_db_serialize(db, buf + sizeof(h), need) != need) {
        free(buf);
        return ESP_FAIL;
    }
    h.crc = esp_rom_crc32_le(0, buf + sizeof(h), need);
    memcpy(buf, &h, sizeof(h));

    esp_err_t err = esp_partition_erase_range(part, 0, erase);
    if (err == ESP_OK) err = esp_partition_write(part, 0, buf, total);
    free(buf);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "saved %d enrolled face(s) to flash", face_db_count(db));
    } else {
        ESP_LOGE(TAG, "saving faces failed: %s", esp_err_to_name(err));
    }
    return err;
}
