#include "display.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "display";

#define PIN_CS CONFIG_DISP_CS_GPIO
#define PIN_DC CONFIG_DISP_DC_GPIO
#define PIN_RST CONFIG_DISP_RST_GPIO
#define PIN_BL CONFIG_DISP_BL_GPIO
#define PIN_MOSI CONFIG_DISP_MOSI_GPIO
#define PIN_SCLK CONFIG_DISP_SCLK_GPIO
#define PIN_MISO CONFIG_DISP_MISO_GPIO

#define SPI_HOST SPI2_HOST
#define CHUNK_PIXELS (DISPLAY_W) /* one full row of RGB666 */

static spi_device_handle_t s_spi;
static uint8_t *s_chunk; /* CHUNK_PIXELS * 3, DMA capable */
static bool s_ready;

/* --- low level ---------------------------------------------------------- */

static inline void dc(bool data)
{
    gpio_set_level(PIN_DC, data ? 1 : 0);
}

static void spi_send(const void *data, size_t len)
{
    if (len == 0) {
        return;
    }
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = data,
    };
    ESP_ERROR_CHECK(spi_device_polling_transmit(s_spi, &t));
}

static void cmd(uint8_t c)
{
    dc(false);
    spi_send(&c, 1);
}

static void data(const uint8_t *d, size_t n)
{
    dc(true);
    spi_send(d, n);
}

static void cmd_data(uint8_t c, const uint8_t *d, size_t n)
{
    cmd(c);
    data(d, n);
}

static void set_window(int x0, int y0, int x1, int y1)
{
    uint8_t buf[4];
    buf[0] = (uint8_t)(x0 >> 8);
    buf[1] = (uint8_t)x0;
    buf[2] = (uint8_t)(x1 >> 8);
    buf[3] = (uint8_t)x1;
    cmd_data(0x2A, buf, sizeof(buf));

    buf[0] = (uint8_t)(y0 >> 8);
    buf[1] = (uint8_t)y0;
    buf[2] = (uint8_t)(y1 >> 8);
    buf[3] = (uint8_t)y1;
    cmd_data(0x2B, buf, sizeof(buf));

    cmd(0x2C); /* RAMWR */
}

uint16_t display_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

/* --- init --------------------------------------------------------------- */

void display_init(void)
{
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_DC) | (1ULL << PIN_RST) | (1ULL << PIN_BL),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&out));

#if CONFIG_DISP_BL_INVERT
    gpio_set_level(PIN_BL, 1);
#else
    gpio_set_level(PIN_BL, 0);
