#include "mod_ui.h"
#include "mod_input.h"
#include "mod_audio.h"
#include "mod_storage.h"
#include "mod_settings.h"
#include "mod_sensor.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "lcd.h"
#include "xl9555.h"
#include "esp_rtc.h"
#include "ap3216c.h"
#include "mod_net.h"
#include "mod_ble.h"
#include "mod_usb.h"
#include "mod_uac.h"
#include "mod_photo.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "lvgl.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"

LV_FONT_DECLARE(lv_font_montserrat_18);

#define UI_TAG              "mod_ui"
#define UI_SCR_W            320
#define UI_SCR_H            240
#define UI_STATUS_H         28
#define UI_CONTENT_H        (UI_SCR_H - UI_STATUS_H)
#define UI_LINE_H           34

typedef enum
{
    PAGE_MENU = 0,
    PAGE_MUSIC,
    PAGE_PLAYER,
    PAGE_RECORDER,
    PAGE_RECLIST,
    PAGE_SETTINGS,
    PAGE_PHOTO,
    PAGE_NET,
    PAGE_USB,
    PAGE_ABOUT,
} ui_page_t;

typedef enum
{
    PLAY_SRC_NONE = 0,
    PLAY_SRC_MUSIC,
    PLAY_SRC_RECORD,
} play_src_t;

static lv_obj_t *s_scr = NULL;
static lv_obj_t *s_status = NULL;
static lv_obj_t *s_content = NULL;
static lv_obj_t *s_title_label = NULL;
static lv_obj_t *s_time_label = NULL;
static lv_obj_t *s_vol_label = NULL;

static ui_page_t s_page = PAGE_MENU;
static int s_menu_sel = 0;
static int s_music_sel = 0;
static int s_rec_sel = 0;
static int s_set_sel = 0;

static mod_file_t s_music[MOD_FILE_MAX_NUM];
static int s_music_num = 0;
static mod_file_t s_rec[MOD_FILE_MAX_NUM];
static int s_rec_num = 0;

static mod_file_t s_photo_files[32];
static int s_photo_count = 0;
static int s_photo_sel = 0;
static bool s_photo_viewing = false;

static int s_play_index = -1;
static play_src_t s_play_src = PLAY_SRC_NONE;
static char s_playing_name[MOD_FILE_NAME_LEN] = {0};

/* 播放页控件 */
static lv_obj_t *s_player_title = NULL;
static lv_obj_t *s_player_time = NULL;
static lv_obj_t *s_player_state = NULL;
static lv_obj_t *s_player_bar = NULL;

/* 录音页控件 */
static lv_obj_t *s_rec_time = NULL;
static lv_obj_t *s_rec_state = NULL;
static lv_obj_t *s_rec_file = NULL;

/* 列表控件 */
static lv_obj_t *s_active_list = NULL;
static int *s_active_sel = NULL;

static bool s_settings_dirty = false;

static void ui_render_page(void);

typedef struct
{
    mod_ui_rc_t cmd;
    char        name[MOD_FILE_NAME_LEN];
} ui_rc_msg_t;

static QueueHandle_t s_rc_queue = NULL;

/* ------------------------------------------------------------------ */
/* 颜色与主题                                                          */
/* ------------------------------------------------------------------ */

static lv_color_t col_bg(void)
{
    return mod_settings_get()->theme ? lv_color_hex(0xF2F4F7) : lv_color_hex(0x10141A);
}

static lv_color_t col_card(void)
{
    return mod_settings_get()->theme ? lv_color_hex(0xFFFFFF) : lv_color_hex(0x1B2029);
}

static lv_color_t col_text(void)
{
    return mod_settings_get()->theme ? lv_color_hex(0x20242B) : lv_color_hex(0xE8ECF1);
}

static lv_color_t col_dim(void)
{
    return mod_settings_get()->theme ? lv_color_hex(0x6B7280) : lv_color_hex(0x8B95A5);
}

static lv_color_t col_accent(void)
{
    return lv_color_hex(0x2F80ED);
}

static void ui_set_font(lv_obj_t *obj)
{
    lv_obj_set_style_text_font(obj, &lv_font_montserrat_18, LV_PART_MAIN | LV_STATE_DEFAULT);
}

static void ui_safe_text(char *dst, size_t dst_len, const char *src)
{
    size_t i = 0;

    if (src != NULL)
    {
        for (; src[i] != '\0' && i + 1 < dst_len; i++)
        {
            unsigned char c = (unsigned char)src[i];
            dst[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
        }
    }

    dst[i] = '\0';
}

static lv_obj_t *ui_label_create(lv_obj_t *parent, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);

    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, col_text(), LV_PART_MAIN | LV_STATE_DEFAULT);
    ui_set_font(label);

    return label;
}

