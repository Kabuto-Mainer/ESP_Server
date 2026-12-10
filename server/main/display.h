#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "font.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DISPLAY_W 480
#define DISPLAY_H 320

/* ILI9488 on SPI2 with the wiring from server/resources.md. */
void display_init(void);

/* 0..100 */
void display_backlight(uint8_t percent);

void display_fill_rect(int x, int y, int w, int h, uint16_t color);
void display_frame_rect(int x, int y, int w, int h, uint16_t color);
void display_hline(int x, int y, int w, uint16_t color);
void display_vline(int x, int y, int h, uint16_t color);
void display_clear(uint16_t color);

/* Draws UTF-8 text with an opaque background. Returns the advance in px. */
int display_text(int x, int y, const char *utf8, const fabric_font_t *font,
                 uint16_t fg, uint16_t bg);
int display_text_centered(int cx, int y, const char *utf8,
                          const fabric_font_t *font, uint16_t fg, uint16_t bg);
int display_text_width(const char *utf8, const fabric_font_t *font);

/* Draws a filled bar with a 0..1000 level. */
void display_bar(int x, int y, int w, int h, uint16_t level, uint16_t fg,
                 uint16_t bg);

/* Rounded rectangle with a 1 px border (border may equal fill). */
void display_round_rect(int x, int y, int w, int h, int radius, uint16_t fill,
                        uint16_t border);

/* Filled circle / ring segment (angles in degrees, 0 = +x, CCW). */
void display_disc(int cx, int cy, int radius, uint16_t color);
void display_arc(int cx, int cy, int r_in, int r_out, float a0_deg,
                 float a1_deg, uint16_t color);

/* Filled line chart with an optional dashed grid and a gradient fill under
 * the curve. Renders the whole area in one SPI transaction burst. */
void display_sparkline(int x, int y, int w, int h, const uint16_t *values,
                       int count, uint16_t max_value, uint16_t line,
                       uint16_t fill, uint16_t bg, uint16_t grid);

/* 1 bit per pixel bitmap, MSB first, rows padded to *stride* bytes. */
void display_bitmap_1bpp(int x, int y, int w, int h, const uint8_t *bits,
                         int stride, uint16_t fg, uint16_t bg);

/* Sparkline of the last *count* samples (oldest first). */
void display_graph(int x, int y, int w, int h, const uint16_t *values,
                   int count, uint16_t max_value, uint16_t fg, uint16_t bg);

/* Convert 8-bit RGB to the panel's RGB565. */
uint16_t display_rgb(uint8_t r, uint8_t g, uint8_t b);

#ifdef __cplusplus
}
#endif
