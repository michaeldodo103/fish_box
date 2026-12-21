#include "tank_assets.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "tank_assets";

#define TA_MAGIC "AQAS"
#define TA_VERSION 1
#define TA_PART_SUBTYPE 0x40
#define TA_HDR_SIZE 16
#define TA_ENT_SIZE 40
#define TA_MAP_SLOTS 8

typedef struct __attribute__((packed)) {
    char magic[4];
    uint16_t version;
    uint16_t count;
    uint32_t total_size;
    uint32_t reserved;
} ta_hdr_raw_t;

typedef struct __attribute__((packed)) {
    char name[TA_NAME_LEN];
    uint32_t offset;
    uint32_t len;
    uint16_t w;
    uint16_t h;
    uint8_t fmt;
    uint8_t reserved;
    uint32_t crc32;
} ta_ent_raw_t;

typedef struct {
    int idx;           /* 对应条目下标，-1 表示空 */
    const uint16_t *ptr;
    int w, h;
} ta_map_slot_t;

static const esp_partition_t *s_part;
static ta_info_t s_ent[TA_MAX_ENTRIES];
static int s_count;
static bool s_ready;
static ta_map_slot_t s_maps[TA_MAP_SLOTS];

esp_err_t ta_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }
    memset(s_ent, 0, sizeof(s_ent));
    memset(s_maps, 0, sizeof(s_maps));
    for (int i = 0; i < TA_MAP_SLOTS; i++) {
        s_maps[i].idx = -1;
    }

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)TA_PART_SUBTYPE, "assets");
    if (!part) {
        ESP_LOGW(TAG, "assets partition not found (flash build/assets.bin to 0x310000)");
        return ESP_ERR_NOT_FOUND;
    }

    ta_hdr_raw_t hdr;
    esp_err_t err = esp_partition_read(part, 0, &hdr, sizeof(hdr));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "read header failed: %s", esp_err_to_name(err));
        return err;
    }
    if (memcmp(hdr.magic, TA_MAGIC, 4) != 0) {
        ESP_LOGW(TAG, "assets partition has no AQAS pack (flash build/assets.bin to 0x310000)");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (hdr.version != TA_VERSION) {
        ESP_LOGE(TAG, "unsupported AQAS version %u", (unsigned)hdr.version);
        return ESP_ERR_INVALID_VERSION;
    }
    int n = hdr.count;
    if (n > TA_MAX_ENTRIES) {
        ESP_LOGE(TAG, "too many assets: %d > %d", n, TA_MAX_ENTRIES);
        return ESP_ERR_INVALID_SIZE;
    }
    if (n > 0) {
        /* 索引表在 flash 中是 packed 的 40B/条（name[22] 后紧跟 u32），逐条读入再拷贝字段 */
        for (int i = 0; i < n; i++) {
            ta_ent_raw_t raw;
            err = esp_partition_read(part, TA_HDR_SIZE + (size_t)i * TA_ENT_SIZE, &raw, sizeof(raw));
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "read entry %d failed: %s", i, esp_err_to_name(err));
                return err;
            }
            memset(&s_ent[i], 0, sizeof(s_ent[i]));
            memcpy(s_ent[i].name, raw.name, TA_NAME_LEN);
            s_ent[i].name[TA_NAME_LEN - 1] = '\0';
            s_ent[i].offset = raw.offset;
            s_ent[i].len = raw.len;
            s_ent[i].w = raw.w;
            s_ent[i].h = raw.h;
            s_ent[i].fmt = raw.fmt;
            s_ent[i].crc32 = raw.crc32;
        }
    }
    s_part = part;
    s_count = n;
    s_ready = true;
    ESP_LOGI(TAG, "assets ready: %d asset(s) in partition '%s' (%u KB)",
             s_count, part->label, (unsigned)(part->size / 1024));
    for (int i = 0; i < s_count; i++) {
        ESP_LOGI(TAG, "  [%d] %-12s %ux%u fmt=%u %u B", i, s_ent[i].name,
                 s_ent[i].w, s_ent[i].h, s_ent[i].fmt, (unsigned)s_ent[i].len);
    }
    return ESP_OK;
}

