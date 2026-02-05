#include "cam.h"
#include <esp_log.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <nvs.h>
#include <sys/param.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <inttypes.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_camera.h"
#include "esp_timer.h"

#include "esp_jpeg_dec.h"
#include "esp_heap_caps.h"

#include "camera_pinout.h"

static const char *TAG = "CAM_CTRL";

/* ================== Camera Config ================== */
static camera_config_t camera_config = {
    .pin_pwdn = CAM_PIN_PWDN,
    .pin_reset = CAM_PIN_RESET,
    .pin_xclk = CAM_PIN_XCLK,
    .pin_sccb_sda = CAM_PIN_SIOD,
    .pin_sccb_scl = CAM_PIN_SIOC,

    .pin_d7 = CAM_PIN_D7,
    .pin_d6 = CAM_PIN_D6,
    .pin_d5 = CAM_PIN_D5,
    .pin_d4 = CAM_PIN_D4,
    .pin_d3 = CAM_PIN_D3,
    .pin_d2 = CAM_PIN_D2,
    .pin_d1 = CAM_PIN_D1,
    .pin_d0 = CAM_PIN_D0,

    .pin_vsync = CAM_PIN_VSYNC,
    .pin_href = CAM_PIN_HREF,
    .pin_pclk = CAM_PIN_PCLK,

    .xclk_freq_hz = 20000000,
    .ledc_timer = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,

    .pixel_format = PIXFORMAT_JPEG,
    .frame_size = FRAMESIZE_SVGA,

    .jpeg_quality = 5,
    .fb_count = 2,
    .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = CAMERA_GRAB_LATEST,
};

/* ================== Globals ================== */
bool g_camera_streaming = false;

static lv_image_dsc_t cam_dsc;
static uint8_t *cam_buf = NULL;
lv_obj_t *cam_img_obj = NULL;

typedef struct
{
    uint8_t *jpeg_buf;
    size_t jpeg_buf_size;
    size_t jpeg_len;
    uint64_t jpeg_ts_us;
    uint32_t jpeg_seq;
    SemaphoreHandle_t lock;
} cam_frame_store_t;

static cam_frame_store_t s_frame_store;

static framesize_t cam_framesize_from_idx(uint8_t idx)
{
    switch (idx)
    {
    case 1:
        return FRAMESIZE_VGA; // 640x480
    case 2:
        return FRAMESIZE_FHD; // 1920x1080
    case 3:
        return FRAMESIZE_UXGA; // 1600x1200
    case 0:
    default:
        return FRAMESIZE_SVGA; // 800x600
    }
}

static uint8_t cam_load_reso_idx(void)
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

// 替代固定大小的缓冲区，根据实际帧大小动态调�?
static bool cam_frame_store_update(const camera_fb_t *fb)
{
    if (!fb || !s_frame_store.lock || fb->len < 4)
    {
        return false;
    }

    // JPEG 头尾校验
    if (fb->buf[0] != 0xFF || fb->buf[1] != 0xD8 ||
        fb->buf[fb->len - 2] != 0xFF || fb->buf[fb->len - 1] != 0xD9)
    {
        ESP_LOGW(TAG, "Invalid JPEG frame");
        return false;
    }

    if (xSemaphoreTake(s_frame_store.lock, pdMS_TO_TICKS(50)) != pdTRUE)
    {
        return false;
    }

    // 动态调整缓冲区大小
    if (s_frame_store.jpeg_buf_size < fb->len)
    {
        uint8_t *new_buf = heap_caps_realloc(
            s_frame_store.jpeg_buf,
            fb->len + 1024, // 预留 1KB 余量
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!new_buf)
        {
            ESP_LOGE(TAG, "JPEG buffer realloc failed");
            xSemaphoreGive(s_frame_store.lock);
            return false;
        }
        s_frame_store.jpeg_buf = new_buf;
        s_frame_store.jpeg_buf_size = fb->len + 1024;
    }

    memcpy(s_frame_store.jpeg_buf, fb->buf, fb->len);
    s_frame_store.jpeg_len = fb->len;
    s_frame_store.jpeg_ts_us = esp_timer_get_time();
    s_frame_store.jpeg_seq++;

    xSemaphoreGive(s_frame_store.lock);
    return true;
}

