SET(SOURCES components/ui_comp_button2.c
    components/ui_comp.c
    screens/ui_Screen1.c
    screens/ui_Settings.c
    ui.c
    components/ui_comp_hook.c
    ui_helpers.c)

add_library(ui ${SOURCES})
