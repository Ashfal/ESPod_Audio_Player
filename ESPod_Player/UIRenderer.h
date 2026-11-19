#ifndef UI_RENDERER_H
#define UI_RENDERER_H

#include <Arduino.h>
#include "Config.h"

// Thread-safe: may be called from any task. The panel/backlight change is
// applied by UITask (the only task allowed to touch LVGL and the display).
void setDisplayPower(bool turnOn);

void UITask(void *pvParameters);

#endif
