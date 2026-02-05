

#include <stdio.h>
#include <unistd.h>
#include <sys/lock.h>
#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lvgl.h"
#include "esp_lcd_panel_st7789.h"
#include "driver/i2c.h"
#include "cam.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "driver/ledc.h"
#include "my_fs.h"
#include "nvs_flash.h"
#include "driver/adc.h"
#include "esp_adc_cal.h"
#include "freertos/timers.h"

static const char *TAG = "MAIN";
_lock_t lvgl_api_lock;
extern lv_obj_t *lab_bat_indicator;

#define DEFAULT_VREF 1100 // mV
#define ADC_UNIT ADC_UNIT_1
#define ADC_CHANNEL ADC1_CHANNEL_0 // ADC1 通道 0
#define ADC_WIDTH ADC_WIDTH_BIT_12
#define ADC_ATTEN ADC_ATTEN_DB_11 // 0~3.3V
static esp_adc_cal_characteristics_t *adc_chars;

static void adc_read_task(void *args)
{
    uint32_t voltage_mv = 0;
    int raw = 0;

    while (1)
    {

        /* 读取 ADC 原始值 */
        raw = adc1_get_raw(ADC_CHANNEL);

        /* 转换为电压（mV） */
        voltage_mv = esp_adc_cal_raw_to_voltage(raw, adc_chars);

        /* 打印 */
        ESP_LOGI(TAG, "ADC1_CH0 raw=%4d  voltage=%.3f V",
                 raw, voltage_mv * 3 / 1000.0f);

        int percent = (int)((voltage_mv * 3 - 3300.0) / (4200.0 - 3300.0));

        int v_int = voltage_mv * 3 / 1000;        // 3V
        int v_dec = (voltage_mv * 3 % 1000) / 10; // 98 → 0.98

        _lock_acquire(&lvgl_api_lock);

        if (percent >= 0 && percent < 25)
        {

            lv_label_set_text_fmt(lab_bat_indicator,
                                  "%s %d.%02dV",
                                  LV_SYMBOL_BATTERY_1,
                                  v_int,
                                  v_dec);
        }
        else if (percent >= 25 && percent < 50)
        {

            lv_label_set_text_fmt(lab_bat_indicator,
                                  "%s %d.%02dV",
                                  LV_SYMBOL_BATTERY_2,
                                  v_int,
                                  v_dec);
        }
        else
        {

            lv_label_set_text_fmt(lab_bat_indicator,
                                  "%s %d.%02dV",
                                  LV_SYMBOL_BATTERY_3,
                                  v_int,
                                  v_dec);
        }

        _lock_release(&lvgl_api_lock);

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void bat_adc_init()
{
    /* 1️⃣ ADC 基本配置 */
    adc1_config_width(ADC_WIDTH);
    adc1_config_channel_atten(ADC_CHANNEL, ADC_ATTEN);

    /* 2️⃣ ADC 校准参数 */
    adc_chars = calloc(1, sizeof(esp_adc_cal_characteristics_t));
    if (!adc_chars)
    {
        ESP_LOGE(TAG, "adc_chars malloc failed");
        return;
    }

    esp_adc_cal_characterize(
        ADC_UNIT,
        ADC_ATTEN,
        ADC_WIDTH,
        DEFAULT_VREF,
        adc_chars);
}

extern lv_obj_t *lab_dram_info;
extern lv_obj_t *lab_psram_info;

// Using SPI2 in the example
#define LCD_HOST SPI2_HOST

#define EXAMPLE_LCD_PIXEL_CLOCK_HZ (40 * 1000 * 1000)
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL 1
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL

#define EXAMPLE_LCD_GPIO_SCLK (11)
#define EXAMPLE_LCD_GPIO_MOSI (44)
#define EXAMPLE_LCD_GPIO_RST (-1)
#define EXAMPLE_LCD_GPIO_DC (42)
#define EXAMPLE_LCD_GPIO_CS (10)
#define EXAMPLE_PIN_NUM_BK_LIGHT (41)

#define LCD_BL_GPIO 41 // 你的背光 GPIO
#define LCD_BL_LEDC_MODE LEDC_LOW_SPEED_MODE
#define LCD_BL_TIMER LEDC_TIMER_0
#define LCD_BL_CHANNEL LEDC_CHANNEL_0
#define LCD_BL_FREQ_HZ 5000               // 5kHz
#define LCD_BL_DUTY_RES LEDC_TIMER_13_BIT // 0~8191

#define CTP_PIN_SCL (12)
#define CTP_PIN_SDA (13)
#define CTP_PIN_INT (14)
#define CTP_PIN_RST (-1)

lv_display_t *lvgl_disp = NULL;

extern lv_obj_t *bar_dram;
extern lv_obj_t *bar_psram;

#define EXAMPLE_LCD_H_RES 320
#define EXAMPLE_LCD_V_RES 240

// Bit number used to represent command and parameter
#define EXAMPLE_LCD_CMD_BITS 8
#define EXAMPLE_LCD_PARAM_BITS 8

#define EXAMPLE_LVGL_DRAW_BUF_LINES 120 // number of display lines in each draw buffer
#define EXAMPLE_LVGL_TICK_PERIOD_MS 5
#define EXAMPLE_LVGL_TASK_MAX_DELAY_MS 500
#define EXAMPLE_LVGL_TASK_MIN_DELAY_MS 1000 / CONFIG_FREERTOS_HZ
#define EXAMPLE_LVGL_TASK_STACK_SIZE (8 * 1024)
#define EXAMPLE_LVGL_TASK_PRIORITY 2

void lcd_backlight_pwm_init(void)
{
    // 1️⃣ 定时�?
    ledc_timer_config_t timer_cfg = {
        .speed_mode = LCD_BL_LEDC_MODE,
        .timer_num = LCD_BL_TIMER,
        .duty_resolution = LCD_BL_DUTY_RES,
        .freq_hz = LCD_BL_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer_cfg);

    // 2️⃣ 通道
    ledc_channel_config_t ch_cfg = {
        .gpio_num = LCD_BL_GPIO,
        .speed_mode = LCD_BL_LEDC_MODE,
        .channel = LCD_BL_CHANNEL,
        .timer_sel = LCD_BL_TIMER,
        .duty = (1 << 13) - 1, // 初始灭屏
        .hpoint = 0,
    };
    ledc_channel_config(&ch_cfg);
}

void lcd_set_brightness_percent(int percent)
{
    if (percent < 0)
        percent = 0;
    if (percent > 100)
        percent = 100;

    // 13bit 分辨率：0 ~ 8191
    uint32_t max_duty = (1 << 13) - 1;
    uint32_t duty = (percent * max_duty) / 100;

    ledc_set_duty(LCD_BL_LEDC_MODE, LCD_BL_CHANNEL, duty);
    ledc_update_duty(LCD_BL_LEDC_MODE, LCD_BL_CHANNEL);
}

// LVGL library is not thread-safe, this example will call LVGL APIs from different tasks, so use a mutex to protect it

extern void example_lvgl_demo_ui(lv_disp_t *disp);

static bool example_notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    lv_display_t *disp = (lv_display_t *)user_ctx;
    lv_display_flush_ready(disp);
    return false;
}

/* Rotate display and touch, when rotated screen in LVGL. Called when driver parameters are updated. */
static void example_lvgl_port_update_callback(lv_display_t *disp)
{

    // ESP_LOGI("test","调用");
    ;
}

static void example_lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    example_lvgl_port_update_callback(disp);
    esp_lcd_panel_handle_t panel_handle = lv_display_get_user_data(disp);
    int offsetx1 = area->x1;
    int offsetx2 = area->x2;
    int offsety1 = area->y1;
    int offsety2 = area->y2;
    // because SPI LCD is big-endian, we need to swap the RGB bytes order
    lv_draw_sw_rgb565_swap(px_map, (offsetx2 + 1 - offsetx1) * (offsety2 + 1 - offsety1));
    // copy a buffer's content to a specific area of the display
    esp_lcd_panel_draw_bitmap(panel_handle, offsetx1, offsety1, offsetx2 + 1, offsety2 + 1, px_map);
}

