/**
 ****************************************************************************************************
 * @file        lcd.h
 * @brief       1.69 寸 280x240 ST7789V SPI LCD 驱动（ESP-IDF esp_lcd 封装）
 *
 * 软件分层：
 *   lcd_init()         初始化 SPI2 总线 + 面板 IO + ST7789 面板 + 背光
 *   lcd_clear()        全屏填充纯色
 *   lcd_fill_rect()    填充矩形
 *   lcd_draw_string()  在任意位置显示 ASCII 字符串（12/16/24 号点阵字）
 *   lcd_printf()       格式化显示数据，例如 lcd_printf(8, 10, LCD_FONT_16, ..., "T=%d.%d C", ...)
 *   lcd_show_num()     显示指定宽度的整数（右对齐，不足补空格）
 ****************************************************************************************************
 */

#ifndef __LCD_H
#define __LCD_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ================================ 硬件配置（按实际接线修改） ================================ */

#define LCD_PIN_SCL         12      /* SCL -> SPI2 FSPICLK（IO_MUX 默认脚） */
#define LCD_PIN_SDA         11      /* SDA -> SPI2 FSPID/MOSI（IO_MUX 默认脚） */
#define LCD_PIN_CS          10      /* CS  -> SPI2 FSPICS0（IO_MUX 默认脚） */
#define LCD_PIN_DC          8       /* DC  数据/命令选择 */
#define LCD_PIN_RES         9       /* RES 硬件复位 */
#define LCD_PIN_BLK         18      /* BLK 背光 */

#define LCD_BLK_ON_LEVEL    1       /* 背光点亮电平，接反了改成 0 */

/* ================================ 屏幕参数 ================================ */

#define LCD_WIDTH           280     /* 水平分辨率（横屏） */
#define LCD_HEIGHT          240     /* 垂直分辨率 */

/* RGB565 常用颜色 */
#define LCD_COLOR_BLACK     0x0000
#define LCD_COLOR_WHITE     0xFFFF
#define LCD_COLOR_RED       0xF800
#define LCD_COLOR_GREEN     0x07E0
#define LCD_COLOR_BLUE      0x001F
#define LCD_COLOR_YELLOW    0xFFE0
#define LCD_COLOR_CYAN      0x07FF
#define LCD_COLOR_MAGENTA   0xF81F
#define LCD_COLOR_GRAY      0x8410
#define LCD_COLOR_NAVY      0x000F     /* 深蓝色，适合做标题栏 */
#define LCD_COLOR_ORANGE    0xFD20

/* 字体大小：enum 的值就是字符高度（像素），字符宽度 = 高度 / 2 */
typedef enum {
    LCD_FONT_12 = 12,               /* 6x12 小号字，适合少量参数 */
    LCD_FONT_16 = 16,               /* 8x16 常规字，最常用 */
    LCD_FONT_24 = 24,               /* 12x24 大号字，适合显示数值 */
} lcd_font_size_t;

/**
 * @brief       LCD 应用显示任务（界面 + 每秒刷新数据），由 main.c 用 xTaskCreate 创建
 * @param       pvParameter : 任务参数，目前不用，传 NULL 即可
 * @note        需先调用 lcd_init() 再创建本任务。任务内有死循环，不会返回。
 */
void lcd_task(void *pvParameter);

/* ================================ 接口函数 ================================ */

/**
 * @brief       初始化 LCD（SPI2 + ST7789 + 背光），初始画面为全屏黑色
 * @retval      ESP_OK 成功；其它为失败原因
 */
esp_err_t lcd_init(void);

/**
 * @brief       开关背光
 * @param       on : true 点亮，false 熄灭
 */
void lcd_set_backlight(bool on);

/**
 * @brief       全屏填充纯色
 * @param       color : RGB565 颜色
 */
void lcd_clear(uint16_t color);

/**
 * @brief       填充矩形区域（自动做屏幕边界裁剪）
 * @param       x,y    : 左上角坐标
 * @param       w,h    : 宽、高（像素）
 * @param       color  : RGB565 颜色
 */
void lcd_fill_rect(int x, int y, int w, int h, uint16_t color);

/**
 * @brief       在 (x, y) 处显示一个 ASCII 字符
 * @param       x,y      : 字符左上角坐标
 * @param       ch       : ASCII 字符（0x20~0x7E），其它字符按空格显示
 * @param       size     : 字号 LCD_FONT_12 / 16 / 24
 * @param       color    : 字符颜色
 * @param       bg_color : 字符底色（会把整个字符矩形区域铺满，方便覆盖旧内容）
 */
void lcd_draw_char(int x, int y, char ch, lcd_font_size_t size,
                   uint16_t color, uint16_t bg_color);

/**
 * @brief       在 (x, y) 处显示 ASCII 字符串
 * @param       x,y      : 字符串左上角坐标
 * @param       str      : 字符串，仅支持 0x20~0x7E 的可见 ASCII 字符
 * @param       size     : 字号 LCD_FONT_12 / 16 / 24
 * @param       color    : 字符颜色
 * @param       bg_color : 字符底色（整个字符串矩形区域铺满）
 * @note        不做自动换行；超出屏幕的部分会被裁剪。
 *              字体高 24 时一行最多放约 23 个字符。
 */
void lcd_draw_string(int x, int y, const char *str, lcd_font_size_t size,
                     uint16_t color, uint16_t bg_color);

/**
 * @brief       格式化显示数据（用法同 printf，单行，最多 63 个字符）
 * @param       x,y      : 左上角坐标
 * @param       size     : 字号 LCD_FONT_12 / 16 / 24
 * @param       color    : 字符颜色
 * @param       bg_color : 字符底色
 * @param       fmt      : 格式化字符串
 * @note        例：lcd_printf(8, 40, LCD_FONT_16, LCD_COLOR_GREEN, LCD_COLOR_BLACK,
 *                            "TEMP: %d.%d C", 25, 6);
 */
void lcd_printf(int x, int y, lcd_font_size_t size,
                uint16_t color, uint16_t bg_color, const char *fmt, ...)
                __attribute__((format(printf, 6, 7)));

/**
 * @brief       显示一个整数，占 len 个字符宽度（右对齐，不足部分用底色填充）
 * @param       x,y      : 左上角坐标
 * @param       num      : 要显示的整数
 * @param       len      : 显示宽度（字符个数），超出时会自动显示完整数字
 * @param       size     : 字号 LCD_FONT_12 / 16 / 24
 * @param       color    : 字符颜色
 * @param       bg_color : 字符底色
 * @note        例：lcd_show_num(8, 100, count, 6, LCD_FONT_24, YELLOW, BLACK)
 *              会显示 "   123"，下一次显示 "   124" 时直接覆盖旧内容。
 */
void lcd_show_num(int x, int y, int32_t num, uint8_t len, lcd_font_size_t size,
                  uint16_t color, uint16_t bg_color);



#ifdef __cplusplus
}
#endif

#endif /* __LCD_H */
