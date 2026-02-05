
#include "lvgl.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h" // 👈 TaskHandle_t 在这里定�?
#include "cam.h"
#include "my_fs.h"
#include <dirent.h>
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_system.h"
#include <stdio.h>
#include <strings.h>
#include <string.h>

lv_obj_t *dp_reso;
lv_obj_t *lab_reso_indicator;
lv_obj_t *scr_preview;
lv_obj_t *preview_panel;
 lv_obj_t *lab_dram_info ; 
  lv_obj_t *lab_psram_info ; 



static lv_obj_t *preview_img;
static lv_obj_t *preview_label;
static bool s_in_preview = false;

#define MAX_SD_JPGS 200
#define SD_PATH_MAX 40
 static char s_sd_jpgs[MAX_SD_JPGS][SD_PATH_MAX];
static int s_sd_jpg_count = 0;
static int s_sd_jpg_index = 0;




 lv_obj_t *bar_dram;
 lv_obj_t *bar_psram;



static bool is_jpg_name(const char *name)
{
    if (!name) {
        return false;
    }
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name) {
        return false;
    }
    if (strcasecmp(dot, ".jpg") == 0) {
        return true;
    }
    if (strcasecmp(dot, ".jpeg") == 0) {
        return true;
    }
    return false;
}

static void preview_refresh_list(void)
{
    s_sd_jpg_count = 0;
    s_sd_jpg_index = 0;

    DIR *dir = opendir("/sdcard");
    if (!dir) {
        if (preview_label) {
            lv_label_set_text(preview_label, "SD open failed");
        }
        return;
    }

    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (!is_jpg_name(ent->d_name)) {
            continue;
        }
        if (s_sd_jpg_count >= MAX_SD_JPGS) {
            break;
        }
        snprintf(s_sd_jpgs[s_sd_jpg_count],
                 SD_PATH_MAX,
                 "/sdcard/%.30s",
                 ent->d_name);
        s_sd_jpg_count++;
    }
    closedir(dir);

    if (s_sd_jpg_count == 0 && preview_label) {
        lv_label_set_text(preview_label, "No photos");
    }
}

static void preview_show_current(void)
{
    if (!preview_img) {
        return;
    }
    if (s_sd_jpg_count == 0) {
        return;
    }

    if (s_sd_jpg_index < 0) {
        s_sd_jpg_index = 0;
    }
    if (s_sd_jpg_index >= s_sd_jpg_count) {
        s_sd_jpg_index = s_sd_jpg_count - 1;
    }

    load_sd_jpg_to_obj(s_sd_jpgs[s_sd_jpg_index], preview_img);

    if (preview_label) {
        const char *path = s_sd_jpgs[s_sd_jpg_index];
        const char *name = strrchr(path, '/');
        if (name) {
            name++;
        } else {
            name = path;
        }
        uint16_t w = 0;
        uint16_t h = 0;
        if (!get_sd_jpg_size(path, &w, &h)) {
            w = 0;
            h = 0;
        }
        lv_label_set_text_fmt(preview_label, "%d/%d %ux%u %s",
                              s_sd_jpg_index + 1,
                              s_sd_jpg_count,
                              (unsigned)w,
                              (unsigned)h,
                              name);
    }
}

static void preview_step(int delta)
{
    if (s_sd_jpg_count == 0) {
        return;
    }
    s_sd_jpg_index += delta;
    if (s_sd_jpg_index < 0) {
        s_sd_jpg_index = s_sd_jpg_count - 1;
    } else if (s_sd_jpg_index >= s_sd_jpg_count) {
        s_sd_jpg_index = 0;
    }
    preview_show_current();
}

static uint8_t ui_load_reso_idx(void)
{
    nvs_handle_t nvs = 0;
    uint8_t idx = 0;
    if (nvs_open("cam", NVS_READONLY, &nvs) == ESP_OK)
    {
        nvs_get_u8(nvs, "reso_idx", &idx);
        nvs_close(nvs);
    }
    if (idx > 3)
    {
        idx = 0;
    }
    return idx;
}