#endif
    gpio_set_level(PIN_RST, 1);

    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = CHUNK_PIXELS * 3,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI_HOST, &bus, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t dev = {
        .clock_speed_hz = CONFIG_DISP_SPI_MHZ * 1000 * 1000,
        .mode = 0,
        .spics_io_num = PIN_CS,
        .queue_size = 1,
        /* The panel is write-only: skip the dummy-cycle / MISO timing
         * compensation that caps full-duplex SPI at ~26 MHz in IDF 6.x. */
        .flags = SPI_DEVICE_NO_DUMMY,
    };
    esp_err_t err = spi_bus_add_device(SPI_HOST, &dev, &s_spi);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%d MHz rejected (%s), falling back to 20 MHz",
                 CONFIG_DISP_SPI_MHZ, esp_err_to_name(err));
        dev.clock_speed_hz = 20 * 1000 * 1000;
        ESP_ERROR_CHECK(spi_bus_add_device(SPI_HOST, &dev, &s_spi));
    }

    s_chunk = spi_bus_dma_memory_alloc(SPI_HOST, CHUNK_PIXELS * 3, 0);
    if (s_chunk == NULL) {
        ESP_LOGE(TAG, "no DMA memory for the line buffer");
        abort();
    }

    /* Hardware reset. */
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    cmd(0x01); /* SWRESET */
    vTaskDelay(pdMS_TO_TICKS(120));

    static const uint8_t gamma_p[] = {0x00, 0x03, 0x09, 0x08, 0x16, 0x0A, 0x3F,
                                      0x78, 0x4C, 0x09, 0x0A, 0x08, 0x16, 0x1A,
                                      0x0F};
    static const uint8_t gamma_n[] = {0x00, 0x16, 0x19, 0x03, 0x0F, 0x05, 0x32,
                                      0x45, 0x46, 0x04, 0x0E, 0x0D, 0x35, 0x37,
                                      0x0F};
    static const uint8_t power1[] = {0x17, 0x15};
    static const uint8_t power2[] = {0x41};
    static const uint8_t vcom[] = {0x00, 0x12, 0x80};
    static const uint8_t madctl[] = {CONFIG_DISP_MADCTL};
    static const uint8_t pixfmt[] = {0x66}; /* 18 bpp RGB666 over SPI */
    static const uint8_t interface[] = {0x00};
    static const uint8_t frame_rate[] = {0xA0};
    static const uint8_t display_inversion[] = {0x02};
    static const uint8_t entry_mode[] = {0x02, 0x02, 0x3B};
    static const uint8_t adjust[] = {0x00};
    static const uint8_t pumpratio[] = {0xA9, 0x51, 0x2C, 0x82};

    cmd_data(0xE0, gamma_p, sizeof(gamma_p));
    cmd_data(0xE1, gamma_n, sizeof(gamma_n));
    cmd_data(0xC0, power1, sizeof(power1));
    cmd_data(0xC1, power2, sizeof(power2));
    cmd_data(0xC5, vcom, sizeof(vcom));
    cmd_data(0x36, madctl, sizeof(madctl));
    cmd_data(0x3A, pixfmt, sizeof(pixfmt));
    cmd_data(0xB0, interface, sizeof(interface));
    cmd_data(0xB1, frame_rate, sizeof(frame_rate));
    cmd_data(0xB4, display_inversion, sizeof(display_inversion));
    cmd_data(0xB6, entry_mode, sizeof(entry_mode));
    cmd_data(0xE9, adjust, sizeof(adjust));
    cmd_data(0xF7, pumpratio, sizeof(pumpratio));

    cmd(0x11); /* SLPOUT */
    vTaskDelay(pdMS_TO_TICKS(120));
    cmd(0x29); /* DISPON */
    vTaskDelay(pdMS_TO_TICKS(20));
#if CONFIG_DISP_INVERT
    cmd(0x21); /* INVON */
#else
    cmd(0x20); /* INVOFF */
#endif

    /* Backlight PWM. */
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_1,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    ledc_channel_config_t ch = {
        .gpio_num = PIN_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_6,
        .timer_sel = LEDC_TIMER_1,
        .duty = 0,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ch));

    s_ready = true;
    display_clear(0x0000);
    display_backlight(CONFIG_DISP_BL_PERCENT);
    ESP_LOGI(TAG, "ILI9488 ready: %dx%d, SPI %d MHz, MADCTL 0x%02X", DISPLAY_W,
             DISPLAY_H, CONFIG_DISP_SPI_MHZ, CONFIG_DISP_MADCTL);
}

void display_backlight(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    uint32_t duty = ((uint32_t)percent * 1023u + 50u) / 100u;
#if CONFIG_DISP_BL_INVERT
    duty = 1023u - duty;
#endif
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
}

/* --- primitives --------------------------------------------------------- */

void display_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (!s_ready || w <= 0 || h <= 0) {
        return;
    }
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > DISPLAY_W) {
        w = DISPLAY_W - x;
    }
    if (y + h > DISPLAY_H) {
        h = DISPLAY_H - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }

    set_window(x, y, x + w - 1, y + h - 1);

    size_t total = (size_t)w * (size_t)h;
    size_t done = 0;
    while (done < total) {
        size_t n = total - done;
        if (n > CHUNK_PIXELS) {
            n = CHUNK_PIXELS;
        }
        uint8_t *p = s_chunk;
        uint8_t r = (uint8_t)((color >> 11) & 0x1F);
        uint8_t g = (uint8_t)((color >> 5) & 0x3F);
        uint8_t b = (uint8_t)(color & 0x1F);
        uint8_t r6 = (uint8_t)((r << 3) | (r >> 2));
        uint8_t g6 = (uint8_t)(g << 2);
        uint8_t b6 = (uint8_t)((b << 3) | (b >> 2));
        for (size_t i = 0; i < n; i++) {
            p[0] = r6;
            p[1] = g6;
            p[2] = b6;
            p += 3;
        }
        data(s_chunk, n * 3);
        done += n;
    }
}