bool ta_is_ready(void)
{
    return s_ready;
}

int ta_count(void)
{
    return s_count;
}

int ta_find(const char *name, ta_info_t *out)
{
    if (!name || !s_ready) {
        return -1;
    }
    for (int i = 0; i < s_count; i++) {
        if (strncmp(s_ent[i].name, name, TA_NAME_LEN) == 0) {
            if (out) {
                *out = s_ent[i];
            }
            return i;
        }
    }
    return -1;
}

int ta_info_at(int idx, ta_info_t *out)
{
    if (!s_ready || idx < 0 || idx >= s_count) {
        return -1;
    }
    if (out) {
        *out = s_ent[idx];
    }
    return idx;
}

static bool load_from_flash(int idx, const ta_info_t *info)
{
    /* 映射失败时的回退：整图拷进 PSRAM 缓存（每个位图最多一份） */
    size_t len = info->len;
    uint16_t *buf = (uint16_t *)heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        ESP_LOGE(TAG, "asset '%s' fallback alloc failed (%u B)", info->name, (unsigned)len);
        return false;
    }
    esp_err_t err = esp_partition_read(s_part, info->offset, buf, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "asset '%s' read failed: %s", info->name, esp_err_to_name(err));
        heap_caps_free(buf);
        return false;
    }
    for (int i = 0; i < TA_MAP_SLOTS; i++) {
        if (s_maps[i].idx < 0) {
            s_maps[i].idx = idx;
            s_maps[i].ptr = buf;
            s_maps[i].w = info->w;
            s_maps[i].h = info->h;
            return true;
        }
    }
    heap_caps_free(buf);
    return false;
}

const uint16_t *ta_map(const char *name, int *w, int *h)
{
    ta_info_t info;
    int idx = ta_find(name, &info);
    if (idx < 0) {
        return NULL;
    }
    for (int i = 0; i < TA_MAP_SLOTS; i++) {
        if (s_maps[i].idx == idx && s_maps[i].ptr) {
            if (w) {
                *w = s_maps[i].w;
            }
            if (h) {
                *h = s_maps[i].h;
            }
            return s_maps[i].ptr;
        }
    }
    if (info.len < (uint32_t)info.w * (uint32_t)info.h * 2u) {
        ESP_LOGE(TAG, "asset '%s' truncated: len=%u %ux%u", info.name,
                 (unsigned)info.len, info.w, info.h);
        return NULL;
    }
    for (int i = 0; i < TA_MAP_SLOTS; i++) {
        if (s_maps[i].idx >= 0) {
            continue;
        }
        const void *ptr = NULL;
        esp_partition_mmap_handle_t handle = 0;
        esp_err_t err = esp_partition_mmap(s_part, info.offset, info.len,
                                           ESP_PARTITION_MMAP_DATA, &ptr, &handle);
        if (err == ESP_OK && ptr) {
            s_maps[i].idx = idx;
            s_maps[i].ptr = (const uint16_t *)ptr;
            s_maps[i].w = info.w;
            s_maps[i].h = info.h;
            ESP_LOGI(TAG, "asset '%s' mapped (%ux%u, %u B)", info.name, info.w, info.h,
                     (unsigned)info.len);
            if (w) {
                *w = info.w;
            }
            if (h) {
                *h = info.h;
            }
            return s_maps[i].ptr;
        }
        ESP_LOGW(TAG, "asset '%s' mmap failed: %s, fallback to PSRAM", info.name,
                 esp_err_to_name(err));
        break;
    }
    if (load_from_flash(idx, &info)) {
        for (int i = 0; i < TA_MAP_SLOTS; i++) {
            if (s_maps[i].idx == idx) {
                if (w) {
                    *w = s_maps[i].w;
                }
                if (h) {
                    *h = s_maps[i].h;
                }
                return s_maps[i].ptr;
            }
        }
    }
    return NULL;
}