static void dropdown_reso_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED)
        return;

    uint16_t idx = lv_dropdown_get_selected(lv_event_get_target(e));
    nvs_handle_t nvs = 0;
    if (nvs_open("cam", NVS_READWRITE, &nvs) == ESP_OK)
    {
        nvs_set_u8(nvs, "reso_idx", (uint8_t)idx);
        nvs_commit(nvs);
        nvs_close(nvs);
    }

    esp_restart();
}

extern TaskHandle_t cam_save_task_handle;
static lv_obj_t *btn;
static lv_display_rotation_t rotation = LV_DISP_ROTATION_0;

extern void lcd_set_brightness_percent(int percent);
static void btn_cb(lv_event_t *e)
{
    lv_display_t *disp = lv_event_get_user_data(e);
    rotation++;
    if (rotation > LV_DISP_ROTATION_270)
    {
        rotation = LV_DISP_ROTATION_0;
    }
    lv_disp_set_rotation(disp, rotation);
}
static void set_angle(void *obj, int32_t v)
{
    lv_arc_set_value(obj, v);
}

lv_obj_t *cam_panel;
lv_obj_t *utils_panel;

#define SCREEN_W 320
#define UTILS_W 320

void my_event(lv_event_t *e)
{
    lv_obj_t *screen = lv_event_get_current_target(e);
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    switch (dir)
    {
    case LV_DIR_LEFT:
        ESP_LOGI("gesture", "left");
        if (!s_in_preview) {
            g_camera_streaming = false;
            if (preview_panel) {
                lv_obj_clear_flag(preview_panel, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(preview_panel);
            }
            preview_refresh_list();
            preview_show_current();
            s_in_preview = true;
        } else {
            if (preview_panel) {
                lv_obj_add_flag(preview_panel, LV_OBJ_FLAG_HIDDEN);
            }
            g_camera_streaming = true;
            s_in_preview = false;
        }

        break;
    case LV_DIR_RIGHT:
        ESP_LOGI("gesture", "right");
        if (!s_in_preview) {
            if (cam_save_task_handle)
            {
                xTaskNotifyGive(cam_save_task_handle);
            }
        }
        break;
    case LV_DIR_TOP:
        ESP_LOGI("gesture", "top");
        if (s_in_preview) {
            preview_step(1);
        } else {
            lv_obj_add_flag(utils_panel, LV_OBJ_FLAG_HIDDEN); // 开始是隐藏�?
        }
        break;
    case LV_DIR_BOTTOM:
        ESP_LOGI("gesture", "btm");
        if (s_in_preview) {
            preview_step(-1);
        } else {
            lv_obj_remove_flag(utils_panel, LV_OBJ_FLAG_HIDDEN); // 开始是隐藏�?
        }
        break;
    default:
        ESP_LOGI("gesture", "unknown");
        break;
    }
}



lv_obj_t *lab_lightness;

static void slider_lightness_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *slider = lv_event_get_target(e);

    if (code == LV_EVENT_VALUE_CHANGED)
    {
        int32_t value = lv_slider_get_value(slider); // 0~100

        ESP_LOGI("SLIDER", "亮度=%d", value);

        lv_label_set_text_fmt(lab_lightness, "BLK:%d", (int)value);

        // set_camera_brightness(value);
        lcd_set_brightness_percent(value);
    }
}

extern lv_obj_t *cam_img_obj;
lv_obj_t *lab_sd_indicator;

lv_obj_t *lab_file_indicator;
lv_obj_t* lab_bat_indicator ;