void display_clear(uint16_t color)
{
    display_fill_rect(0, 0, DISPLAY_W, DISPLAY_H, color);
}

void display_hline(int x, int y, int w, uint16_t color)
{
    display_fill_rect(x, y, w, 1, color);
}

void display_vline(int x, int y, int h, uint16_t color)
{
    display_fill_rect(x, y, 1, h, color);
}

void display_frame_rect(int x, int y, int w, int h, uint16_t color)
{
    display_hline(x, y, w, color);
    display_hline(x, y + h - 1, w, color);
    display_vline(x, y, h, color);
    display_vline(x + w - 1, y, h, color);
}

void display_bar(int x, int y, int w, int h, uint16_t level, uint16_t fg,
                 uint16_t bg)
{
    if (level > 1000) {
        level = 1000;
    }
    display_fill_rect(x, y, w, h, bg);
    int fill = (int)(((uint32_t)w * level + 500u) / 1000u);
    if (fill > 0) {
        display_fill_rect(x, y, fill, h, fg);
    }
}

/* --- shapes ------------------------------------------------------------- */

static void round_fill(int x, int y, int w, int h, int r, uint16_t color)
{
    if (r <= 0) {
        display_fill_rect(x, y, w, h, color);
        return;
    }
    display_fill_rect(x + r, y, w - 2 * r, h, color);
    display_fill_rect(x, y + r, r, h - 2 * r, color);
    display_fill_rect(x + w - r, y + r, r, h - 2 * r, color);
    for (int dy = 0; dy < r; dy++) {
        int k = r - 1 - dy;
        int dx = r - (int)(sqrtf((float)(r * r - k * k)) + 0.5f);
        int span = w - 2 * dx;
        if (span <= 0) {
            continue;
        }
        display_fill_rect(x + dx, y + dy, span, 1, color);
        display_fill_rect(x + dx, y + h - 1 - dy, span, 1, color);
    }
}

void display_round_rect(int x, int y, int w, int h, int radius, uint16_t fill,
                        uint16_t border)
{
    if (!s_ready || w <= 0 || h <= 0) {
        return;
    }
    if (radius < 0) {
        radius = 0;
    }
    if (radius > w / 2) {
        radius = w / 2;
    }
    if (radius > h / 2) {
        radius = h / 2;
    }

    if (border != fill) {
        round_fill(x, y, w, h, radius, border);
        if (w > 2 && h > 2) {
            round_fill(x + 1, y + 1, w - 2, h - 2, radius > 0 ? radius - 1 : 0,
                       fill);
        }
    } else {
        round_fill(x, y, w, h, radius, fill);
    }
}

void display_disc(int cx, int cy, int radius, uint16_t color)
{
    if (!s_ready || radius <= 0) {
        return;
    }
    for (int dy = -radius; dy <= radius; dy++) {
        int dx = (int)(sqrtf((float)(radius * radius - dy * dy)) + 0.5f);
        display_fill_rect(cx - dx, cy + dy, 2 * dx + 1, 1, color);
    }
}

void display_arc(int cx, int cy, int r_in, int r_out, float a0_deg,
                 float a1_deg, uint16_t color)
{
    if (!s_ready || r_out <= 0 || r_in < 0 || r_in >= r_out) {
        return;
    }
    const float mid = ((float)(r_in + r_out)) * 0.5f;
    const float thick = (float)(r_out - r_in);
    int steps = (int)(fabsf(a1_deg - a0_deg) * mid / 40.0f);
    if (steps < 8) {
        steps = 8;
    }
    if (steps > 120) {
        steps = 120;
    }
    const float d = 3.14159265f / 180.0f;
    int side = (int)(thick * 0.5f + 0.5f);
    if (side < 1) {
        side = 1;
    }
    for (int i = 0; i <= steps; i++) {
        float a = (a0_deg + (a1_deg - a0_deg) * (float)i / (float)steps) * d;
        int px = cx + (int)(mid * cosf(a) + 0.5f);
        int py = cy - (int)(mid * sinf(a) + 0.5f);
        display_fill_rect(px - side, py - side, side * 2, side * 2, color);
    }
}