static void example_increase_lvgl_tick(void *arg)
{
    /* Tell LVGL how many milliseconds has elapsed */
    lv_tick_inc(EXAMPLE_LVGL_TICK_PERIOD_MS);
}

static void example_lvgl_port_task(void *arg)
{
    ESP_LOGI(TAG, "Starting LVGL task");
    uint32_t time_till_next_ms = 0;
    TickType_t last_mem_tick = 0;

    size_t total_int = 0;
    size_t free_int = 0;
    size_t total_spi = 0;
    size_t free_spi = 0;

    while (1)
    {
        TickType_t now = xTaskGetTickCount();
        bool do_mem = (now - last_mem_tick) >= pdMS_TO_TICKS(500);
        int used_int = 0;
        int used_spi = 0;

        if (do_mem)
        {
            last_mem_tick = now;
            total_int = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
            free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            total_spi = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
            free_spi = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

            used_int = (total_int > 0) ? (int)(((total_int - free_int) * 100) / total_int) : 0;
            used_spi = (total_spi > 0) ? (int)(((total_spi - free_spi) * 100) / total_spi) : 0;
        }

        _lock_acquire(&lvgl_api_lock);
        time_till_next_ms = lv_timer_handler();
        if (do_mem)
        {
            if (bar_dram)
            {
                lv_bar_set_value(bar_dram, used_int, LV_ANIM_OFF);

                lv_label_set_text_fmt(lab_dram_info, "%04d/%04dKB", free_int / 1024, total_int / 1024);
            }
            if (bar_psram)
            {
                lv_bar_set_value(bar_psram, used_spi, LV_ANIM_OFF);
                lv_label_set_text_fmt(lab_psram_info, "%04d/%04dKB", free_spi / 1024, total_spi / 1024);
            }
        }
        _lock_release(&lvgl_api_lock);

        time_till_next_ms = MAX(time_till_next_ms, EXAMPLE_LVGL_TASK_MIN_DELAY_MS);
        time_till_next_ms = MIN(time_till_next_ms, EXAMPLE_LVGL_TASK_MAX_DELAY_MS);
        usleep(1000 * time_till_next_ms);
    }
}

