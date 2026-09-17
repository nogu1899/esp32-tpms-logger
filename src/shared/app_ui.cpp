#include <lvgl.h>
#include "app_ui.h"

static lv_obj_t* status_label = nullptr;

static void button_clicked(lv_event_t* e)
{
    if(lv_event_get_code(e) == LV_EVENT_CLICKED) {
        lv_label_set_text(status_label, "Button clicked!");
    }
}

void app_ui_create()
{
    status_label = lv_label_create(lv_screen_active());

    lv_label_set_text(
        status_label,
        "TPMS Logger\nShared LVGL UI"
    );

    lv_obj_align(
        status_label,
        LV_ALIGN_TOP_MID,
        0,
        30
    );


    lv_obj_t* button =
        lv_button_create(lv_screen_active());

    lv_obj_set_size(button, 180, 60);

    lv_obj_center(button);

    lv_obj_add_event_cb(
        button,
        button_clicked,
        LV_EVENT_CLICKED,
        nullptr
    );


    lv_obj_t* button_label =
        lv_label_create(button);

    lv_label_set_text(
        button_label,
        "TPMS TEST"
    );

    lv_obj_center(button_label);
}