/* --- charts ------------------------------------------------------------- */

void display_sparkline(int x, int y, int w, int h, const uint16_t *values,
                       int count, uint16_t max_value, uint16_t line,
                       uint16_t fill, uint16_t bg, uint16_t grid)
{
    if (!s_ready || values == NULL || count <= 0 || w <= 0 || h <= 0) {
        return;
    }
    if (x < 0 || y < 0 || x + w > DISPLAY_W || y + h > DISPLAY_H) {
        return;
    }
    if (max_value == 0) {
        max_value = 1;
    }

    int line_r = ((line >> 11) & 0x1F) << 1;
    int line_g = ((line >> 5) & 0x3F);
    int line_b = (line & 0x1F) << 1;
    int fill_r = ((fill >> 11) & 0x1F) << 1;
    int fill_g = ((fill >> 5) & 0x3F);
    int fill_b = (fill & 0x1F) << 1;
    int bg_r = ((bg >> 11) & 0x1F) << 1;
    int bg_g = ((bg >> 5) & 0x3F);
    int bg_b = (bg & 0x1F) << 1;
    int grid_r = ((grid >> 11) & 0x1F) << 1;
    int grid_g = ((grid >> 5) & 0x3F);
    int grid_b = (grid & 0x1F) << 1;

    set_window(x, y, x + w - 1, y + h - 1);

    const size_t total = (size_t)w * (size_t)h;
    size_t done = 0;
    while (done < total) {
        size_t n = total - done;
        if (n > CHUNK_PIXELS) {
            n = CHUNK_PIXELS;
        }
        uint8_t *dst = s_chunk;
        for (size_t i = 0; i < n; i++) {
            size_t idx = done + i;
            int row = (int)(idx / (size_t)w);
            int col = (int)(idx % (size_t)w);

            int vi = col * count / w;
            if (vi >= count) {
                vi = count - 1;
            }
            int value = values[vi];
            if (value > max_value) {
                value = max_value;
            }
            int curve = h - 1 - (int)((uint32_t)value * (uint32_t)(h - 1) /
                                      max_value);

            int r = bg_r, g = bg_g, b = bg_b;

            if (row >= curve) {
                /* Vertical gradient: 32% at the top of the area, 0 at the
                 * baseline. */
                int a = (40 * (h - 1 - row)) / (h > 1 ? h - 1 : 1);
                r = bg_r + (fill_r - bg_r) * a / 64;
                g = bg_g + (fill_g - bg_g) * a / 64;
                b = bg_b + (fill_b - bg_b) * a / 64;
            }

            bool grid_row =
                ((row == 0 || row == h / 2) && ((col / 4) % 2 == 0)) ||
                row == h - 1;
            if (grid_row) {
                r = grid_r;
                g = grid_g;
                b = grid_b;
            }

            /* Connect steep segments between neighbouring columns. */
            int prev_vi = (col > 0 ? col - 1 : 0) * count / w;
            if (prev_vi >= count) {
                prev_vi = count - 1;
            }
            int pv = values[prev_vi];
            if (pv > max_value) {
                pv = max_value;
            }
            int prev_curve = h - 1 -
                             (int)((uint32_t)pv * (uint32_t)(h - 1) /
                                   max_value);
            int lo = curve < prev_curve ? curve : prev_curve;
            int hi = curve > prev_curve ? curve : prev_curve;
            if (row >= lo - 1 && row <= hi + 1) {
                r = line_r;
                g = line_g;
                b = line_b;
            }

            dst[0] = (uint8_t)((r << 2) | (r >> 4));
            dst[1] = (uint8_t)((g << 2) | (g >> 4));
            dst[2] = (uint8_t)((b << 2) | (b >> 4));
            dst += 3;
        }
        data(s_chunk, n * 3);
        done += n;
    }
}

