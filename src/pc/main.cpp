#include <lvgl.h>
#include "ui/ui.h"

int main()
{
    lv_init();

    lv_display_t* display =
        lv_sdl_window_create(480, 320);

    if(display == nullptr) {
        return 1;
    }

    lv_sdl_mouse_create();

    ui_init();

    while(true) {
        lv_timer_handler();
        lv_delay_ms(5);
    }

    return 0;
}