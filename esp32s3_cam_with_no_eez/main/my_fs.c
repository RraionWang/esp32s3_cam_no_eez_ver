#include <string.h>
#include <stdlib.h>
#include <sys/unistd.h>
#include <sys/stat.h>
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "driver/spi_master.h"
#include "driver/sdspi_host.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_jpeg_common.h"

// #include "sd_test_io.h"
#if SOC_SDMMC_IO_POWER_EXTERNAL
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#endif

#define EXAMPLE_MAX_CHAR_SIZE 64

static const char *TAG = "example";

#define MOUNT_POINT "/sdcard"
#define EXAMPLE_IS_UHS1 (CONFIG_EXAMPLE_SDMMC_SPEED_UHS_I_SDR50 || CONFIG_EXAMPLE_SDMMC_SPEED_UHS_I_DDR50)
#define USE_SDSPI 0
#define SDSPI_CS 45
#define SDSPI_MOSI 48
#define SDSPI_CLK 47
#define SDSPI_MISO 21

#include "lvgl.h"
#include "my_fs.h"

static esp_err_t s_example_write_file(const char *path, char *data)
{
    ESP_LOGI(TAG, "Opening file %s", path);
    FILE *f = fopen(path, "w");
    if (f == NULL)
    {
        ESP_LOGE(TAG, "Failed to open file for writing");
        return ESP_FAIL;
    }
    fprintf(f, data);
    fclose(f);
    ESP_LOGI(TAG, "File written");

    return ESP_OK;
}

static esp_err_t s_example_read_file(const char *path)
{
    ESP_LOGI(TAG, "Reading file %s", path);
    FILE *f = fopen(path, "r");
    if (f == NULL)
    {
        ESP_LOGE(TAG, "Failed to open file for reading");
        return ESP_FAIL;
    }
    char line[EXAMPLE_MAX_CHAR_SIZE];
    fgets(line, sizeof(line), f);
    fclose(f);

    // strip newline
    char *pos = strchr(line, '\n');
    if (pos)
    {
        *pos = '\0';
    }
    ESP_LOGI(TAG, "Read from file: '%s'", line);

    return ESP_OK;
}

sdmmc_card_t *card;
static bool s_sdspi_bus_inited = false;
static bool s_sdcard_mounted = false;
static sdmmc_card_t *s_sdcard = NULL;

sdmmc_card_t *init_sdcard(void)
{
    esp_err_t ret;
    if (s_sdcard_mounted && s_sdcard)
    {
        return s_sdcard;
    }

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
#ifdef CONFIG_EXAMPLE_FORMAT_IF_MOUNT_FAILED
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif // EXAMPLE_FORMAT_IF_MOUNT_FAILED
        .max_files = 5,
        .allocation_unit_size = 16 * 1024};
    sdmmc_card_t *card;
    const char mount_point[] = MOUNT_POINT;
    ESP_LOGI(TAG, "Initializing SD card");
    ESP_LOGI(TAG, "Using SDMMC peripheral");
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();

    slot_config.width = 1;

    slot_config.clk = SDSPI_CLK;
    slot_config.cmd = SDSPI_MOSI;
    slot_config.d0 = SDSPI_MISO;

    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    ESP_LOGI(TAG, "Mounting filesystem");
    ret = esp_vfs_fat_sdmmc_mount(mount_point, &host, &slot_config, &mount_config, &card);

    if (ret != ESP_OK)
    {
        if (ret == ESP_FAIL)
        {
            ESP_LOGE(TAG, "Failed to mount filesystem. "
                          "If you want the card to be formatted, set the EXAMPLE_FORMAT_IF_MOUNT_FAILED menuconfig option.");
        }
        else
        {
            ESP_LOGE(TAG, "Failed to initialize the card (%s). "
                          "Make sure SD card lines have pull-up resistors in place.",
                     esp_err_to_name(ret));
#ifdef CONFIG_EXAMPLE_DEBUG_PIN_CONNECTIONS
            check_sd_card_pins(&config, pin_count);
#endif
        }
        return NULL;
    }
    ESP_LOGI(TAG, "Filesystem mounted");

    // Card has been initialized, print its properties
    sdmmc_card_print_info(stdout, card);
    s_sdcard_mounted = true;
    s_sdcard = card;

    return card;
}

extern lv_obj_t *lab_sd_indicator;

extern _lock_t lvgl_api_lock;