// 以下是触摸驱�?

/* ========== 配置参数 ========== */
#define CTP_I2C_FREQ_HZ 100000
#define CTP_I2C_ADDR 0x15

#define TP_H_RES 240
#define TP_V_RES 320

#define TP_SWAP_XY 1
#define TP_MIRROR_X 0
#define TP_MIRROR_Y 0
#define TP_GAP_X 0
#define TP_GAP_Y 0

i2c_master_bus_handle_t s_bus = NULL;
i2c_master_dev_handle_t s_dev = NULL;
static SemaphoreHandle_t ctp_i2c_lock = NULL;

static lv_indev_t *s_indev = NULL;

/* ========== 基础I2C操作函数 ========== */
static esp_err_t ctp_reg_read(uint8_t reg, uint8_t *data, size_t len)
{
    if (!s_dev)
        return ESP_ERR_INVALID_STATE;
    if (ctp_i2c_lock)
    {
        xSemaphoreTake(ctp_i2c_lock, portMAX_DELAY);
    }
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, data, len, 1000);
    if (ctp_i2c_lock)
    {
        xSemaphoreGive(ctp_i2c_lock);
    }
    return err;
}

static esp_err_t ctp_reg_write(uint8_t reg, uint8_t val)
{
    if (!s_dev)
        return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {reg, val};
    if (ctp_i2c_lock)
    {
        xSemaphoreTake(ctp_i2c_lock, portMAX_DELAY);
    }
    esp_err_t err = i2c_master_transmit(s_dev, buf, sizeof(buf), 1000);
    if (ctp_i2c_lock)
    {
        xSemaphoreGive(ctp_i2c_lock);
    }
    return err;
}

