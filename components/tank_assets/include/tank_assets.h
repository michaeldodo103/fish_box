#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * P1 素材组件：读取 4MB assets 分区（分区表 subtype 0x40，label "assets"）。
 * 分区内是 AQAS v1 资源包：16B 文件头 + N * 40B 索引表 + RGB565 小端位图负载。
 * 由 PC 端 tools/asset_pack.py 生成 build/assets.bin，idf.py flash 时一并烧到 0x310000。
 * 位图通过 esp_partition_mmap 零拷贝映射；映射失败时回退到 PSRAM 整图读入。
 */

#define TA_MAX_ENTRIES 32
#define TA_NAME_LEN 22

typedef struct {
    char name[TA_NAME_LEN];
    uint32_t offset; /* 相对 assets 分区起始的负载偏移 */
    uint32_t len;    /* 负载字节数 */
    uint16_t w;
    uint16_t h;
    uint8_t fmt;     /* 0 = RGB565LE 不透明 */
    uint32_t crc32;  /* 负载 CRC32 */
} ta_info_t;

esp_err_t ta_init(void);
bool ta_is_ready(void);
int ta_count(void);

/* 按名字/序号查索引条目；成功返回下标 >=0，失败 -1（out 可为 NULL） */
int ta_find(const char *name, ta_info_t *out);
int ta_info_at(int idx, ta_info_t *out);

/* 取位图数据指针（优先 flash mmap，失败回退 PSRAM 拷贝）；失败返回 NULL */
const uint16_t *ta_map(const char *name, int *w, int *h);

#ifdef __cplusplus
}
#endif
