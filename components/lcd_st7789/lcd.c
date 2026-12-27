/**
 ****************************************************************************************************
 * @file        lcd.c
 * @brief       1.69 寸 280x240 ST7789V SPI LCD 驱动实现
 *
 * 驱动思路（ESP-IDF esp_lcd）：
 *   第 1 层  spi_bus_initialize()       ：初始化 SPI2 主机，指定 SCLK / MOSI 引脚
 *   第 2 层  esp_lcd_new_panel_io_spi() ：挂一个 SPI 从设备，指定 CS / DC 引脚和时钟
 *   第 3 层  esp_lcd_new_panel_st7789() ：创建 ST7789 面板对象，指定 RES 引脚
 *
 * 刷屏采用“行缓冲 + DMA + 完成信号量”的方式：
 *   屏幕数据先写进内部 RAM 的 s_line_buf（可被 DMA 直接访问），
 *   调用 esp_lcd_panel_draw_bitmap() 后 DMA 在后台发送，
 *   发完触发回调释放信号量，函数等到信号量后才返回，保证缓冲区可安全复用。
 ****************************************************************************************************
 */

#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"

#include "DHT.h"
#include "lcd.h"
#include "lcdfont.h"

/* ================================ 内部参数 ================================ */

#define LCD_SPI_HOST        SPI2_HOST                   /* SPI2(FSPI)，SPI0/1 被 Flash/PSRAM 占用 */
#define LCD_PIXEL_CLOCK_HZ  (40 * 1000 * 1000)          /* SPI 时钟 40MHz（ST7789V 写入上限约 62.5MHz） */
#define LCD_CHUNK_LINES     40                          /* 行缓冲高度：40 行 * 280 * 2B = 22.4KB */
#define LCD_STR_MAX_LEN     64                          /* lcd_printf 单行最多 63 个字符 */

/* 显示方向：若画面镜像/颠倒，改这三个参数（0 或 1） */
#define LCD_SWAP_XY         1                           /* 1：交换 X/Y，把原生竖屏 240x280 变横屏 280x240 */
#define LCD_MIRROR_X        1                           /* X 方向镜像 */
#define LCD_MIRROR_Y        0                           /* Y 方向镜像 */

/* 面板显存偏移（单位：像素）。
 * ST7789 内部 GRAM 固定 240(列) x 320(行)，1.69 寸 240x280 玻璃在 320 行的长轴方向
 * 只露出 280 行，剩下的 320-280 = 40 行是上下各遮 20 行（居中遮挡，不是单边 40）。
 * 横屏（LCD_SWAP_XY=1，MADCTL = MV|MX = 0x60）时，长轴变成逻辑 X（CASET），
 * 所以单边偏移量是 20，填到 x_gap。参考 TFT_eSPI ST7789_Rotation.h：
 *   _init_height == 280 时，rotation 1/3（横屏）colstart = 20, rowstart = 0；
 *                        rotation 0/2（竖屏）colstart = 0,  rowstart = 20。
 * 如果填成 40，画面会整体再偏 20：一侧露出 20 列没写过的旧像素，另一侧被切掉 20 列。
 * 若你的模组黑边不是 20/20 居中（例如 0/40），再按“整屏白 + 1px 边框”实测改成 0 或 40。 */
#define LCD_GAP_X           20                          /* 逻辑 X 方向偏移（横屏 = 长轴） */
#define LCD_GAP_Y           0                           /* 逻辑 Y 方向偏移（短轴 240 用满，不需偏移） */

static const char *TAG = "SPI_LCD";

/* ================================ 内部变量 ================================ */

static esp_lcd_panel_io_handle_t s_io = NULL;           /* 面板 IO 句柄 */
static esp_lcd_panel_handle_t    s_panel = NULL;        /* ST7789 面板句柄 */
static SemaphoreHandle_t         s_trans_done_sem = NULL; /* 颜色数据 DMA 完成信号量 */

/* 行缓冲：放在内部 SRAM 的 .bss 段，可被 SPI DMA 直接访问。
 * 大小可容纳 LCD_CHUNK_LINES 行、整屏宽的像素。 */
static uint16_t s_line_buf[LCD_WIDTH * LCD_CHUNK_LINES];