/* ========== 触摸复位 ========== */
// static void ctp_reset(void)
// {
//     gpio_config_t rst = {
//         .pin_bit_mask = (1ULL << CTP_PIN_RST),
//         .mode = GPIO_MODE_OUTPUT};
//     gpio_config(&rst);
//     gpio_set_level(CTP_PIN_RST, 0);
//     vTaskDelay(pdMS_TO_TICKS(10));
//     gpio_set_level(CTP_PIN_RST, 1);
//     vTaskDelay(pdMS_TO_TICKS(50));
// }

/* ========== 坐标映射 ========== */
static void tp_map_to_lvgl(uint16_t rx, uint16_t ry, lv_point_t *pt)
{
    int16_t x = rx, y = ry;
    x -= TP_GAP_X;
    if (x < 0)
        x = 0;
    y -= TP_GAP_Y;
    if (y < 0)
        y = 0;

#if TP_SWAP_XY
    int16_t t = x;
    x = y;
    y = t;
#endif
#if TP_MIRROR_X
    x = (TP_H_RES - 1) - x;
#endif
#if TP_MIRROR_Y
    y = (TP_V_RES - 1) - y;
#endif
    if (x >= TP_H_RES)
        x = TP_H_RES - 1;
    if (y >= TP_V_RES)
        y = TP_V_RES - 1;

    pt->x = x;
    pt->y = y;
}

extern i2c_master_dev_handle_t s_dev; // 复用�?lcd.c 里的全局句柄

static esp_err_t ctp_reg_read_simple(uint8_t reg, uint8_t *data, size_t len)
{
    if (!s_dev)
        return ESP_ERR_INVALID_STATE;
    if (ctp_i2c_lock)
    {
        xSemaphoreTake(ctp_i2c_lock, portMAX_DELAY);
    }
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, data, len, 1000);
    if (ctp_i2c_lock)
    {
        xSemaphoreGive(ctp_i2c_lock);
    }
    return err;
}

static esp_err_t ctp_reg_write_simple(uint8_t reg, uint8_t val)
{
    if (!s_dev)
        return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {reg, val};
    if (ctp_i2c_lock)
    {
        xSemaphoreTake(ctp_i2c_lock, portMAX_DELAY);
    }
    esp_err_t err = i2c_master_transmit(s_dev, buf, sizeof(buf), 1000);
    if (ctp_i2c_lock)
    {
        xSemaphoreGive(ctp_i2c_lock);
    }
    return err;
}

// 开启手�? MotionMask(0xEC)
// Bit0: EnDClick, Bit1: EnConUD, Bit2: EnConLR
void ctp_enable_gesture(void)
{
    uint8_t mask = 0;
    mask |= (1 << 0); // 双击
    mask |= (1 << 1); // 连续上下�?
    mask |= (1 << 2); // 连续左右�?

    if (ctp_reg_write_simple(0xEC, mask) == ESP_OK)
    {
        ESP_LOGI("CTP", "MotionMask set to 0x%02X", mask);
    }
    else
    {
        ESP_LOGW("CTP", "MotionMask write failed");
    }
}

uint8_t my_gesture;

// 读取并打�?GestureID(0x01)
void ctp_print_gesture_id(void)
{

    uint8_t g = 0xFF;
    if (ctp_reg_read_simple(0x01, &g, 1) != ESP_OK)
    {
        ESP_LOGW("CTP", "Read GestureID failed");
        return;
    }

    const char *name = "UNKNOWN";
    switch (g)
    {
    case 0x00:
        name = "NONE";
        break;
    case 0x01:
        name = "SLIDE_UP";
        break;
    case 0x02:
        name = "SLIDE_DOWN";
        break;
    case 0x03:
        name = "SLIDE_LEFT";
        break;
    case 0x04:
        name = "SLIDE_RIGHT";
        break;
    case 0x05:
        name = "SINGLE_CLICK";
        break;
    case 0x0B:
        name = "DOUBLE_CLICK";
        break;
    case 0x0C:
        name = "LONG_PRESS";
        break;
    default:
        break;
    }

    my_gesture = g;

    // ESP_LOGI("CTP", "GestureID=0x%02X (%s)", g, name);
}

