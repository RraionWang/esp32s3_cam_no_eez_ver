#pragma once

#include "stdbool.h"
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern bool g_take_photo;
extern bool g_camera_streaming;
void cam_init_and_start(lv_obj_t *ui_container);

void rgb565_to_rgb888(
    const uint16_t *src,
    uint8_t *dst,
    int pixel_count);

extern TaskHandle_t cam_save_task_handle;

bool cam_copy_latest_jpeg(uint8_t **io_buf,
                          size_t *io_buf_size,
                          size_t *out_len,
                          uint32_t *out_seq,
                          uint64_t *out_ts_us);



typedef enum {
    CAM_RES_640_480 = 0,
    CAM_RES_800_600,
    CAM_RES_1600_1200,
    CAM_RES_1920_1080,
} cam_resolution_t;