void display_bitmap_1bpp(int x, int y, int w, int h, const uint8_t *bits,
                         int stride, uint16_t fg, uint16_t bg)
{
    if (!s_ready || bits == NULL || w <= 0 || h <= 0 || stride <= 0) {
        return;
    }
    if (x < 0 || y < 0 || x + w > DISPLAY_W || y + h > DISPLAY_H) {
        return;
    }

    int fg_r = ((fg >> 11) & 0x1F) << 1;
    int fg_g = ((fg >> 5) & 0x3F);
    int fg_b = (fg & 0x1F) << 1;
    int bg_r = ((bg >> 11) & 0x1F) << 1;
    int bg_g = ((bg >> 5) & 0x3F);
    int bg_b = (bg & 0x1F) << 1;

    set_window(x, y, x + w - 1, y + h - 1);

    const size_t total = (size_t)w * (size_t)h;
    size_t done = 0;
    while (done < total) {
        size_t n = total - done;
        if (n > CHUNK_PIXELS) {
            n = CHUNK_PIXELS;
        }
        uint8_t *dst = s_chunk;
        for (size_t i = 0; i < n; i++) {
            size_t idx = done + i;
            int row = (int)(idx / (size_t)w);
            int col = (int)(idx % (size_t)w);
            uint8_t byte = bits[(size_t)row * stride + col / 8];
            bool on = (byte & (0x80u >> (col & 7))) != 0;
            int r = on ? fg_r : bg_r;
            int g = on ? fg_g : bg_g;
            int b = on ? fg_b : bg_b;
            dst[0] = (uint8_t)((r << 2) | (r >> 4));
            dst[1] = (uint8_t)((g << 2) | (g >> 4));
            dst[2] = (uint8_t)((b << 2) | (b >> 4));
            dst += 3;
        }
        data(s_chunk, n * 3);
        done += n;
    }
}

/* --- text --------------------------------------------------------------- */

static uint32_t next_codepoint(const char **sp)
{
    const unsigned char *s = (const unsigned char *)*sp;
    uint32_t cp;
    if (*s == 0) {
        return 0;
    }
    if (*s < 0x80) {
        cp = *s;
        *sp += 1;
    } else if ((*s & 0xE0) == 0xC0 && s[1]) {
        cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        *sp += 2;
    } else if ((*s & 0xF0) == 0xE0 && s[1] && s[2]) {
        cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) |
             (s[2] & 0x3F);
        *sp += 3;
    } else if ((*s & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) {
        cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
             ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *sp += 4;
    } else {
        cp = '?';
        *sp += 1;
    }
    return cp;
}

static int glyph_index(const fabric_font_t *font, uint32_t cp)
{
    if (font == NULL || font->count == 0) {
        return -1;
    }
    int lo = 0;
    int hi = (int)font->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint16_t v = font->codepoints[mid];
        if (v == cp) {
            return mid;
        }
        if (v < cp) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

int display_text_width(const char *utf8, const fabric_font_t *font)
{
    if (font == NULL || utf8 == NULL) {
        return 0;
    }
    int w = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = next_codepoint(&p);
        int idx = glyph_index(font, cp);
        if (idx < 0) {
            idx = glyph_index(font, '?');
        }
        if (idx >= 0) {
            w += font->widths[idx];
        }
    }
    return w;
}