static void ui_style_card(lv_obj_t *obj)
{
    lv_obj_set_style_bg_color(obj, col_card(), LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(obj, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_radius(obj, 8, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_pad_all(obj, 8, LV_PART_MAIN | LV_STATE_DEFAULT);
}

/* ------------------------------------------------------------------ */
/* 显示与输入                                                          */
/* ------------------------------------------------------------------ */

static void ui_disp_flush(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    uint16_t *buf = (uint16_t *)color_p;

    lcd_color_fill(area->x1, area->y1, area->x2, area->y2, buf);
    lv_disp_flush_ready(drv);
}

static void ui_tick_cb(void *arg)
{
    lv_tick_inc(1);
}

static void ui_disp_init(void)
{
    void *buf1 = heap_caps_malloc(UI_SCR_W * 40 * sizeof(lv_color_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (buf1 == NULL)
    {
        buf1 = malloc(UI_SCR_W * 40 * sizeof(lv_color_t));
    }

    static lv_disp_draw_buf_t draw_buf;
    lv_disp_draw_buf_init(&draw_buf, buf1, NULL, UI_SCR_W * 40);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = UI_SCR_W;
    disp_drv.ver_res = UI_SCR_H;
    disp_drv.flush_cb = ui_disp_flush;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);
}

/* ------------------------------------------------------------------ */
/* 状态栏                                                              */
/* ------------------------------------------------------------------ */

/* 状态栏文本/主题缓存：只在内容真正变化时才刷控件，
 * 否则每 500ms 重设一次会让整条状态栏反复重绘（SPI 屏看着就是闪烁） */
static int  s_status_theme = -1;
static char s_status_title[24] = {0};
static char s_status_time[8] = {0};
static char s_status_vol[8] = {0};

static void ui_status_refresh(void)
{
    if (s_status == NULL)
    {
        return;
    }

    char buf[24];
    uint8_t theme = mod_settings_get()->theme;

    if (s_status_theme != (int)theme)
    {
        s_status_theme = (int)theme;
        lv_obj_set_style_bg_color(s_status, col_card(), LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(s_title_label, col_text(), LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(s_time_label, col_dim(), LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(s_vol_label, col_dim(), LV_PART_MAIN | LV_STATE_DEFAULT);
    }

    rtc_get_time();
    snprintf(buf, sizeof(buf), "%02d:%02d", calendar.hour, calendar.min);

    if (strcmp(buf, s_status_time) != 0)
    {
        memcpy(s_status_time, buf, sizeof(s_status_time));
        lv_label_set_text(s_time_label, buf);
    }

    snprintf(buf, sizeof(buf), "V%d", mod_audio_volume());

    if (strcmp(buf, s_status_vol) != 0)
    {
        memcpy(s_status_vol, buf, sizeof(s_status_vol));
        lv_label_set_text(s_vol_label, buf);
    }

    const char *title = "";

    switch (s_page)
    {
        case PAGE_MENU:     title = "Music Player"; break;
        case PAGE_MUSIC:    title = "Music"; break;
        case PAGE_PLAYER:   title = "Now Playing"; break;
        case PAGE_RECORDER: title = "Recorder"; break;
        case PAGE_RECLIST:  title = "Recordings"; break;
        case PAGE_SETTINGS: title = "Settings"; break;
        case PAGE_PHOTO:    title = "Photos"; break;
        case PAGE_NET:      title = "Wireless"; break;
        case PAGE_USB:      title = "USB Mode"; break;
        case PAGE_ABOUT:    title = "About"; break;
    }

    if (strcmp(title, s_status_title) != 0)
    {
        snprintf(s_status_title, sizeof(s_status_title), "%s", title);
        lv_label_set_text(s_title_label, title);
    }
}

static void ui_status_create(void)
{
    s_status = lv_obj_create(s_scr);
    lv_obj_set_size(s_status, UI_SCR_W, UI_STATUS_H);
    lv_obj_set_pos(s_status, 0, 0);
    lv_obj_set_style_radius(s_status, 0, 0);
    lv_obj_set_style_border_width(s_status, 0, 0);
    lv_obj_set_style_pad_left(s_status, 8, 0);
    lv_obj_set_style_pad_right(s_status, 8, 0);
    lv_obj_set_style_pad_top(s_status, 4, 0);
    lv_obj_set_style_pad_bottom(s_status, 0, 0);
    lv_obj_set_style_bg_color(s_status, col_card(), 0);
    lv_obj_set_style_bg_opa(s_status, LV_OPA_COVER, 0);

    s_title_label = ui_label_create(s_status, "");
    lv_obj_align(s_title_label, LV_ALIGN_LEFT_MID, 0, 0);

    /* 时间/音量都用固定宽度 + 右对齐 + 固定间距，避免文字宽度变化后互相压住；
     * 长文本模式用 CLIP，宽度不够时裁剪而不是折成两行 */
    s_time_label = ui_label_create(s_status, "00:00");
    lv_label_set_long_mode(s_time_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_time_label, 54);
    lv_obj_set_style_text_align(s_time_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_time_label, LV_ALIGN_RIGHT_MID, 0, 0);

    s_vol_label = ui_label_create(s_status, "");
    lv_label_set_long_mode(s_vol_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(s_vol_label, 44);
    lv_obj_set_style_text_align(s_vol_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_vol_label, LV_ALIGN_RIGHT_MID, -66, 0);

    /* 控件重建后让下一次刷新重新写入文本 */
    s_status_theme = -1;
    s_status_title[0] = '\0';
    s_status_time[0] = '\0';
    s_status_vol[0] = '\0';

    s_content = lv_obj_create(s_scr);
    lv_obj_set_size(s_content, UI_SCR_W, UI_CONTENT_H);
    lv_obj_set_pos(s_content, 0, UI_STATUS_H);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_pad_all(s_content, 0, 0);
    lv_obj_clear_flag(s_content, LV_OBJ_FLAG_SCROLLABLE);
}

/* ------------------------------------------------------------------ */
/* 通用列表                                                            */
/* ------------------------------------------------------------------ */

static void list_highlight(lv_obj_t *list, int sel)
{
    uint32_t cnt = lv_obj_get_child_cnt(list);

    for (uint32_t i = 0; i < cnt; i++)
    {
        lv_obj_t *child = lv_obj_get_child(list, i);

        if ((int)i == sel)
        {
            lv_obj_set_style_bg_color(child, col_accent(), 0);
            lv_obj_set_style_bg_opa(child, LV_OPA_COVER, 0);
            lv_obj_scroll_to_view(child, LV_ANIM_ON);
        }
        else
        {
            lv_obj_set_style_bg_opa(child, LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_color(child, col_card(), 0);
        }

        lv_obj_set_style_text_color(child, col_text(), 0);
    }
}

static lv_obj_t *ui_list_create(void)
{
    lv_obj_t *list = lv_list_create(s_content);

    lv_obj_set_size(list, UI_SCR_W, UI_CONTENT_H);
    lv_obj_set_pos(list, 0, 0);
    lv_obj_set_style_bg_color(list, col_bg(), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 2, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    return list;
}

static lv_obj_t *ui_list_add_row(lv_obj_t *list, const char *text)
{
    lv_obj_t *btn = lv_list_add_btn(list, NULL, text);

    lv_obj_set_height(btn, UI_LINE_H);
    lv_obj_set_style_radius(btn, 6, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(btn, col_text(), 0);
    ui_set_font(btn);

    return btn;
}

static void ui_hint_line(const char *text)
{
    lv_obj_t *label = ui_label_create(s_content, text);

    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, col_dim(), 0);
    lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, -4);
}

/* ------------------------------------------------------------------ */
/* 页面：主菜单                                                        */
/* ------------------------------------------------------------------ */

static const char *s_menu_items[] = {
    "Music Player",
    "Recorder",
    "Photos / Camera",
    "USB Mode",
    "Wireless",
    "Settings",
    "About",
};

static void page_menu_build(void)
{
    lv_obj_t *list = ui_list_create();

    for (int i = 0; i < (int)(sizeof(s_menu_items) / sizeof(s_menu_items[0])); i++)
    {
        ui_list_add_row(list, s_menu_items[i]);
    }

    s_active_list = list;
    s_active_sel = &s_menu_sel;
    list_highlight(list, s_menu_sel);
    ui_hint_line("UP/DOWN Select   OK Enter   BOOT Play");
}

/* ------------------------------------------------------------------ */
/* 页面：音乐库                                                        */
/* ------------------------------------------------------------------ */

static void music_rescan(void)
{
    s_music_num = mod_storage_scan_music(s_music, MOD_FILE_MAX_NUM);

    if (s_music_sel >= s_music_num)
    {
        s_music_sel = s_music_num > 0 ? s_music_num - 1 : 0;
    }
}

static void page_music_build(void)
{
    music_rescan();

    lv_obj_t *list = ui_list_create();

    if (s_music_num == 0)
    {
        ui_list_add_row(list, "SD card /music is empty");
        ui_hint_line("Put .wav / .mp3 files into /music");
    }
    else
    {
        for (int i = 0; i < s_music_num; i++)
        {
            char disp[MOD_FILE_NAME_LEN];
            ui_safe_text(disp, sizeof(disp), s_music[i].name);
            ui_list_add_row(list, disp);
        }

        ui_hint_line("UP/DOWN Select   OK Play   BACK Return");
    }

    s_active_list = list;
    s_active_sel = &s_music_sel;
    list_highlight(list, s_music_sel);
}

/* ------------------------------------------------------------------ */
/* 页面：播放器                                                        */
/* ------------------------------------------------------------------ */

static void player_refresh(void)
{
    if (s_player_title == NULL)
    {
        return;
    }

    lv_label_set_text(s_player_title, s_playing_name[0] ? s_playing_name : "Nothing playing");

    uint32_t pos = mod_audio_pos_sec();
    uint32_t total = mod_audio_total_sec();

    if (total > 0)
    {
        lv_bar_set_value(s_player_bar, (int32_t)(pos * 100 / total), LV_ANIM_OFF);
        lv_label_set_text_fmt(s_player_time, "%02lu:%02lu / %02lu:%02lu",
                              (unsigned long)(pos / 60), (unsigned long)(pos % 60),
                              (unsigned long)(total / 60), (unsigned long)(total % 60));
    }
    else
    {
        lv_bar_set_value(s_player_bar, 0, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_player_time, "%02lu:%02lu",
                              (unsigned long)(pos / 60), (unsigned long)(pos % 60));
    }

    switch (mod_audio_state())
    {
        case MOD_AUDIO_PLAYING:   lv_label_set_text(s_player_state, "Playing"); break;
        case MOD_AUDIO_PAUSED:    lv_label_set_text(s_player_state, "Paused"); break;
        case MOD_AUDIO_RECORDING: lv_label_set_text(s_player_state, "Recording"); break;
        default:                  lv_label_set_text(s_player_state, "Stopped"); break;
    }
}

static void page_player_build(void)
{
    lv_obj_t *art = lv_obj_create(s_content);
    lv_obj_set_size(art, 120, 120);
    lv_obj_set_pos(art, 8, 12);
    lv_obj_set_style_radius(art, 10, 0);
    lv_obj_set_style_border_width(art, 0, 0);
    lv_obj_set_style_bg_color(art, lv_color_hex(0x2F80ED), 0);
    lv_obj_set_style_bg_grad_color(art, lv_color_hex(0x6A11CB), 0);
    lv_obj_set_style_bg_grad_dir(art, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(art, LV_OPA_COVER, 0);

    lv_obj_t *art_label = ui_label_create(art, "MUSIC");
    lv_label_set_text(art_label, "MUSIC");
    lv_obj_set_style_text_color(art_label, lv_color_white(), 0);
    lv_obj_center(art_label);

    s_player_title = ui_label_create(s_content, "");
    lv_obj_set_width(s_player_title, 176);
    lv_label_set_long_mode(s_player_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_pos(s_player_title, 136, 14);

    s_player_state = ui_label_create(s_content, "");
    lv_obj_set_pos(s_player_state, 136, 40);
    lv_obj_set_style_text_color(s_player_state, col_accent(), 0);

    s_player_bar = lv_bar_create(s_content);
    lv_obj_set_size(s_player_bar, 176, 10);
    lv_obj_set_pos(s_player_bar, 136, 72);
    lv_bar_set_range(s_player_bar, 0, 100);
    lv_obj_set_style_bg_color(s_player_bar, col_card(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_player_bar, col_accent(), LV_PART_INDICATOR);

    s_player_time = ui_label_create(s_content, "");
    lv_obj_set_pos(s_player_time, 136, 88);
    lv_obj_set_style_text_color(s_player_time, col_dim(), 0);

    lv_obj_t *vol = ui_label_create(s_content, "");
    lv_label_set_text_fmt(vol, "Vol %d", mod_audio_volume());
    lv_obj_set_pos(vol, 136, 108);

    ui_hint_line("OK Play/Pause   UP/DOWN Track   Hold Vol");

    player_refresh();
}

/* ------------------------------------------------------------------ */
/* 页面：录音笔                                                        */
/* ------------------------------------------------------------------ */

static void recorder_refresh(void)
{
    if (s_rec_time == NULL)
    {
        return;
    }

    bool recording = (mod_audio_state() == MOD_AUDIO_RECORDING);

    if (recording)
    {
        uint32_t sec = mod_audio_record_sec();

        lv_label_set_text_fmt(s_rec_time, "%02lu:%02lu",
                              (unsigned long)(sec / 60), (unsigned long)(sec % 60));
        lv_label_set_text(s_rec_state, "● REC");
        lv_obj_set_style_text_color(s_rec_state, lv_color_hex(0xEB5757), 0);
        char disp[MOD_FILE_PATH_LEN];
        ui_safe_text(disp, sizeof(disp), mod_audio_current_path());
        lv_label_set_text(s_rec_file, disp);
    }
    else
    {
        lv_label_set_text(s_rec_time, "00:00");
        lv_label_set_text(s_rec_state, "Standby");
        lv_obj_set_style_text_color(s_rec_state, col_dim(), 0);
        char disp[MOD_FILE_PATH_LEN];
        ui_safe_text(disp, sizeof(disp), mod_audio_last_record_path());
        lv_label_set_text(s_rec_file, disp);
    }
}

static void page_recorder_build(void)
{
    lv_obj_t *card = lv_obj_create(s_content);
    lv_obj_set_size(card, UI_SCR_W - 16, 150);
    lv_obj_set_pos(card, 8, 8);
    ui_style_card(card);

    s_rec_state = ui_label_create(card, "");
    lv_obj_align(s_rec_state, LV_ALIGN_TOP_MID, 0, 0);

    s_rec_time = ui_label_create(card, "");
    lv_obj_set_style_text_font(s_rec_time, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_rec_time, col_text(), 0);
    lv_obj_align(s_rec_time, LV_ALIGN_CENTER, 0, 6);

    s_rec_file = ui_label_create(card, "");
    lv_obj_set_width(s_rec_file, UI_SCR_W - 40);
    lv_label_set_long_mode(s_rec_file, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_color(s_rec_file, col_dim(), 0);
    lv_obj_align(s_rec_file, LV_ALIGN_BOTTOM_MID, 0, 0);

    ui_hint_line("OK Start/Stop   BACK Return");

    recorder_refresh();
}

/* ------------------------------------------------------------------ */
/* 页面：录音列表                                                      */
/* ------------------------------------------------------------------ */

static void page_reclist_build(void)
{
    s_rec_num = mod_storage_scan_record(s_rec, MOD_FILE_MAX_NUM);

    if (s_rec_sel >= s_rec_num)
    {
        s_rec_sel = s_rec_num > 0 ? s_rec_num - 1 : 0;
    }

    lv_obj_t *list = ui_list_create();

    if (s_rec_num == 0)
    {
        ui_list_add_row(list, "No recordings yet");
        ui_hint_line("Go to Recorder to make one");
    }
    else
    {
        for (int i = 0; i < s_rec_num; i++)
        {
            char disp[MOD_FILE_NAME_LEN];
            ui_safe_text(disp, sizeof(disp), s_rec[i].name);
            ui_list_add_row(list, disp);
        }

        ui_hint_line("OK Play   Hold OK Delete   BACK Return");
    }

    s_active_list = list;
    s_active_sel = &s_rec_sel;
    list_highlight(list, s_rec_sel);
}

/* ------------------------------------------------------------------ */
/* 页面：设置                                                          */
/* ------------------------------------------------------------------ */

static void settings_toggle(int idx)
{
    mod_settings_t *cfg = mod_settings_get();

    switch (idx)
    {
        case 0:     /* 音量 */
            cfg->volume = (cfg->volume + 5) % 35;
            mod_audio_set_volume(cfg->volume);
            break;

        case 1:     /* 播放模式 */
            cfg->play_mode = (cfg->play_mode + 1) % 3;
            break;

        case 2:     /* 音频输出通道 */
            cfg->audio_out = (cfg->audio_out + 1) % 3;
            mod_audio_apply_output_route();
            break;

        case 3:     /* 主题 */
            cfg->theme = !cfg->theme;
            cfg->auto_theme = 0;
            break;

        case 4:     /* 自动主题 */
            cfg->auto_theme = !cfg->auto_theme;
            break;

        case 5:     /* 摇一摇切歌 */
            cfg->shake_next = !cfg->shake_next;
            break;

        case 6:     /* 按键提示音 */
            cfg->key_beep = !cfg->key_beep;
            break;

        case 7:     /* 恢复默认 */
            mod_settings_reset();
            mod_audio_set_volume(cfg->volume);
            mod_audio_apply_output_route();
            break;

        default:
            break;
    }

    mod_settings_save();
    s_settings_dirty = false;
}

static void page_settings_build(void)
{
    mod_settings_t *cfg = mod_settings_get();
    char buf[48];

    lv_obj_t *list = ui_list_create();

    snprintf(buf, sizeof(buf), "Volume           %d", cfg->volume);
    ui_list_add_row(list, buf);

    snprintf(buf, sizeof(buf), "Play Mode        %s", mod_settings_play_mode_name(cfg->play_mode));
    ui_list_add_row(list, buf);

    snprintf(buf, sizeof(buf), "Output           %s", mod_settings_audio_out_name(cfg->audio_out));
    ui_list_add_row(list, buf);

    snprintf(buf, sizeof(buf), "Theme            %s", cfg->theme ? "Light" : "Dark");
    ui_list_add_row(list, buf);

    snprintf(buf, sizeof(buf), "Auto Theme       %s", cfg->auto_theme ? "On" : "Off");
    ui_list_add_row(list, buf);

    snprintf(buf, sizeof(buf), "Shake Next       %s", cfg->shake_next ? "On" : "Off");
    ui_list_add_row(list, buf);

    snprintf(buf, sizeof(buf), "Key Beep         %s", cfg->key_beep ? "On" : "Off");
    ui_list_add_row(list, buf);

    ui_list_add_row(list, "Reset Defaults");

    s_active_list = list;
    s_active_sel = &s_set_sel;
    list_highlight(list, s_set_sel);
    ui_hint_line("UP/DOWN Select   OK Change   BACK Return");
}

/* ------------------------------------------------------------------ */
/* 页面：相册（M5 实现，先占位）                                       */
/* ------------------------------------------------------------------ */

static void photo_scan(void)
{
    static mod_file_t tmp[16];
    int n;

    s_photo_count = 0;

    n = mod_storage_scan_photo(tmp, 16);

    for (int i = 0; i < n && s_photo_count < (int)(sizeof(s_photo_files) / sizeof(s_photo_files[0])); i++)
    {
        const char *dot = strrchr(tmp[i].name, '.');

        if (dot != NULL && (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0))
        {
            s_photo_files[s_photo_count++] = tmp[i];
        }
    }

    n = mod_storage_scan_picture(tmp, 16);

    for (int i = 0; i < n && s_photo_count < (int)(sizeof(s_photo_files) / sizeof(s_photo_files[0])); i++)
    {
        const char *dot = strrchr(tmp[i].name, '.');

        if (dot != NULL && (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0))
        {
            s_photo_files[s_photo_count++] = tmp[i];
        }
    }

    /* FAT 目录按写入顺序返回，反转后最新拍的照片排在最前面 */
    for (int i = 0, j = s_photo_count - 1; i < j; i++, j--)
    {
        static mod_file_t swap;
        swap = s_photo_files[i];
        s_photo_files[i] = s_photo_files[j];
        s_photo_files[j] = swap;
    }
}

static void photo_view_step(int delta)
{
    if (s_photo_count <= 0)
    {
        return;
    }

    int idx = s_photo_sel - 1 + delta;

    if (idx < 0)
    {
        idx = s_photo_count - 1;
    }

    if (idx >= s_photo_count)
    {
        idx = 0;
    }

    s_photo_sel = idx + 1;

    if (mod_photo_display_jpg(s_photo_files[idx].path) != ESP_OK)
    {
        s_photo_viewing = false;
        ui_render_page();
    }
}

static void page_photo_build(void)
{
    photo_scan();

    if (s_photo_sel > s_photo_count)
    {
        s_photo_sel = 0;
    }

    lv_obj_t *list = ui_list_create();

    ui_list_add_row(list, "Take Photo");

    for (int i = 0; i < s_photo_count; i++)
    {
        char disp[MOD_FILE_NAME_LEN];
        ui_safe_text(disp, sizeof(disp), s_photo_files[i].name);
        ui_list_add_row(list, disp);
    }

    s_active_list = list;
    s_active_sel = &s_photo_sel;
    list_highlight(list, s_photo_sel);
    ui_hint_line("OK Shoot/View   UP/DOWN Select   BACK Return");
}

static void page_net_build(void)
{
    char buf[320];

    lv_obj_t *card = lv_obj_create(s_content);
    lv_obj_set_size(card, UI_SCR_W - 16, UI_CONTENT_H - 16);
    lv_obj_set_pos(card, 8, 8);
    ui_style_card(card);

    snprintf(buf, sizeof(buf),
             "WiFi: %s\nIP: %s\nAP: %s  Pass: 12345678\n"
             "Open: http://%s/\n\n"
             "BLE: %s\n"
             "Send over BLE UART:\n"
             "pp / next / prev / vol+ / vol- / rec",
             mod_net_sta_connected() ? "STA connected" : "SoftAP mode",
             mod_net_ip(),
             mod_net_ap_ssid(),
             mod_net_ip(),
             mod_ble_name());

    lv_obj_t *label = ui_label_create(card, buf);
    lv_obj_set_width(label, UI_SCR_W - 40);
    lv_obj_set_style_text_line_space(label, 3, 0);
}

static lv_obj_t *s_usb_status = NULL;
static int s_usb_mode_sel = 0;              /* 0=U盘 1=USB 声卡 */
static bool s_usb_running = false;          /* 已进入某种 USB 模式 */

static void usb_refresh_status(void)
{
    if (s_usb_status == NULL)
    {
        return;
    }

    if (s_usb_running && mod_uac_active())
    {
        lv_label_set_text_fmt(s_usb_status,
                              "USB Sound Card\n\n%s\n\nPlay audio on PC\n\nPress BACK to exit",
                              mod_uac_mounted() ? "Connected" : "Waiting for PC");
        return;
    }

    lv_label_set_text_fmt(s_usb_status,
                          "USB %s\n\nOpen the USB drive on PC\n\nPress BACK to exit\nand remount SD card",
                          mod_usb_mounted() ? "Connected" : "Waiting");
}

static void page_usb_build(void)
{
    s_usb_status = NULL;

    if (s_usb_running)
    {
        lv_obj_t *card = lv_obj_create(s_content);
        lv_obj_set_size(card, UI_SCR_W - 16, UI_CONTENT_H - 16);
        lv_obj_set_pos(card, 8, 8);
        ui_style_card(card);

        s_usb_status = ui_label_create(card, "");
        lv_obj_set_style_text_align(s_usb_status, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(s_usb_status);

        usb_refresh_status();
        return;
    }

    lv_obj_t *list = ui_list_create();
    ui_list_add_row(list, "U Disk (Mass Storage)");
    ui_list_add_row(list, "USB Sound Card");

    s_active_list = list;
    s_active_sel = &s_usb_mode_sel;
    list_highlight(list, s_usb_mode_sel);
    ui_hint_line("UP/DOWN Select   OK Enter   BACK Return");
}

static void page_about_build(void)
{
    lv_obj_t *card = lv_obj_create(s_content);
    lv_obj_set_size(card, UI_SCR_W - 16, UI_CONTENT_H - 16);
    lv_obj_set_pos(card, 8, 8);
    ui_style_card(card);

    lv_obj_t *label = ui_label_create(card,
                                      "ESP32-S3 Music Player\n"
                                      "Board: ALIENTEK DNESP32S3\n"
                                      "LCD: 2.4 inch SPI 320x240\n"
                                      "Audio: ES8388 + I2S\n"
                                      "Storage: TF card (FATFS)\n"
                                      "GUI: LVGL 8.3\n"
                                      "Keys: KEY0-3 + BOOT");
    lv_obj_set_style_text_line_space(label, 4, 0);
    lv_obj_center(label);
}

/* ------------------------------------------------------------------ */
/* 页面切换                                                            */
/* ------------------------------------------------------------------ */

static void ui_render_page(void)
{
    if (s_content == NULL)
    {
        return;
    }

    s_player_title = NULL;
    s_player_state = NULL;
    s_player_time = NULL;
    s_player_bar = NULL;
    s_rec_time = NULL;
    s_rec_state = NULL;
    s_rec_file = NULL;
    s_usb_status = NULL;
    s_active_list = NULL;
    s_active_sel = NULL;

    lv_obj_invalidate(s_scr);
    lv_obj_clean(s_content);

    switch (s_page)
    {
        case PAGE_MENU:     page_menu_build(); break;
        case PAGE_MUSIC:    page_music_build(); break;
        case PAGE_PLAYER:   page_player_build(); break;
        case PAGE_RECORDER: page_recorder_build(); break;
        case PAGE_RECLIST:  page_reclist_build(); break;
        case PAGE_SETTINGS: page_settings_build(); break;
        case PAGE_PHOTO:    page_photo_build(); break;
        case PAGE_NET:      page_net_build(); break;
        case PAGE_USB:      page_usb_build(); break;
        case PAGE_ABOUT:    page_about_build(); break;
        default:            break;
    }

    ui_status_refresh();
}

static void ui_goto(ui_page_t page)
{
    s_page = page;
    ui_render_page();
}

/* ------------------------------------------------------------------ */
/* 播放控制                                                            */
/* ------------------------------------------------------------------ */

static void ui_play_music_index(int index)
{
    music_rescan();

    if (index < 0 || index >= s_music_num)
    {
        return;
    }

    s_music_sel = index;
    s_play_index = index;
    s_play_src = PLAY_SRC_MUSIC;
    ui_safe_text(s_playing_name, sizeof(s_playing_name), s_music[index].name);
    mod_audio_play(s_music[index].path);
}

static void ui_play_record_index(int index)
{
    if (index < 0 || index >= s_rec_num)
    {
        return;
    }

    s_rec_sel = index;
    s_play_index = index;
    s_play_src = PLAY_SRC_RECORD;
    ui_safe_text(s_playing_name, sizeof(s_playing_name), s_rec[index].name);
    mod_audio_play(s_rec[index].path);
}

static void ui_play_next(int delta)
{
    int num = (s_play_src == PLAY_SRC_MUSIC) ? s_music_num : s_rec_num;

    if (num <= 0)
    {
        return;
    }

    int next = s_play_index + delta;

    if (mod_settings_get()->play_mode == MOD_PLAY_MODE_SHUFFLE)
    {
        next = (int)(esp_random() % (uint32_t)num);
    }
    else if (next < 0)
    {
        next = num - 1;
    }
    else if (next >= num)
    {
        next = 0;
    }

    if (s_play_src == PLAY_SRC_MUSIC)
    {
        ui_play_music_index(next);
    }
    else
    {
        ui_play_record_index(next);
    }

    if (s_page == PAGE_PLAYER)
    {
        ui_render_page();
    }
}

static void ui_on_shake(void)
{
    if (!mod_settings_get()->shake_next)
    {
        return;
    }

    if (mod_audio_state() == MOD_AUDIO_PLAYING || mod_audio_state() == MOD_AUDIO_PAUSED)
    {
        ui_play_next(1);

        if (s_page == PAGE_PLAYER)
        {
            ui_render_page();
        }
    }
}

static void ui_volume_step(int delta)
{
    int vol = (int)mod_audio_volume() + delta;

    if (vol < 0)
    {
        vol = 0;
    }

    if (vol > 30)
    {
        vol = 30;
    }

    mod_audio_set_volume((uint8_t)vol);
    s_settings_dirty = true;
    ui_status_refresh();

    if (s_page == PAGE_PLAYER)
    {
        ui_render_page();
    }
}

static void ui_toggle_playback(void)
{
    /* 录音过程中不允许启动播放，避免打断录音文件 */
    if (mod_audio_state() == MOD_AUDIO_RECORDING)
    {
        return;
    }

    if (mod_usb_active())
    {
        return;
    }

    if (mod_audio_state() == MOD_AUDIO_PLAYING || mod_audio_state() == MOD_AUDIO_PAUSED)
    {
        mod_audio_pause_resume();

        if (s_page == PAGE_PLAYER)
        {
            ui_render_page();
        }

        return;
    }

    if (s_music_num <= 0 && s_play_src != PLAY_SRC_MUSIC)
    {
        music_rescan();
    }

    if (s_music_num > 0)
    {
        ui_play_music_index(s_music_sel);
        ui_goto(PAGE_PLAYER);
    }
}

/* ------------------------------------------------------------------ */
/* 按键处理                                                            */
/* ------------------------------------------------------------------ */

static void ui_handle_list_move(int delta)
{
    if (s_active_list == NULL || s_active_sel == NULL)
    {
        return;
    }

    int count = lv_obj_get_child_cnt(s_active_list);

    if (count <= 0)
    {
        return;
    }

    if (s_page == PAGE_MUSIC)
    {
        count = s_music_num;
    }
    else if (s_page == PAGE_RECLIST)
    {
        count = s_rec_num;
    }
    else if (s_page == PAGE_PHOTO)
    {
        count = s_photo_count + 1;
    }

    if (count <= 0)
    {
        return;
    }

    *s_active_sel += delta;

    if (*s_active_sel < 0)
    {
        *s_active_sel = count - 1;
    }
    else if (*s_active_sel >= count)
    {
        *s_active_sel = 0;
    }

    list_highlight(s_active_list, *s_active_sel);
}

static void ui_handle_key(const mod_key_evt_t *evt)
{
    /* BOOT 键全局作为播放/暂停（USB 模式除外） */
    if (evt->type == MOD_KEY_EVT_SHORT && evt->key == MOD_KEY_PLAY && s_page != PAGE_USB)
    {
        ui_toggle_playback();
        return;
    }

    switch (s_page)
    {
        case PAGE_MENU:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_UP)     ui_handle_list_move(-1);
                if (evt->key == MOD_KEY_DOWN)   ui_handle_list_move(1);

                if (evt->key == MOD_KEY_OK)
                {
                    switch (s_menu_sel)
                    {
                        case 0: ui_goto(PAGE_MUSIC); break;
                        case 1: ui_goto(PAGE_RECORDER); break;
                        case 2: ui_goto(PAGE_PHOTO); break;
                        case 3:
                            s_usb_mode_sel = 0;
                            s_usb_running = false;
                            ui_goto(PAGE_USB);
                            break;
                        case 4: ui_goto(PAGE_NET); break;
                        case 5: ui_goto(PAGE_SETTINGS); break;
                        default: ui_goto(PAGE_ABOUT); break;
                    }
                }
            }
            break;

        case PAGE_MUSIC:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_UP)     ui_handle_list_move(-1);
                if (evt->key == MOD_KEY_DOWN)   ui_handle_list_move(1);

                if (evt->key == MOD_KEY_OK && s_music_num > 0)
                {
                    ui_play_music_index(s_music_sel);
                    ui_goto(PAGE_PLAYER);
                }

                if (evt->key == MOD_KEY_BACK)   ui_goto(PAGE_MENU);
            }
            break;

        case PAGE_PLAYER:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_OK)
                {
                    mod_audio_pause_resume();
                    ui_render_page();
                }

                if (evt->key == MOD_KEY_UP)     ui_play_next(-1);
                if (evt->key == MOD_KEY_DOWN)   ui_play_next(1);

                if (evt->key == MOD_KEY_BACK)
                {
                    if (s_settings_dirty)
                    {
                        mod_settings_save();
                        s_settings_dirty = false;
                    }

                    ui_goto(s_play_src == PLAY_SRC_RECORD ? PAGE_RECLIST : PAGE_MUSIC);
                }
            }
            else
            {
                if (evt->key == MOD_KEY_UP)     ui_volume_step(-2);
                if (evt->key == MOD_KEY_DOWN)   ui_volume_step(2);
            }
            break;

        case PAGE_RECORDER:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_OK)
                {
                    if (mod_audio_state() == MOD_AUDIO_RECORDING)
                    {
                        mod_audio_record_stop();
                        s_rec_num = 0;
                    }
                    else if (mod_audio_state() == MOD_AUDIO_IDLE)
                    {
                        mod_audio_record_start();
                    }

                    recorder_refresh();
                }

                if (evt->key == MOD_KEY_BACK)   ui_goto(PAGE_MENU);
            }
            break;

        case PAGE_RECLIST:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_UP)     ui_handle_list_move(-1);
                if (evt->key == MOD_KEY_DOWN)   ui_handle_list_move(1);

                if (evt->key == MOD_KEY_OK && s_rec_num > 0)
                {
                    ui_play_record_index(s_rec_sel);
                    ui_goto(PAGE_PLAYER);
                }

                if (evt->key == MOD_KEY_BACK)   ui_goto(PAGE_RECORDER);
            }
            else if (evt->key == MOD_KEY_OK && s_rec_num > 0)
            {
                /* 长按 OK 删除当前录音 */
                mod_audio_stop();
                mod_storage_delete(s_rec[s_rec_sel].path);
                s_rec_num = 0;
                ui_render_page();
            }
            break;

        case PAGE_SETTINGS:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_UP)     ui_handle_list_move(-1);
                if (evt->key == MOD_KEY_DOWN)   ui_handle_list_move(1);

                if (evt->key == MOD_KEY_OK)
                {
                    settings_toggle(s_set_sel);
                    ui_render_page();
                }

                if (evt->key == MOD_KEY_BACK)
                {
                    mod_settings_save();
                    ui_goto(PAGE_MENU);
                }
            }
            break;

        case PAGE_USB:
            if (s_usb_running)
            {
                if (evt->type == MOD_KEY_EVT_SHORT && evt->key == MOD_KEY_BACK)
                {
                    if (mod_uac_active())
                    {
                        mod_uac_exit();
                    }
                    else
                    {
                        mod_usb_exit();
                    }

                    s_usb_running = false;
                    s_usb_status = NULL;
                    ui_goto(PAGE_MENU);
                }
                break;
            }

            if (evt->type != MOD_KEY_EVT_SHORT)
            {
                break;
            }

            if (evt->key == MOD_KEY_UP)     ui_handle_list_move(-1);
            if (evt->key == MOD_KEY_DOWN)   ui_handle_list_move(1);

            if (evt->key == MOD_KEY_OK)
            {
                bool ok = (s_usb_mode_sel == 0) ? mod_usb_enter() : mod_uac_enter();

                if (ok)
                {
                    s_usb_running = true;
                    s_usb_status = NULL;
                    ui_render_page();
                }
            }

            if (evt->key == MOD_KEY_BACK)
            {
                ui_goto(PAGE_MENU);
            }
            break;

        case PAGE_PHOTO:
            if (evt->type == MOD_KEY_EVT_SHORT)
            {
                if (evt->key == MOD_KEY_UP)
                {
                    if (s_photo_viewing)
                    {
                        photo_view_step(-1);
                    }
                    else
                    {
                        ui_handle_list_move(-1);
                    }
                }

                if (evt->key == MOD_KEY_DOWN)
                {
                    if (s_photo_viewing)
                    {
                        photo_view_step(1);
                    }
                    else
                    {
                        ui_handle_list_move(1);
                    }
                }

                if (evt->key == MOD_KEY_OK && !s_photo_viewing)
                {
                    if (s_photo_sel == 0)
                    {
                        char path[MOD_FILE_PATH_LEN] = {0};
                        mod_storage_new_photo_path(path, sizeof(path));

                        if (mod_photo_capture(path))
                        {
                            mod_sensor_beep(50);
                            mod_photo_camera_release();
                            s_photo_sel = 1;
                        }
                        else
                        {
                            mod_sensor_beep(200);
                        }

                        ui_render_page();
                    }
                    else if (s_photo_sel <= s_photo_count)
                    {
                        if (mod_photo_display_jpg(s_photo_files[s_photo_sel - 1].path) == ESP_OK)
                        {
                            s_photo_viewing = true;
                        }
                    }
                }

                if (evt->key == MOD_KEY_BACK)
                {
                    if (s_photo_viewing)
                    {
                        s_photo_viewing = false;
                        ui_render_page();
                    }
                    else
                    {
                        mod_photo_camera_release();
                        ui_goto(PAGE_MENU);
                    }
                }
            }
            break;

        case PAGE_NET:
        case PAGE_ABOUT:
            if (evt->type == MOD_KEY_EVT_SHORT && evt->key == MOD_KEY_BACK)
            {
                ui_goto(PAGE_MENU);
            }
            break;

        default:
            break;
    }
}

/* ------------------------------------------------------------------ */
/* 周期刷新                                                            */
/* ------------------------------------------------------------------ */

static void ui_periodic_refresh(void)
{
    ui_status_refresh();

    if (s_page == PAGE_PLAYER)
    {
        player_refresh();
    }
    else if (s_page == PAGE_RECORDER)
    {
        recorder_refresh();
    }
    else if (s_page == PAGE_USB && s_usb_running)
    {
        usb_refresh_status();
    }

    /* 自动主题：根据环境光照度切换亮/暗主题 */
    static int theme_tick = 0;

    if (mod_settings_get()->auto_theme && ++theme_tick >= 4)
    {
        theme_tick = 0;

        uint16_t ir = 0, ps = 0, als = 0;
        ap3216c_read_data(&ir, &ps, &als);

        uint8_t theme = (als > 60) ? 1 : 0;

        if (theme != mod_settings_get()->theme)
        {
            mod_settings_get()->theme = theme;
            ui_render_page();
        }
    }
}

static void ui_handle_remote(const ui_rc_msg_t *msg)
{
    switch (msg->cmd)
    {
        case MOD_UI_RC_PLAY_PAUSE:
            ui_toggle_playback();
            break;

        case MOD_UI_RC_NEXT:
            ui_play_next(1);
            break;

        case MOD_UI_RC_PREV:
            ui_play_next(-1);
            break;

        case MOD_UI_RC_VOL_UP:
            ui_volume_step(2);
            break;

        case MOD_UI_RC_VOL_DOWN:
            ui_volume_step(-2);
            break;

        case MOD_UI_RC_REC_TOGGLE:
            if (mod_audio_state() == MOD_AUDIO_RECORDING)
            {
                mod_audio_record_stop();
                s_rec_num = 0;
            }
            else if (mod_audio_state() == MOD_AUDIO_IDLE)
            {
                mod_audio_record_start();
            }

            if (s_page == PAGE_RECORDER)
            {
                ui_render_page();
            }
            break;

        case MOD_UI_RC_PLAY_FILE:
            music_rescan();

            for (int i = 0; i < s_music_num; i++)
            {
                if (strcmp(s_music[i].name, msg->name) == 0)
                {
                    ui_play_music_index(i);
                    ui_goto(PAGE_PLAYER);
                    break;
                }
            }
            break;

        case MOD_UI_RC_REFRESH:
            ui_render_page();
            break;

        default:
            break;
    }

    if (s_page == PAGE_PLAYER)
    {
        player_refresh();
    }
}

static void ui_task(void *arg)
{
    mod_key_evt_t evt;
    ui_rc_msg_t rc;
    int64_t last_refresh = 0;

    while (1)
    {
        if (mod_input_get(&evt, 0))
        {
            if (mod_settings_get()->key_beep)
            {
                mod_sensor_beep(15);
            }

            ui_handle_key(&evt);
        }

        while (xQueueReceive(s_rc_queue, &rc, 0) == pdTRUE)
        {
            ui_handle_remote(&rc);
        }

        lv_timer_handler();

        int64_t now = esp_timer_get_time();

        if (now - last_refresh >= 500 * 1000)
        {
            last_refresh = now;
            ui_periodic_refresh();
        }

        /* 播放结束时自动下一曲（录音回放则停在原地） */
        if (mod_audio_take_eof())
        {
            if (s_play_src == PLAY_SRC_MUSIC && s_music_num > 0)
            {
                ui_play_next(1);

                if (s_page == PAGE_PLAYER)
                {
                    ui_render_page();
                }
            }
            else if (s_page == PAGE_PLAYER)
            {
                player_refresh();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void mod_ui_init(void)
{
    lv_init();
    ui_disp_init();

    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, col_bg(), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    ui_set_font(s_scr);

    ui_status_create();

    const esp_timer_create_args_t tick_args = {
        .callback = &ui_tick_cb,
        .name = "lv_tick",
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&tick_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, 1000));

    lv_scr_load(s_scr);
    ui_goto(PAGE_MENU);

    mod_sensor_set_shake_cb(ui_on_shake);

    s_rc_queue = xQueueCreate(8, sizeof(ui_rc_msg_t));

    xTaskCreate(ui_task, "mod_ui", 12288, NULL, 3, NULL);
}

bool mod_ui_remote(mod_ui_rc_t cmd)
{
    ui_rc_msg_t msg;

    if (s_rc_queue == NULL)
    {
        return false;
    }

    memset(&msg, 0, sizeof(msg));
    msg.cmd = cmd;

    return xQueueSend(s_rc_queue, &msg, 0) == pdTRUE;
}

bool mod_ui_remote_play(const char *file_name)
{
    ui_rc_msg_t msg;

    if (s_rc_queue == NULL || file_name == NULL)
    {
        return false;
    }

    memset(&msg, 0, sizeof(msg));
    msg.cmd = MOD_UI_RC_PLAY_FILE;
    strncpy(msg.name, file_name, MOD_FILE_NAME_LEN - 1);

    return xQueueSend(s_rc_queue, &msg, 0) == pdTRUE;
}
