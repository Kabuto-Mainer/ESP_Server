#pragma once
#include <stdint.h>

const uint16_t *fake_display_fb(void);
int fake_display_save_ppm(const char *path);