int display_text(int x, int y, const char *utf8, const fabric_font_t *font,
                 uint16_t fg, uint16_t bg)
{
    if (!s_ready || font == NULL || utf8 == NULL) {
        return 0;
    }

    /* Resolve glyphs once; every row reuses the same references. */
    const uint8_t *glyph_bmp[64];
    uint8_t glyph_w[64];
    int n = 0;
    int w = 0;
    const char *p = utf8;
    while (*p && n < 64) {
        uint32_t cp = next_codepoint(&p);
        int idx = glyph_index(font, cp);
        if (idx < 0) {
            idx = glyph_index(font, '?');
        }
        if (idx < 0) {
            break;
        }
        glyph_bmp[n] = font->bitmap + font->offsets[idx];
        glyph_w[n] = font->widths[idx];
        w += glyph_w[n];
        n++;
    }
    if (n == 0) {
        return 0;
    }

    const int h = font->height;
    if (x < 0 || y < 0 || x + w > DISPLAY_W || y + h > DISPLAY_H) {
        /* Simple clipping: only draw fully visible blocks. */
        return 0;
    }

    /* 6-bit components for alpha blending. */
    int fg_r = ((fg >> 11) & 0x1F) << 1;
    int fg_g = ((fg >> 5) & 0x3F);
    int fg_b = (fg & 0x1F) << 1;
    int bg_r = ((bg >> 11) & 0x1F) << 1;
    int bg_g = ((bg >> 5) & 0x3F);
    int bg_b = (bg & 0x1F) << 1;

    set_window(x, y, x + w - 1, y + h - 1);

    for (int row = 0; row < h; row++) {
        uint8_t *dst = s_chunk;
        for (int g = 0; g < n; g++) {
            int col_w = glyph_w[g];
            const uint8_t *bmp =
                glyph_bmp[g] + (size_t)row * ((col_w + 1) / 2);
            for (int col = 0; col < col_w; col++) {
                uint8_t byte = bmp[col / 2];
                int a = (col & 1) ? (byte & 0x0F) : (byte >> 4);
                int r = bg_r + (fg_r - bg_r) * a / 15;
                int gg = bg_g + (fg_g - bg_g) * a / 15;
                int b = bg_b + (fg_b - bg_b) * a / 15;
                dst[0] = (uint8_t)((r << 2) | (r >> 4));
                dst[1] = (uint8_t)((gg << 2) | (gg >> 4));
                dst[2] = (uint8_t)((b << 2) | (b >> 4));
                dst += 3;
            }
        }
        /* The chunk holds exactly one text row (w <= DISPLAY_W). */
        data(s_chunk, (size_t)w * 3);
    }

    return w;
}

int display_text_centered(int cx, int y, const char *utf8,
                          const fabric_font_t *font, uint16_t fg, uint16_t bg)
{
    int w = display_text_width(utf8, font);
    return display_text(cx - w / 2, y, utf8, font, fg, bg);
}

/* --- graph -------------------------------------------------------------- */

void display_graph(int x, int y, int w, int h, const uint16_t *values,
                   int count, uint16_t max_value, uint16_t fg, uint16_t bg)
{
    if (!s_ready || values == NULL || count <= 0 || w <= 0 || h <= 0) {
        return;
    }
    if (x < 0 || y < 0 || x + w > DISPLAY_W || y + h > DISPLAY_H) {
        return;
    }
    if (max_value == 0) {
        max_value = 1;
    }

    int fg_r = ((fg >> 11) & 0x1F) << 1;
    int fg_g = ((fg >> 5) & 0x3F);
    int fg_b = (fg & 0x1F) << 1;
    int bg_r = ((bg >> 11) & 0x1F) << 1;
    int bg_g = ((bg >> 5) & 0x3F);
    int bg_b = (bg & 0x1F) << 1;

    set_window(x, y, x + w - 1, y + h - 1);

    const size_t total = (size_t)w * (size_t)h;
    size_t done = 0;
    while (done < total) {
        size_t n = total - done;
        if (n > CHUNK_PIXELS) {
            n = CHUNK_PIXELS;
        }
        uint8_t *dst = s_chunk;
        for (size_t i = 0; i < n; i++) {
            size_t idx = done + i;
            int row = (int)(idx / (size_t)w);
            int col = (int)(idx % (size_t)w);
            int vi = col * count / w;
            if (vi >= count) {
                vi = count - 1;
            }
            int value = values[vi];
            if (value > max_value) {
                value = max_value;
            }
            int bar_h = (int)((uint32_t)value * (uint32_t)h / max_value);
            bool on = (h - 1 - row) < bar_h;
            if (on) {
                dst[0] = (uint8_t)((fg_r << 2) | (fg_r >> 4));
                dst[1] = (uint8_t)((fg_g << 2) | (fg_g >> 4));
                dst[2] = (uint8_t)((fg_b << 2) | (fg_b >> 4));
            } else {
                dst[0] = (uint8_t)((bg_r << 2) | (bg_r >> 4));
                dst[1] = (uint8_t)((bg_g << 2) | (bg_g >> 4));
                dst[2] = (uint8_t)((bg_b << 2) | (bg_b >> 4));
            }
            dst += 3;
        }
        data(s_chunk, n * 3);
        done += n;
    }
}