/* ================================ 应用显示任务 ================================ */
/* 注意：函数名必须与 lcd.h 中的声明、main.c 中 xTaskCreate() 的调用保持一致 */
void lcd_task(void *pvParameter)
{
    (void)pvParameter;

    ESP_LOGI(TAG, "Starting SPI_LCD Task");
    
    /* ---------------- 画静态界面：只画一次 ---------------- */
    lcd_clear(LCD_COLOR_WHITE);                                     /* 全屏清成黑色 */
    lcd_fill_rect(0, 0, LCD_WIDTH, 32, LCD_COLOR_NAVY);             /* 顶部标题栏 */
    lcd_draw_string(8, 8, "ESP32-S3  ST7789V",
                    LCD_FONT_16, LCD_COLOR_WHITE, LCD_COLOR_NAVY);

    lcd_draw_string(8, 44, "RES: 280x240  SPI",
                    LCD_FONT_16, LCD_COLOR_CYAN, LCD_COLOR_WHITE);
    lcd_fill_rect(8, 72, LCD_WIDTH - 16, 2, LCD_COLOR_GRAY);        /* 分隔线 */

    lcd_draw_string(8, 94, "COUNT",
                    LCD_FONT_16, LCD_COLOR_GRAY, LCD_COLOR_WHITE);

    lcd_draw_string(8, 196, "Hello-ESP32",
                    LCD_FONT_16, LCD_COLOR_BLACK, LCD_COLOR_WHITE);

    /* ---------------- 主循环：每秒刷新一次动态数据 ---------------- */
    uint32_t count = 0;

    while(1)
    {
        /* 大号数字：6 位宽度，新数据直接覆盖旧数据（底色为黑） */
        lcd_show_num(96, 88, (int32_t)count, 6, LCD_FONT_16,
                     LCD_COLOR_YELLOW, LCD_COLOR_WHITE);

        /* 当前湿度：printf 风格格式化显示 */
        lcd_printf(8, 132, LCD_FONT_24, LCD_COLOR_RED, LCD_COLOR_WHITE,
                   "Hum  : %6.1f %%", humidity);

        /* 当前温度 */
        lcd_printf(8, 158, LCD_FONT_24,LCD_COLOR_GREEN , LCD_COLOR_WHITE,
                   "Tmp: %6.1f C", temperature);

        printf("Hello-ESP32  count=%lu\r\n", (unsigned long)count);

        count++;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/* ================================ 底层辅助函数 ================================ */

/**
 * @brief       颜色数据传输完成回调（SPI 中断上下文）
 * @note        esp_lcd_panel_draw_bitmap() 把数据交给 DMA 就返回，DMA 发完才进这里。
 *              回调里释放信号量，通知 lcd_flush() 可以复用缓冲区。
 */
static bool IRAM_ATTR lcd_on_color_done(esp_lcd_panel_io_handle_t io,
                                        esp_lcd_panel_io_event_data_t *edata,
                                        void *user_ctx)
{
    BaseType_t high_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(s_trans_done_sem, &high_task_woken);
    return (high_task_woken == pdTRUE);
}

/**
 * @brief       把 s_line_buf 中已填好的数据刷到屏幕的指定窗口
 * @param       x1,y1 : 窗口左上角（包含）
 * @param       x2,y2 : 窗口右下角（不包含）
 * @note        s_line_buf 中的数据必须按行优先存放，宽度 = x2 - x1，
 *              像素数不超过 LCD_WIDTH * LCD_CHUNK_LINES。
 */
static void lcd_flush(int x1, int y1, int x2, int y2)
{
    /* draw_bitmap 内部会自动发 CASET/RASET 设置窗口，再发 RAMWR 数据 */
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel, x1, y1, x2, y2, s_line_buf));

    /* 等 DMA 真正发完，否则下一轮重填缓冲区会覆盖还没发出去的数据 */
    xSemaphoreTake(s_trans_done_sem, portMAX_DELAY);
}

/**
 * @brief       取字库中某个字符的点阵数据指针
 * @param       ch : ASCII 字符
 * @param       size : 字号
 * @note        字库格式（PC2LCD2002 取模）：阴码 + 逐行式 + 顺向，即一行一行存，
 *              每字节从高位到低位对应从左到右的像素。
 *              12 号：12 行 * 1 字节；16 号：16 行 * 1 字节；24 号：24 行 * 2 字节（低 4 位不用）。
 */
static const uint8_t *lcd_get_glyph(char ch, lcd_font_size_t size)
{
    uint8_t idx;

    if ((uint8_t)ch < ' ' || (uint8_t)ch > '~') {
        ch = ' ';                                       /* 非可见字符一律显示成空格 */
    }
    idx = (uint8_t)ch - ' ';                            /* 字库从空格(0x20)开始存放 */

    switch (size) {
        case LCD_FONT_12:
            return &asc2_1206[idx][0];
        case LCD_FONT_24:
            return &asc2_2412[idx][0];
        case LCD_FONT_16:
        default:
            return &asc2_1608[idx][0];
    }
}