// sd卡检测任务

#define SD_DETECT_GPIO (2)
#define SD_POLL_INTERVAL_MS (300) // 每 300ms 检测一次

static void sd_card_detect_task(void *pvParameters)
{
    // 配置 GPIO2 为输入，带上拉（确保拔出时为高）
    gpio_config_t io_conf = {
        .intr_type = GPIO_INTR_DISABLE,
        .mode = GPIO_MODE_INPUT,
        .pin_bit_mask = (1ULL << SD_DETECT_GPIO),
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE};
    gpio_config(&io_conf);

    bool card_inserted = true;
    bool current_state;
    bool last_state = false;

    ESP_LOGI(TAG, "SD card detect task started. GPIO%d with pull-up.", SD_DETECT_GPIO);

    while (1)
    {

        current_state = (gpio_get_level(SD_DETECT_GPIO) == 1);
        if (current_state == last_state)
        {
            continue;
        }
        else
        {

            _lock_acquire(&lvgl_api_lock);

            if (current_state == true)
            {
                ESP_LOGI(TAG, "✅ SD card inserted!");

                lv_obj_set_style_text_color(
                    lab_sd_indicator,
                    lv_color_hex(0x00C853), // 好看的绿色
                    LV_PART_MAIN);

                    
            }
            else
            {
                ESP_LOGI(TAG, "❌ SD card removed!");
                lv_obj_set_style_text_color(
                    lab_sd_indicator,
                    lv_color_hex(0xD50000), // 好看的红色
                    LV_PART_MAIN);
            }
            last_state = current_state;

            _lock_release(&lvgl_api_lock);
        }

        vTaskDelay(pdMS_TO_TICKS(SD_POLL_INTERVAL_MS));
    }
}

void start_sd_detect_task(void)
{
    xTaskCreateWithCaps(sd_card_detect_task, "sd_detect", 1024 * 4, NULL, 2, NULL, MALLOC_CAP_SPIRAM);
}