/* ========== 读取触摸坐标 ========== */
static bool ctp_read_once(lv_point_t *pt)
{
    uint8_t buf[7] = {0};
    if (ctp_reg_read(0x01, buf, sizeof(buf)) != ESP_OK)
        return false;

    uint8_t points = buf[1] & 0x0F;
    if (points == 0)
        return false;

    uint16_t x = ((buf[2] & 0x0F) << 8) | buf[3];
    uint16_t y = ((buf[4] & 0x0F) << 8) | buf[5];

    tp_map_to_lvgl(x, y, pt);

    ESP_LOGI("LVGL", "x=%d,y=%d", x, y);
    // ctp_print_gesture_id() ;

    return true;
}

/* ========== LVGL回调 ========== */
static void ctp_lvgl_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    lv_point_t p;
    bool touched = ctp_read_once(&p);

    if (touched)
    {
        data->point = p;
        data->state = LV_INDEV_STATE_PRESSED;

        // ESP_LOGW("TP_FLOW", "LVGL PRESSED at (%d,%d)", p.x, p.y);
    }
    else
    {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/* ========== 公共接口实现 ========== */
esp_err_t ctp_init(void)
{
    if (!ctp_i2c_lock)
    {
        ctp_i2c_lock = xSemaphoreCreateMutex();
    }
    // 1. 初始化I2C总线
    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .scl_io_num = CTP_PIN_SCL,
        .sda_io_num = CTP_PIN_SDA,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    i2c_new_master_bus(&bus_cfg, &s_bus);

    // 2. 绑定CST816D设备
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CTP_I2C_ADDR,
        .scl_speed_hz = CTP_I2C_FREQ_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev), TAG, "add device failed");

    // 3. 复位触摸芯片
    // ctp_reset();

    // 4. 读取芯片ID（可选）
    uint8_t id = 0;
    if (ctp_reg_read(0xA7, &id, 1) == ESP_OK)
        ESP_LOGI(TAG, "CST816D ID: 0x%02X", id);

    ESP_LOGI(TAG, "CST816D 初始化完�?");

    ESP_LOGI(TAG, "Scanning I2C...");
    for (int addr = 1; addr < 0x7F; addr++)
    {
        if (i2c_master_probe(s_bus, addr, 50) == ESP_OK)
        {
            ESP_LOGI(TAG, "Found I2C device at 0x%02X", addr);
        }
    }

    return ESP_OK;
}

lv_indev_t *ctp_register_lvgl(lv_display_t *disp)
{
    s_indev = lv_indev_create();
    lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_indev, ctp_lvgl_read_cb);
    lv_indev_set_display(s_indev, disp);

    ESP_LOGI(TAG, "LVGL 输入设备注册完成");
    return s_indev;
}

lv_indev_t *my_indev = NULL;

extern lv_obj_t *cam_panel;

