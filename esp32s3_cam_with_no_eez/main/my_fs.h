#pragma once

#include "esp_err.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "lvgl.h"
#include <stdbool.h>


sdmmc_card_t*  init_sdcard();
void load_sd_jpg_to_obj(const char* path ,  lv_obj_t *obj) ;
bool get_sd_jpg_size(const char *path, uint16_t *out_w, uint16_t *out_h);
void fill_jpg_list(lv_obj_t *list)  ; 
void start_sd_detect_task(void) ; 