bool cam_copy_latest_jpeg(uint8_t **io_buf,
                          size_t *io_buf_size,
                          size_t *out_len,
                          uint32_t *out_seq,
                          uint64_t *out_ts_us)
{
    if (!io_buf || !io_buf_size || !out_len || !s_frame_store.lock)
    {
        return false;
    }

    if (xSemaphoreTake(s_frame_store.lock, pdMS_TO_TICKS(50)) != pdTRUE)
    {
        return false;
    }

    if (!s_frame_store.jpeg_buf || s_frame_store.jpeg_len == 0)
    {
        xSemaphoreGive(s_frame_store.lock);
        return false;
    }

    if (*io_buf_size < s_frame_store.jpeg_len)
    {
        uint8_t *new_buf = realloc(*io_buf, s_frame_store.jpeg_len);
        if (!new_buf)
        {
            xSemaphoreGive(s_frame_store.lock);
            return false;
        }
        *io_buf = new_buf;
        *io_buf_size = s_frame_store.jpeg_len;
    }

    memcpy(*io_buf, s_frame_store.jpeg_buf, s_frame_store.jpeg_len);
    *out_len = s_frame_store.jpeg_len;
    if (out_seq)
    {
        *out_seq = s_frame_store.jpeg_seq;
    }
    if (out_ts_us)
    {
        *out_ts_us = s_frame_store.jpeg_ts_us;
    }

    xSemaphoreGive(s_frame_store.lock);
    return true;
}

/* ================== LVGL Preview Task ================== */
extern _lock_t lvgl_api_lock;

static uint8_t *cam_buf_a = NULL;
static uint8_t *cam_buf_b = NULL;
static uint8_t *cam_write = NULL;
static uint8_t *cam_show = NULL;