void app_main(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        nvs_flash_erase();
        nvs_flash_init();
    }

    init_sdcard(); // 创建sd�?

    lcd_backlight_pwm_init();

    // ESP_LOGI(TAG, "Turn off LCD backlight");
    // gpio_config_t bk_gpio_config = {
    //     .mode = GPIO_MODE_OUTPUT,
    //     .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT
    // };
    // ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

    ESP_LOGI(TAG, "Initialize SPI bus");
    spi_bus_config_t buscfg = {
        .sclk_io_num = EXAMPLE_LCD_GPIO_SCLK,
        .mosi_io_num = EXAMPLE_LCD_GPIO_MOSI,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,

        .max_transfer_sz = EXAMPLE_LCD_H_RES * 80 * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    ESP_LOGI(TAG, "Install panel IO");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = EXAMPLE_LCD_GPIO_DC,
        .cs_gpio_num = EXAMPLE_LCD_GPIO_CS,
        .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = EXAMPLE_LCD_CMD_BITS,
        .lcd_param_bits = EXAMPLE_LCD_PARAM_BITS,
        .spi_mode = 0,
        .trans_queue_depth = 10,

    };
    // Attach the LCD to the SPI bus
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle));

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = EXAMPLE_LCD_GPIO_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };

    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io_handle, &panel_config, &panel_handle));
    ESP_LOGI(TAG, "Install ST7789 panel driver");
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_handle, true));

    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_handle, true, false));
    esp_lcd_panel_swap_xy(panel_handle, true);

    // user can flush pre-defined pattern to the screen before we turn on the screen or backlight
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    // ESP_LOGI(TAG, "Turn on LCD backlight");
    // gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();

    // create a lvgl display
    lv_display_t *display = lv_display_create(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);

    // alloc draw buffers used by LVGL
    // it's recommended to choose the size of the draw buffer(s) to be at least 1/10 screen sized
    size_t draw_buffer_sz = EXAMPLE_LCD_H_RES * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(lv_color16_t);

    void *buf1 = spi_bus_dma_memory_alloc(LCD_HOST, draw_buffer_sz, 0);
    assert(buf1);
    void *buf2 = spi_bus_dma_memory_alloc(LCD_HOST, draw_buffer_sz, 0);
    if (!buf2)
    {
        ESP_LOGW(TAG, "LVGL buf2 alloc failed, fallback to single buffer");
    }

    // initialize LVGL draw buffers
    lv_display_set_buffers(display, buf1, buf2, draw_buffer_sz, LV_DISPLAY_RENDER_MODE_PARTIAL);
    // associate the mipi panel handle to the display
    lv_display_set_user_data(display, panel_handle);
    // set color depth
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    // set the callback which can copy the rendered image to an area of the display
    lv_display_set_flush_cb(display, example_lvgl_flush_cb);

    ESP_LOGI(TAG, "Install LVGL tick timer");
    // Tick interface for LVGL (using esp_timer to generate 2ms periodic event)
    const esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &example_increase_lvgl_tick,
        .name = "lvgl_tick"};
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(lvgl_tick_timer, EXAMPLE_LVGL_TICK_PERIOD_MS * 1000));

    ESP_LOGI(TAG, "Register io panel event callback for LVGL flush ready notification");
    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = example_notify_lvgl_flush_ready,
    };
    /* Register done callback */
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io_handle, &cbs, display));

    ESP_LOGI(TAG, "Create LVGL task");
    xTaskCreate(example_lvgl_port_task,
                                    "LVGL",
                                    EXAMPLE_LVGL_TASK_STACK_SIZE,
                                    NULL,
                                    EXAMPLE_LVGL_TASK_PRIORITY,
                                    NULL
                                    );

    ESP_LOGI(TAG, "Display LVGL Meter Widget");
    // Lock the mutex due to the LVGL APIs are not thread-safe
    _lock_acquire(&lvgl_api_lock);
    example_lvgl_demo_ui(display);
    _lock_release(&lvgl_api_lock);

    cam_init_and_start(cam_panel);
    ctp_init();
    my_indev = ctp_register_lvgl(display);

    _lock_acquire(&lvgl_api_lock);

    // 确保 cam_panel 可以接收输入事件
    lv_obj_add_flag(cam_panel, LV_OBJ_FLAG_CLICKABLE);

    // 添加手势事件回调

    lv_obj_add_flag(cam_panel, LV_OBJ_FLAG_GESTURE_BUBBLE);

    _lock_release(&lvgl_api_lock);

    start_sd_detect_task();

    bat_adc_init();

    xTaskCreatePinnedToCoreWithCaps(adc_read_task, "adc_read_task", 4096, NULL, 6, NULL, 1, MALLOC_CAP_SPIRAM);
}