void example_lvgl_demo_ui(lv_display_t *disp)
{
    lv_obj_t *scr = lv_display_get_screen_active(disp);

    /* create a panel, parent is screen */
    cam_panel = lv_obj_create(scr);

    /* panel full screen */
    lv_obj_set_size(
        cam_panel,
        320,
        240);

    /* align top-left */
    lv_obj_align(cam_panel, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_set_style_bg_opa(cam_panel, LV_OPA_COVER, 0);

    lv_obj_clear_flag(cam_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(cam_panel, LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_add_event_cb(scr, my_event, LV_EVENT_GESTURE, NULL);

    // utils panel
    utils_panel = lv_obj_create(scr);
    lv_obj_align(utils_panel, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_size(utils_panel, 320, 200);
    lv_obj_add_flag(utils_panel, LV_OBJ_FLAG_HIDDEN); // hidden at start
    lv_obj_set_style_bg_color(utils_panel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(utils_panel, 128, 0); // semi-transparent

    // controls on utils panel
        


    lv_obj_t *lab_reso = lv_label_create(utils_panel);
    lv_obj_align(lab_reso, LV_ALIGN_TOP_LEFT, 11, 36);
    lv_label_set_text(lab_reso, "RESO");
    lv_obj_set_style_text_color(lab_reso, lv_color_hex(0xFFFFFF), 0);


    dp_reso = lv_dropdown_create(utils_panel);
    lv_obj_align(dp_reso, LV_ALIGN_TOP_LEFT, 76, 26);
    lv_obj_set_size(dp_reso, 169, 40);
    lv_dropdown_clear_options(dp_reso);
    lv_dropdown_add_option(dp_reso, "800x600", 0);
    lv_dropdown_add_option(dp_reso, "640x480", 1);
    lv_dropdown_add_option(dp_reso, "1920x1080", 2);
    lv_dropdown_add_option(dp_reso, "1600x1200", 3);
    lv_dropdown_set_selected(dp_reso, ui_load_reso_idx());

    lv_obj_add_event_cb(dp_reso,
                        dropdown_reso_event_cb,
                        LV_EVENT_VALUE_CHANGED,
                        NULL);

    lab_lightness = lv_label_create(utils_panel);
    lv_obj_align(lab_lightness, LV_ALIGN_TOP_LEFT, 11, 83);
    lv_label_set_text(lab_lightness, "BL");
    lv_obj_set_style_text_color(lab_lightness, lv_color_hex(0xFFFFFF), 0);


    lv_obj_t *slider_lightness = lv_slider_create(utils_panel);
    lv_obj_align(slider_lightness, LV_ALIGN_TOP_LEFT, 76, 87);
    lv_slider_set_range(slider_lightness, 10, 100);
    lv_obj_set_size(slider_lightness, 126, 12);

    lv_obj_add_event_cb(slider_lightness,
                        slider_lightness_event_cb,
                        LV_EVENT_ALL,
                        NULL);

    lab_sd_indicator = lv_label_create(scr);
    lv_obj_align(lab_sd_indicator, LV_ALIGN_TOP_LEFT, 234, 2);
    lv_label_set_text(lab_sd_indicator, LV_SYMBOL_SD_CARD);
    lv_obj_set_style_text_color(lab_sd_indicator, lv_color_hex(0xD50000), 0);
    lv_obj_move_foreground(lab_sd_indicator);
    lv_obj_clear_flag(lab_sd_indicator, LV_OBJ_FLAG_HIDDEN);


    lab_bat_indicator = lv_label_create(scr);
    lv_obj_align(lab_bat_indicator, LV_ALIGN_TOP_LEFT, 255, 2);
    lv_label_set_text_fmt(lab_bat_indicator, "%s 0",LV_SYMBOL_BATTERY_EMPTY);
    lv_obj_set_style_text_color(lab_bat_indicator, lv_color_hex(0xFFFFFF), 0);
    lv_obj_move_foreground(lab_bat_indicator);
    lv_obj_set_style_bg_color(lab_bat_indicator, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(lab_bat_indicator, 100, 0);

    lab_reso_indicator = lv_label_create(scr);
    lv_obj_align(lab_reso_indicator, LV_ALIGN_TOP_LEFT, 150, 2);

    lv_obj_move_foreground(lab_reso_indicator);
    lv_obj_clear_flag(lab_reso_indicator, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(lab_reso_indicator, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(lab_reso_indicator, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(lab_reso_indicator, 100, 0);

    uint8_t idx = ui_load_reso_idx();

    switch (idx)
    {
    case 0:
        lv_label_set_text(lab_reso_indicator, "800x600");
        break;
    case 1:
        lv_label_set_text(lab_reso_indicator, "640x480");
        break;
    case 2:
        lv_label_set_text(lab_reso_indicator, "1920x1080");
        break;
    case 3:
        lv_label_set_text(lab_reso_indicator, "1600x1200");
        break;
    default:
        lv_label_set_text(lab_reso_indicator, "reso");
        break;
    }

    lab_file_indicator = lv_label_create(scr);
    lv_obj_align(lab_file_indicator, LV_ALIGN_TOP_LEFT, 2, 2);
    lv_label_set_text(lab_file_indicator, "file");
    lv_obj_move_foreground(lab_file_indicator);
    lv_obj_clear_flag(lab_file_indicator, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(lab_file_indicator, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_color(lab_file_indicator, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(lab_file_indicator, 100, 0);

    scr_preview = lv_display_get_screen_active(disp);

    preview_panel = lv_obj_create(scr_preview);


    
    lv_obj_clear_flag(preview_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(preview_panel, LV_OBJ_FLAG_GESTURE_BUBBLE);



    lv_obj_set_size(
        preview_panel,
        320,
        240);

    lv_obj_align(preview_panel, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(preview_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(preview_panel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(preview_panel, LV_OPA_COVER, 0);

    preview_img = lv_image_create(preview_panel);
    lv_obj_set_size(preview_img, 320, 240);
    lv_obj_align(preview_img, LV_ALIGN_CENTER, 0, 0);

    preview_label = lv_label_create(preview_panel);
    lv_obj_align(preview_label, LV_ALIGN_TOP_LEFT, 1, 1);
    lv_obj_set_style_text_color(preview_label, lv_color_hex(0xFFFFFF), 0);

    lv_label_set_text(preview_label, "No photos");


    lv_obj_add_event_cb(preview_panel, my_event, LV_EVENT_GESTURE, NULL);



        // dram ��ǩ
    lv_obj_t *lab_dram = lv_label_create(utils_panel);
    lv_obj_align(lab_dram, LV_ALIGN_TOP_LEFT, 11, 126);
    lv_label_set_text(lab_dram, "DRAM");
    lv_obj_set_style_text_color(lab_dram, lv_color_hex(0xFFFFFF), 0);

    // dram ָʾ��
    bar_dram = lv_bar_create(utils_panel);
    lv_obj_align(bar_dram, LV_ALIGN_TOP_LEFT, 76, 130);
    lv_obj_set_size(bar_dram, 93, 12);
    lv_bar_set_range(bar_dram, 0, 100);
    lv_bar_set_value(bar_dram, 0, LV_ANIM_OFF);


    lab_dram_info = lv_label_create(utils_panel);
    lv_obj_align(lab_dram_info, LV_ALIGN_TOP_LEFT, 183, 126);
    lv_obj_set_style_text_color(lab_dram_info, lv_color_hex(0xFFFFFF), 0);



    lv_obj_t *lab_psram = lv_label_create(utils_panel);
    lv_obj_align(lab_psram, LV_ALIGN_TOP_LEFT, 11, 152);
    lv_label_set_text(lab_psram, "PSRAM");
    lv_obj_set_style_text_color(lab_psram, lv_color_hex(0xFFFFFF), 0);

    // psram ָʾ��
    bar_psram = lv_bar_create(utils_panel);
    lv_obj_align(bar_psram, LV_ALIGN_TOP_LEFT, 76, 156);
    lv_obj_set_size(bar_psram, 93, 12);
    lv_bar_set_range(bar_psram, 0, 100);
    lv_bar_set_value(bar_psram, 0, LV_ANIM_OFF);


    lab_psram_info = lv_label_create(utils_panel);
    lv_obj_align(lab_psram_info, LV_ALIGN_TOP_LEFT, 183, 152);
    lv_obj_set_style_text_color(lab_psram_info, lv_color_hex(0xFFFFFF), 0);
   













}


