/**
 * @brief       读取某个字符点阵中 (row, col) 处的像素是否为亮点
 * @param       glyph : 点阵数据
 * @param       size  : 字号（行数 = 字号，列数 = 字号/2）
 * @param       row   : 行号，0 在顶部
 * @param       col   : 列号，0 在最左
 * @retval      true 表示该点亮（需要画成字符颜色）
 */
static bool lcd_glyph_bit(const uint8_t *glyph, lcd_font_size_t size, int row, int col)
{
    switch (size) {
        case LCD_FONT_12:
        case LCD_FONT_16:
            /* 每行 1 字节，行内 MSB 在最左边；12 号字只用高 6 位 */
            return (glyph[row] & (0x80 >> col)) != 0;

        case LCD_FONT_24:
            /* 每行 2 字节，行内 MSB 在最左边；有效宽度 12 像素 */
            return (glyph[row * 2 + (col >> 3)] & (0x80 >> (col & 0x07))) != 0;

        default:
            return false;
    }
}

/* ================================ 初始化 ================================ */

esp_err_t lcd_init(void)
{
    ESP_RETURN_ON_FALSE(s_panel == NULL, ESP_ERR_INVALID_STATE, TAG, "lcd already initialized");

    /* 0. 背光 GPIO 先配好，默认熄灭，等屏初始化完成再点亮 */
    gpio_config_t blk_conf = {
        .pin_bit_mask = (1ULL << LCD_PIN_BLK),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&blk_conf), TAG, "backlight gpio config failed");
    gpio_set_level(LCD_PIN_BLK, !LCD_BLK_ON_LEVEL);

    /* 1. 创建 DMA 完成信号量 */
    s_trans_done_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_trans_done_sem != NULL, ESP_ERR_NO_MEM, TAG, "create semaphore failed");

    /* 2. 初始化 SPI2 总线
     *    - LCD 只写不读，MISO 不接，miso_io_num = -1
     *    - SCL/SDA/CS 用 GPIO12/11/10，正好是 SPI2 的 IO_MUX 默认引脚，总线自动走最优路径
     *    - max_transfer_sz 是单次 SPI 传输允许的最大字节数，给全屏大小留余量 */
    spi_bus_config_t buscfg = {
        .sclk_io_num     = LCD_PIN_SCL,
        .mosi_io_num     = LCD_PIN_SDA,
        .miso_io_num     = -1,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO),
                        TAG, "spi bus init failed");

    /* 3. 创建面板 IO（把屏幕当作 SPI2 上的一个从设备）
     *    - dc_gpio_num : 驱动会自动在“命令/数据”之间翻转 DC
     *    - cs_gpio_num : 填 GPIO10 时用 SPI2 硬件片选 FSPICS0，与 IO_MUX 匹配
     *    - ST7789 的命令和参数都是 8 位 */
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num         = LCD_PIN_DC,
        .cs_gpio_num         = LCD_PIN_CS,
        .spi_mode            = 0,
        .pclk_hz             = LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth   = 2,
        .lcd_cmd_bits        = 8,
        .lcd_param_bits      = 8,
        .on_color_trans_done = lcd_on_color_done,
        .user_ctx            = NULL,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST,
                                                 &io_config, &s_io),
                        TAG, "create panel io failed");

    /* 4. 创建 ST7789 面板对象：RGB 顺序、RGB565、RES 接 GPIO9 */
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_PIN_RES,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(s_io, &panel_config, &s_panel),
                        TAG, "create st7789 panel failed");

    /* 5. 硬件复位 -> 发初始化命令（SLPOUT/MADCTL/COLMOD/RAMCTRL 等驱动内部已封装） */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset failed");
    vTaskDelay(pdMS_TO_TICKS(120));                     /* 复位后多等一会儿，等屏内部电路稳定 */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init failed");

    /* 6. 面板参数：IPS 屏开反显；用 swap_xy + mirror 调成横屏方向 */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel, true), TAG, "invert color failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(s_panel, LCD_SWAP_XY), TAG, "swap xy failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel, LCD_MIRROR_X, LCD_MIRROR_Y), TAG, "mirror failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, LCD_GAP_Y), TAG, "set gap failed");

    /* 7. 开显示、清成黑屏、点亮背光 */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "disp on failed");
    lcd_clear(LCD_COLOR_BLACK);
    lcd_set_backlight(true);

    return ESP_OK;
}