void cam_render_task(void *pvParam)
{
    lv_obj_t *parent = (lv_obj_t *)pvParam;

    _lock_acquire(&lvgl_api_lock);
    cam_img_obj = lv_image_create(parent);
    lv_obj_center(cam_img_obj);
    _lock_release(&lvgl_api_lock);

    size_t frame_bytes = 240 * 320 * 2;

    cam_buf_a = heap_caps_malloc(frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    cam_buf_b = heap_caps_malloc(frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!cam_buf_a || !cam_buf_b)
    {
        ESP_LOGE(TAG, "cam buffers alloc failed");
        vTaskDelete(NULL);
    }

    cam_write = cam_buf_a;
    cam_show = cam_buf_b;

    cam_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    cam_dsc.header.w = 320;
    cam_dsc.header.h = 240;
    cam_dsc.data_size = frame_bytes;
    cam_dsc.data = cam_show;

    uint8_t *jpeg_src = NULL;
    size_t jpeg_src_size = 0;
    uint32_t last_seq = 0;

    while (1)
    {
          

        if (!g_camera_streaming)
        {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        size_t jpeg_len = 0;
        uint32_t jpeg_seq = 0;
        if (!cam_copy_latest_jpeg(&jpeg_src, &jpeg_src_size, &jpeg_len, &jpeg_seq, NULL))
        {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        if (jpeg_seq == last_seq)
        {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        last_seq = jpeg_seq;

        jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
        cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE; // 先保持你原来�?
        cfg.scale.width = 320;
        cfg.scale.height = 240;

        jpeg_dec_handle_t dec;
        jpeg_dec_io_t io = {.inbuf = jpeg_src, .inbuf_len = jpeg_len};
        jpeg_dec_header_info_t info;

        if (jpeg_dec_open(&cfg, &dec) == JPEG_ERR_OK &&
            jpeg_dec_parse_header(dec, &io, &info) == JPEG_ERR_OK)
        {

            io.outbuf = cam_write; // �?直接解码到写缓冲

            if (jpeg_dec_process(dec, &io) == JPEG_ERR_OK)
            {

                // �?只在锁里做“指针交�?+ 刷新�?
                _lock_acquire(&lvgl_api_lock);

                uint8_t *tmp = cam_show;
                cam_show = cam_write;
                cam_write = tmp;

                cam_dsc.data = cam_show;
                lv_image_set_src(cam_img_obj, &cam_dsc);
                lv_obj_invalidate(cam_img_obj);

                _lock_release(&lvgl_api_lock);
            }

            jpeg_dec_close(dec);
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

static void cam_capture_task(void *pvParam)
{
    (void)pvParam;

    while (1)
    {
        if (!g_camera_streaming)
        {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb)
        {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }

        cam_frame_store_update(fb);
        esp_camera_fb_return(fb);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

TaskHandle_t cam_save_task_handle = NULL;

extern lv_obj_t *lab_file_indicator;
static void cam_save_task(void *pvParam)
{
    (void)pvParam;

    uint8_t *jpeg_buf = NULL;
    size_t jpeg_buf_size = 0;
    uint32_t last_seq = 0;
    uint32_t photo_idx = 0;

    while (1)
    {
        /* ===== 等待拍照信号（无限阻塞，不占 CPU�?===== */
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /* 如果当前没在推流，直接忽略这次触�?*/
        if (!g_camera_streaming)
        {
            ESP_LOGW(TAG, "Camera not streaming, skip capture");
            continue;
        }

        /* ===== 等待一帧“新 JPEG�?===== */
        size_t jpeg_len = 0;
        uint32_t jpeg_seq = 0;

        bool got = false;
        for (int retry = 0; retry < 10; retry++)
        {
            if (cam_copy_latest_jpeg(&jpeg_buf, &jpeg_buf_size,
                                     &jpeg_len, &jpeg_seq, NULL))
            {
                if (jpeg_seq != last_seq)
                {
                    got = true;
                    break;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(30));
        }

        if (!got)
        {
            ESP_LOGW(TAG, "No new JPEG frame");
            continue;
        }

        last_seq = jpeg_seq;

        if (lab_file_indicator)
        {
            _lock_acquire(&lvgl_api_lock);
            lv_label_set_text_fmt(lab_file_indicator, "start shot");
            _lock_release(&lvgl_api_lock);
        }

        /* ===== 生成文件�?===== */
        char path[64];
        bool found = false;
        for (uint32_t i = 0; i <= 9999; i++)
        {
            snprintf(path, sizeof(path), "/sdcard/%04u.jpg", (unsigned)i);
            struct stat st;
            if (stat(path, &st) != 0)
            {
                photo_idx = i;
                found = true;
                break;
            }
        }
        if (!found)
        {
            ESP_LOGW(TAG, "No available filename slot (0000-9999)");
            continue;
        }

        /* ===== д SD �� ===== */ 
        
        FILE *f = fopen(path, "wb");
         if (!f)
        {
             ESP_LOGW(TAG, "Open %s failed", path);
             continue;
            
        }
         size_t written = fwrite(jpeg_buf, 1, jpeg_len, f);
        fclose(f);

        if (written != jpeg_len)
        {
            ESP_LOGW(TAG, "Write %s failed (%u/%u)",
                     path, (unsigned)written, (unsigned)jpeg_len);
        }
        else
        {
            ESP_LOGI(TAG, "?? Saved %s (%u bytes)",
                     path, (unsigned)jpeg_len);
            if (lab_file_indicator)
            {
                _lock_acquire(&lvgl_api_lock);
                lv_label_set_text_fmt(lab_file_indicator, "%s", path);
                _lock_release(&lvgl_api_lock);
            }
        }
    }
}

// 创建设置分辨率函�?

/* ================== Entry ================== */
void cam_init_and_start(lv_obj_t *ui_container)
{
    uint8_t reso_idx = cam_load_reso_idx();
    camera_config.frame_size = cam_framesize_from_idx(reso_idx);

    esp_err_t err = esp_camera_init(&camera_config);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Camera init failed: 0x%x", err);
        return;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s)
    {
        ESP_LOGI(TAG, "Camera ID PID=0x%02x VER=0x%02x",
                 s->id.PID, s->id.VER);
        s->set_vflip(s, 1);
    }

    if (!s_frame_store.lock)
    {
        s_frame_store.lock = xSemaphoreCreateMutex();
    }

    g_camera_streaming = true;
    xTaskCreatePinnedToCoreWithCaps(
        cam_capture_task,
        "cam_capture",
        8 * 1024,
        NULL,
        6,
        NULL,
        0,
        MALLOC_CAP_SPIRAM);

    xTaskCreatePinnedToCoreWithCaps(
        cam_render_task,
        "cam_task",
        8 * 1024,
        ui_container,
        4,
        NULL,
        1,
        MALLOC_CAP_SPIRAM

    );

    xTaskCreatePinnedToCore(
        cam_save_task,
        "cam_save",
        6 * 1024,
        NULL,
        7, // 优先级低，不抢系�?
        &cam_save_task_handle,
        1);
}