void load_sd_jpg_to_obj(const char *path, lv_obj_t *obj)
{
    if (!path || !obj) {
        ESP_LOGW(TAG, "Invalid args for load_sd_jpg_to_obj");
        return;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "Open %s failed", path);
        return;
    }

    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (file_size <= 0) {
        fclose(f);
        ESP_LOGW(TAG, "Empty file %s", path);
        return;
    }

    uint8_t *jpeg_buf = heap_caps_malloc((size_t)file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg_buf) {
        fclose(f);
        ESP_LOGW(TAG, "JPEG malloc failed");
        return;
    }

    size_t read_len = fread(jpeg_buf, 1, (size_t)file_size, f);
    fclose(f);

    if (read_len != (size_t)file_size) {
        free(jpeg_buf);
        ESP_LOGW(TAG, "Read %s failed", path);
        return;
    }

    int32_t max_w = lv_obj_get_width(obj);
    int32_t max_h = lv_obj_get_height(obj);
    if (max_w <= 0) {
        max_w = 320;
    }
    if (max_h <= 0) {
        max_h = 240;
    }

    static lv_image_dsc_t s_sd_img_dsc;
    static uint8_t *s_sd_img_buf = NULL;
    static size_t s_sd_img_buf_size = 0;

    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;

    jpeg_dec_handle_t dec = NULL;
    jpeg_dec_io_t io = {
        .inbuf = jpeg_buf,
        .inbuf_len = (int)read_len,
        .outbuf = NULL,
        .out_size = 0,
    };
    jpeg_dec_header_info_t info = {0};

    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK ||
        jpeg_dec_parse_header(dec, &io, &info) != JPEG_ERR_OK ||
        info.width == 0 || info.height == 0) {
        if (dec) {
            jpeg_dec_close(dec);
        }
        free(jpeg_buf);
        ESP_LOGW(TAG, "JPEG header parse failed for %s", path);
        return;
    }

    // choose scale to fit within preview size (scale factors 1/2/4/8)
    uint16_t scale_w = info.width;
    uint16_t scale_h = info.height;
    uint16_t scale_factor = 1;
    while ((scale_w > (uint16_t)max_w || scale_h > (uint16_t)max_h) && scale_factor < 8) {
        scale_factor *= 2;
        scale_w = (uint16_t)(info.width / scale_factor);
        scale_h = (uint16_t)(info.height / scale_factor);
    }

    // esp_jpeg_dec requires scale width/height >= min 1/8 size and multiples of 8
    uint16_t min_w = (uint16_t)((info.width + 7U) / 8U);
    uint16_t min_h = (uint16_t)((info.height + 7U) / 8U);

    scale_w = (uint16_t)((scale_w / 8U) * 8U);
    scale_h = (uint16_t)((scale_h / 8U) * 8U);

    if (scale_w < min_w) {
        scale_w = (uint16_t)(((min_w + 7U) / 8U) * 8U);
    }
    if (scale_h < min_h) {
        scale_h = (uint16_t)(((min_h + 7U) / 8U) * 8U);
    }

    if (scale_w == 0 || scale_h == 0) {
        scale_w = 8;
        scale_h = 8;
    }

    jpeg_dec_close(dec);
    dec = NULL;

    cfg.scale.width = scale_w;
    cfg.scale.height = scale_h;

    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK ||
        jpeg_dec_parse_header(dec, &io, &info) != JPEG_ERR_OK) {
        if (dec) {
            jpeg_dec_close(dec);
        }
        free(jpeg_buf);
        ESP_LOGW(TAG, "JPEG reopen failed for %s", path);
        return;
    }

    int outbuf_len = 0;
    if (jpeg_dec_get_outbuf_len(dec, &outbuf_len) != JPEG_ERR_OK || outbuf_len <= 0) {
        jpeg_dec_close(dec);
        free(jpeg_buf);
        ESP_LOGW(TAG, "JPEG outbuf size failed for %s", path);
        return;
    }

    if (s_sd_img_buf_size < (size_t)outbuf_len) {
        if (s_sd_img_buf) {
            jpeg_free_align(s_sd_img_buf);
            s_sd_img_buf = NULL;
            s_sd_img_buf_size = 0;
        }
        s_sd_img_buf = jpeg_calloc_align((size_t)outbuf_len, 16);
        if (!s_sd_img_buf) {
            jpeg_dec_close(dec);
            free(jpeg_buf);
            ESP_LOGW(TAG, "RGB buffer alloc failed");
            return;
        }
        s_sd_img_buf_size = (size_t)outbuf_len;
    }

    io.outbuf = s_sd_img_buf;

    if (jpeg_dec_process(dec, &io) == JPEG_ERR_OK) {
        s_sd_img_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_sd_img_dsc.header.w = scale_w;
        s_sd_img_dsc.header.h = scale_h;
        s_sd_img_dsc.data_size = (uint32_t)outbuf_len;
        s_sd_img_dsc.data = s_sd_img_buf;

        lv_image_set_src(obj, &s_sd_img_dsc);
        lv_obj_invalidate(obj);
    } else {
        ESP_LOGW(TAG, "JPEG decode failed for %s", path);
    }

    jpeg_dec_close(dec);
    free(jpeg_buf);
}

bool get_sd_jpg_size(const char *path, uint16_t *out_w, uint16_t *out_h)
{
    if (!path || !out_w || !out_h) {
        return false;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "Open %s failed", path);
        return false;
    }

    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (file_size <= 0) {
        fclose(f);
        ESP_LOGW(TAG, "Empty file %s", path);
        return false;
    }

    uint8_t *jpeg_buf = heap_caps_malloc((size_t)file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!jpeg_buf) {
        fclose(f);
        ESP_LOGW(TAG, "JPEG malloc failed");
        return false;
    }

    size_t read_len = fread(jpeg_buf, 1, (size_t)file_size, f);
    fclose(f);

    if (read_len != (size_t)file_size) {
        free(jpeg_buf);
        ESP_LOGW(TAG, "Read %s failed", path);
        return false;
    }

    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;

    jpeg_dec_handle_t dec = NULL;
    jpeg_dec_io_t io = {
        .inbuf = jpeg_buf,
        .inbuf_len = (int)read_len,
        .outbuf = NULL,
        .out_size = 0,
    };
    jpeg_dec_header_info_t info = {0};

    bool ok = false;
    if (jpeg_dec_open(&cfg, &dec) == JPEG_ERR_OK &&
        jpeg_dec_parse_header(dec, &io, &info) == JPEG_ERR_OK &&
        info.width > 0 && info.height > 0) {
        *out_w = info.width;
        *out_h = info.height;
        ok = true;
    }

    if (dec) {
        jpeg_dec_close(dec);
    }
    free(jpeg_buf);
    return ok;
}