void lcd_set_backlight(bool on)
{
    gpio_set_level(LCD_PIN_BLK, on ? LCD_BLK_ON_LEVEL : !LCD_BLK_ON_LEVEL);
}

/* ================================ 图形绘制 ================================ */

void lcd_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    /* 边界裁剪 */
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_WIDTH)  { w = LCD_WIDTH - x; }
    if (y + h > LCD_HEIGHT) { h = LCD_HEIGHT - y; }
    if (w <= 0 || h <= 0) {
        return;
    }

    /* 一次 DMA 最多刷 LCD_CHUNK_LINES 行，按行分块循环 */
    for (int row = 0; row < h; ) {
        int lines = h - row;
        if (lines > LCD_CHUNK_LINES) {
            lines = LCD_CHUNK_LINES;
        }

        int pixels = lines * w;
        for (int i = 0; i < pixels; i++) {
            s_line_buf[i] = color;
        }

        lcd_flush(x, y + row, x + w, y + row + lines);
        row += lines;
    }
}

void lcd_clear(uint16_t color)
{
    lcd_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, color);
}

/* ================================ 字符显示 ================================ */

void lcd_draw_string(int x, int y, const char *str, lcd_font_size_t size,
                     uint16_t color, uint16_t bg_color)
{
    if (str == NULL) {
        return;
    }
    if (size != LCD_FONT_12 && size != LCD_FONT_16 && size != LCD_FONT_24) {
        return;
    }

    const int cw  = (int)size / 2;                      /* 字符宽度 = 字号 / 2 */
    const int len = (int)strlen(str);

    /* 需要显示的矩形区域，并做屏幕裁剪 */
    int x0 = x;
    int y0 = y;
    int x1 = x + len * cw;
    int y1 = y + (int)size;

    if (x1 <= 0 || y1 <= 0 || x0 >= LCD_WIDTH || y0 >= LCD_HEIGHT) {
        return;
    }
    if (x0 < 0)            { x0 = 0; }
    if (y0 < 0)            { y0 = 0; }
    if (x1 > LCD_WIDTH)    { x1 = LCD_WIDTH; }
    if (y1 > LCD_HEIGHT)   { y1 = LCD_HEIGHT; }

    const int w = x1 - x0;
    const int h = y1 - y0;
    if (w <= 0 || h <= 0) {
        return;
    }

    /* 整块先铺底色（这样新内容会直接盖住旧内容，不需要先清屏） */
    for (int i = 0; i < w * h; i++) {
        s_line_buf[i] = bg_color;
    }

    /* 逐字符、逐像素把亮点写进缓冲区 */
    for (int ci = 0; ci < len; ci++) {
        const uint8_t *glyph = lcd_get_glyph(str[ci], size);
        const int cx = x + ci * cw;

        for (int row = 0; row < (int)size; row++) {
            const int py = y + row;
            if (py < y0 || py >= y1) {
                continue;                               /* 被上下裁剪掉的行不画 */
            }

            for (int col = 0; col < cw; col++) {
                const int px = cx + col;
                if (px < x0 || px >= x1) {
                    continue;                           /* 被左右裁剪掉的列不画 */
                }
                if (lcd_glyph_bit(glyph, size, row, col)) {
                    s_line_buf[(py - y0) * w + (px - x0)] = color;
                }
            }
        }
    }

    /* 整行文字一次性刷到屏幕（字号 <= 24 <= LCD_CHUNK_LINES，缓冲区装得下） */
    lcd_flush(x0, y0, x1, y1);
}

void lcd_draw_char(int x, int y, char ch, lcd_font_size_t size,
                   uint16_t color, uint16_t bg_color)
{
    char buf[2] = { ch, '\0' };
    lcd_draw_string(x, y, buf, size, color, bg_color);
}

void lcd_printf(int x, int y, lcd_font_size_t size,
                uint16_t color, uint16_t bg_color, const char *fmt, ...)
{
    char buf[LCD_STR_MAX_LEN];
    va_list args;

    if (fmt == NULL) {
        return;
    }

    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    lcd_draw_string(x, y, buf, size, color, bg_color);
}

void lcd_show_num(int x, int y, int32_t num, uint8_t len, lcd_font_size_t size,
                  uint16_t color, uint16_t bg_color)
{
    char buf[16];

    if (len == 0 || len >= sizeof(buf)) {
        len = (len == 0) ? 1 : (sizeof(buf) - 1);
    }

    /* 按 len 宽度右对齐：不足部分补空格，超出时完整显示 */
    snprintf(buf, sizeof(buf), "%*ld", (int)len, (long)num);
    lcd_draw_string(x, y, buf, size, color, bg_color);
}

