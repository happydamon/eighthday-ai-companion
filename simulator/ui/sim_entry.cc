#include "sim_entry.h"

#include <lvgl.h>

#include "ui_manager.h"

namespace {

lv_obj_t* g_chip = nullptr;

void OnClicked(lv_event_t*) { UiManager::GetInstance().ShowPage("simctl"); }

}  // namespace

void CreateSimEntry() {
    if (g_chip != nullptr && lv_obj_is_valid(g_chip)) {
        return;
    }
    lv_obj_t* top = lv_layer_top();
    g_chip = lv_obj_create(top);
    lv_obj_remove_style_all(g_chip);
    lv_obj_set_size(g_chip, 56, 28);
    lv_obj_set_style_radius(g_chip, 10, 0);
    lv_obj_set_style_bg_color(g_chip, lv_color_hex(0x6CF7B5), 0);
    lv_obj_set_style_bg_opa(g_chip, 40, 0);
    lv_obj_set_style_border_width(g_chip, 1, 0);
    lv_obj_set_style_border_color(g_chip, lv_color_hex(0x6CF7B5), 0);
    lv_obj_set_style_border_opa(g_chip, 90, 0);
    lv_obj_add_flag(g_chip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(g_chip, LV_ALIGN_BOTTOM_RIGHT, -10, -10);
    lv_obj_add_event_cb(g_chip, OnClicked, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* label = lv_label_create(g_chip);
    lv_label_set_text(label, "SIM");
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0x6CF7B5), 0);
    lv_obj_center(label);
}

void SetSimEntryVisible(bool visible) {
    if (g_chip == nullptr || !lv_obj_is_valid(g_chip)) {
        return;
    }
    if (visible) {
        lv_obj_clear_flag(g_chip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_chip);
    } else {
        lv_obj_add_flag(g_chip, LV_OBJ_FLAG_HIDDEN);
    }
}
