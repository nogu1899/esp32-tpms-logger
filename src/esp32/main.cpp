#include <Arduino.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include <lvgl.h>
#include "TCA9554.h"

// --------------------------------------------------
// Waveshare ESP32-S3-Touch-LCD-3.5
// --------------------------------------------------
#define GFX_BL      6

#define SPI_MISO    2
#define SPI_MOSI    1
#define SPI_SCLK    5

#define LCD_CS     -1
#define LCD_DC      3
#define LCD_RST    -1

#define LCD_WIDTH   320
#define LCD_HEIGHT  480

#define I2C_SDA     8
#define I2C_SCL     7

// --------------------------------------------------
// LCD
// --------------------------------------------------
TCA9554 TCA(0x20);

Arduino_DataBus *bus = new Arduino_ESP32SPI(
    LCD_DC,
    LCD_CS,
    SPI_SCLK,
    SPI_MOSI,
    SPI_MISO
);

Arduino_GFX *gfx = new Arduino_ST7796(
    bus,
    LCD_RST,
    0,
    true,
    LCD_WIDTH,
    LCD_HEIGHT
);

// LVGL描画バッファ
static uint16_t draw_buf[LCD_WIDTH * 40];

// --------------------------------------------------
// LCD Reset
// --------------------------------------------------
void lcd_reset()
{
    TCA.write1(1, 1);
    delay(10);

    TCA.write1(1, 0);
    delay(10);

    TCA.write1(1, 1);
    delay(200);
}

// --------------------------------------------------
// LVGL -> Arduino_GFX
// --------------------------------------------------
void display_flush_cb(
    lv_display_t *disp,
    const lv_area_t *area,
    uint8_t *px_map)
{
    int32_t width =
        area->x2 - area->x1 + 1;

    int32_t height =
        area->y2 - area->y1 + 1;

    gfx->draw16bitRGBBitmap(
        area->x1,
        area->y1,
        reinterpret_cast<uint16_t *>(px_map),
        width,
        height
    );

    lv_display_flush_ready(disp);
}

// --------------------------------------------------
// setup
// --------------------------------------------------
void setup()
{
    // I2C
    Wire.begin(I2C_SDA, I2C_SCL);

    // TCA9554
    TCA.begin();
    TCA.pinMode1(1, OUTPUT);

    // LCD reset
    lcd_reset();

    // LCD
    gfx->begin();
    gfx->fillScreen(gfx->color565(0, 0, 0));

    // Backlight
    pinMode(GFX_BL, OUTPUT);
    digitalWrite(GFX_BL, HIGH);

    // --------------------------------------------------
    // LVGL
    // --------------------------------------------------
    lv_init();

    lv_tick_set_cb([]() -> uint32_t {
        return millis();
    });

    lv_display_t *display =
        lv_display_create(LCD_WIDTH, LCD_HEIGHT);

    lv_display_set_color_format(
        display,
        LV_COLOR_FORMAT_RGB565
    );

    lv_display_set_buffers(
        display,
        draw_buf,
        nullptr,
        sizeof(draw_buf),
        LV_DISPLAY_RENDER_MODE_PARTIAL
    );

    lv_display_set_flush_cb(
        display,
        display_flush_cb
    );

    // --------------------------------------------------
    // LVGL テスト画面
    // --------------------------------------------------

    lv_obj_t *label =
        lv_label_create(lv_screen_active());

    lv_label_set_text(
        label,
        "ESP32 + LVGL OK!"
    );

    lv_obj_set_style_text_font(
        label,
        &lv_font_montserrat_14,
        0
    );

    lv_obj_align(
        label,
        LV_ALIGN_CENTER,
        0,
        -60
    );

    lv_obj_t *button =
        lv_button_create(lv_screen_active());

    lv_obj_set_size(
        button,
        180,
        60
    );

    lv_obj_align(
        button,
        LV_ALIGN_CENTER,
        0,
        40
    );

    lv_obj_t *buttonLabel =
        lv_label_create(button);

    lv_label_set_text(
        buttonLabel,
        "TEST BUTTON"
    );

    lv_obj_center(buttonLabel);
}

// --------------------------------------------------
// loop
// --------------------------------------------------
void loop()
{
    lv_timer_handler();
    delay(5);
}