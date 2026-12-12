#include "sim_control_page.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#include "audio_manager.h"
#include "mic_capture.h"
#include "sim_entry.h"
#include "sim_log.h"
#include "ui_manager.h"
#include "xz_client.h"

namespace {

/* 与固件界面同一套浅色主题（原型 amoled-simulator） */
#define C_BG     lv_color_hex(0xFFFBF6)
#define C_CARD   lv_color_hex(0xFFFDF9)
#define C_LINE   lv_color_hex(0xEADFD2)
#define C_TEXT   lv_color_hex(0x443A34)
#define C_MUTED  lv_color_hex(0x8D7F73)
#define C_GREEN  lv_color_hex(0x6F9C83)
#define C_BLUE   lv_color_hex(0x7195A8)
#define C_RED    lv_color_hex(0xC9775F)
#define C_DARK   lv_color_hex(0xFFFFFF)

const lv_font_t* g_big = nullptr;
const lv_font_t* g_small = nullptr;

lv_obj_t* g_page = nullptr;
lv_obj_t* g_mic_name = nullptr;
lv_obj_t* g_mic_state = nullptr;
lv_obj_t* g_mic_level = nullptr;
lv_obj_t* g_talk_hint = nullptr;
lv_obj_t* g_vol_label = nullptr;
lv_obj_t* g_mute_btn = nullptr;
lv_obj_t* g_spk_state = nullptr;
lv_obj_t* g_status_label = nullptr;
lv_obj_t* g_code_label = nullptr;
lv_obj_t* g_connect_btn = nullptr;
lv_obj_t* g_log_label = nullptr;
lv_obj_t* g_modal = nullptr;
lv_obj_t* g_textarea = nullptr;
lv_obj_t* g_modal_log = nullptr;
lv_timer_t* g_refresh_timer = nullptr;

const lv_font_t* Big() { return g_big != nullptr ? g_big : &lv_font_montserrat_14; }
const lv_font_t* Small() { return g_small != nullptr ? g_small : &lv_font_montserrat_14; }

void ResetObj(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(obj, 0, 0);
}

lv_obj_t* MakeCard(lv_obj_t* parent, int x, int y, int w, int h, int radius) {
    lv_obj_t* card = lv_obj_create(parent);
    ResetObj(card);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, w, h);
    lv_obj_set_style_radius(card, radius, 0);
    lv_obj_set_style_bg_color(card, C_CARD, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, C_LINE, 0);
    lv_obj_set_style_border_opa(card, LV_OPA_COVER, 0);
    return card;
}

lv_obj_t* MakeText(lv_obj_t* parent, const char* text, const lv_font_t* font, lv_color_t color,
                   int x, int y, int width) {
    lv_obj_t* label = lv_label_create(parent);
    ResetObj(label);
    lv_obj_set_pos(label, x, y);
    if (width > 0) {
        lv_obj_set_width(label, width);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    }
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    return label;
}

lv_obj_t* MakeButton(lv_obj_t* parent, int x, int y, int w, int h, const char* text,
                     lv_event_cb_t cb, void* user, bool filled = false) {
    lv_obj_t* button = lv_obj_create(parent);
    ResetObj(button);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, w, h);
    lv_obj_set_style_radius(button, 10, 0);
    lv_obj_set_style_bg_color(button, filled ? C_GREEN : C_CARD, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, filled ? C_GREEN : C_LINE, 0);
    lv_obj_set_style_border_opa(button, LV_OPA_COVER, 0);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    if (cb != nullptr) {
        lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, user);
    }
    lv_obj_t* label = MakeText(button, text, Small(), filled ? C_DARK : C_TEXT, 0, 0, 0);
    lv_obj_center(label);
    return button;
}

void SetButtonText(lv_obj_t* button, const char* text) {
    if (button == nullptr) {
        return;
    }
    lv_obj_t* label = lv_obj_get_child(button, 0);
    if (label != nullptr) {
        lv_label_set_text(label, text);
    }
}

void RefreshSimUi();

/* lv_tiny_ttf 对 4 字节 UTF-8（emoji）取字形会失败并污染字形缓存，
 * 这里把非 BMP 字符替换成 "[emoji]"，保证中文正常渲染。 */
std::string SanitizeForFont(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        if (ch >= 0xF0) {
            out += "[emoji]";
            i += 4;
        } else if (ch >= 0xE0) {
            out.append(text, i, 3);
            i += 3;
        } else if (ch >= 0xC0) {
            out.append(text, i, 2);
            i += 2;
        } else {
            out += static_cast<char>(ch);
            i += 1;
        }
    }
    return out;
}

/* ---------------- 事件回调 ---------------- */

void OnBack(lv_event_t*) { UiManager::GetInstance().Back(); }

void OnMicPrev(lv_event_t*) {
    if (!MicCapture::Get().PrevDevice()) {
        SimLog::Add("切换麦克风失败：没有可用设备");
    }
    RefreshSimUi();
}

void OnMicNext(lv_event_t*) {
    if (!MicCapture::Get().NextDevice()) {
        SimLog::Add("切换麦克风失败：没有可用设备");
    }
    RefreshSimUi();
}

void OnTalkPressed(lv_event_t*) {
    MicCapture& mic = MicCapture::Get();
    if (!mic.Start()) {
        SimLog::Add("录音启动失败：" + mic.LastError());
    }
    RefreshSimUi();
}

void OnTalkReleased(lv_event_t*) {
    MicCapture::Get().Stop();
    RefreshSimUi();
}

void OnVolumeDown(lv_event_t*) {
    AudioManager& audio = AudioManager::Get();
    audio.SetVolume(audio.Volume() - 10);
    RefreshSimUi();
}

void OnVolumeUp(lv_event_t*) {
    AudioManager& audio = AudioManager::Get();
    audio.SetVolume(audio.Volume() + 10);
    RefreshSimUi();
}

void OnToggleMute(lv_event_t*) {
    AudioManager& audio = AudioManager::Get();
    audio.SetMuted(!audio.Muted());
    SimLog::Add(audio.Muted() ? "扬声器已静音" : "扬声器已取消静音");
    RefreshSimUi();
}

void OnTestSound(lv_event_t*) {
    AudioManager& audio = AudioManager::Get();
    if (!audio.PlaySound("timer_alarm.wav")) {
        SimLog::Add("提示音播放失败：" + audio.LastError());
    }
    RefreshSimUi();
}

void OnConnectClicked(lv_event_t*) {
    XzClient& client = XzClient::Get();
    if (client.IsConnected() || client.IsConnecting()) {
        client.Disconnect();
    } else {
        client.Connect();
    }
    RefreshSimUi();
}

void ShowTextModal(bool show) {
    if (g_modal == nullptr) {
        return;
    }
    lv_group_t* group = lv_group_get_default();
    if (show) {
        lv_obj_clear_flag(g_modal, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_modal);
        if (g_textarea != nullptr) {
            lv_textarea_set_text(g_textarea, "");
            if (group != nullptr) {
                lv_group_add_obj(group, g_textarea);
                lv_group_focus_obj(g_textarea);
            }
        }
    } else {
        if (group != nullptr && g_textarea != nullptr) {
            lv_group_remove_obj(g_textarea);
        }
        lv_obj_add_flag(g_modal, LV_OBJ_FLAG_HIDDEN);
    }
    /* 弹层打开时收起右下角悬浮按钮，避免遮挡 */
    SetSimEntryVisible(!show);
}

void OnTextOpen(lv_event_t*) { ShowTextModal(true); }

void OnModalCancel(lv_event_t*) { ShowTextModal(false); }

void SendCurrentText() {
    if (g_textarea == nullptr) {
        return;
    }
    const char* text = lv_textarea_get_text(g_textarea);
    if (text != nullptr && text[0] != '\0') {
        XzClient::Get().SendText(text);
        /* 发送后留在弹层：AI 回复会实时出现在下方对话区 */
        lv_textarea_set_text(g_textarea, "");
    }
    RefreshSimUi();
}

void OnModalSend(lv_event_t*) { SendCurrentText(); }

/* 输入框回车（单行模式下会发 LV_EVENT_READY）= 发送 */
void OnTextareaReady(lv_event_t*) { SendCurrentText(); }

void OnPresetText(lv_event_t* e) {
    const char* preset = static_cast<const char*>(lv_event_get_user_data(e));
    if (g_textarea == nullptr || preset == nullptr) {
        return;
    }
    lv_textarea_set_text(g_textarea, preset);
}

/* ---------------- 刷新 ---------------- */

void RefreshSimUi() {
    if (g_mic_name == nullptr) {
        return;
    }

    MicCapture& mic = MicCapture::Get();
    AudioManager& audio = AudioManager::Get();
    XzClient& client = XzClient::Get();

    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "%d/%d %s", mic.CurrentDevice() + 1, mic.DeviceCount(),
                  mic.DeviceName(mic.CurrentDevice()).c_str());
    lv_label_set_text(g_mic_name, buffer);

    if (mic.IsCapturing()) {
        std::snprintf(buffer, sizeof(buffer), "录音中 %d ms · %d Hz（阶段 3 才上传）", mic.CapturedMs(),
                      mic.SampleRate());
        lv_label_set_text(g_mic_state, buffer);
        lv_obj_set_style_text_color(g_mic_state, C_GREEN, 0);
    } else {
        lv_label_set_text(g_mic_state, mic.DeviceCount() > 0 ? "未采集" : "无麦克风设备");
        lv_obj_set_style_text_color(g_mic_state, C_MUTED, 0);
    }
    lv_bar_set_value(g_mic_level, mic.Level(), LV_ANIM_OFF);

    std::snprintf(buffer, sizeof(buffer), "%d%%", audio.Volume());
    lv_label_set_text(g_vol_label, buffer);
    SetButtonText(g_mute_btn, audio.Muted() ? "取消静音" : "静音");
    if (!audio.IsReady()) {
        lv_label_set_text(g_spk_state, audio.LastError().empty() ? "扬声器未初始化"
                                                                : audio.LastError().c_str());
        lv_obj_set_style_text_color(g_spk_state, C_RED, 0);
    } else {
        std::snprintf(buffer, sizeof(buffer), "就绪 %s · 播放中 %d",
                      audio.OutputDescription().c_str(), audio.ActiveVoices());
        lv_label_set_text(g_spk_state, buffer);
        lv_obj_set_style_text_color(g_spk_state, C_MUTED, 0);
    }

    std::snprintf(buffer, sizeof(buffer), "云端 %s ｜ 激活 %s", SimLog::Cloud().c_str(),
                  SimLog::Activation().c_str());
    lv_label_set_text(g_status_label, buffer);

    const std::string code = client.ActivationCode();
    if (code.empty()) {
        lv_label_set_text(g_code_label, client.IsConnected()
                                            ? ("会话 " + client.SessionId()).c_str()
                                            : "未激活时点击「连接云端」获取激活码");
    } else {
        lv_label_set_text(g_code_label, ("激活码 " + code + " → 在 xiaozhi.me 输入").c_str());
    }

    if (client.IsConnected()) {
        SetButtonText(g_connect_btn, "断开");
    } else if (client.IsConnecting()) {
        SetButtonText(g_connect_btn, "连接中");
    } else {
        SetButtonText(g_connect_btn, "连接云端");
    }

    const auto recent = SimLog::Recent(4);
    std::string log_text;
    for (const auto& line : recent) {
        if (!log_text.empty()) {
            log_text += "\n";
        }
        log_text += line;
    }
    const std::string safe_log = SanitizeForFont(log_text);
    lv_label_set_text(g_log_label, safe_log.empty() ? "（暂无日志）" : safe_log.c_str());

    if (g_modal_log != nullptr && lv_obj_is_valid(g_modal_log) && g_modal != nullptr &&
        !lv_obj_has_flag(g_modal, LV_OBJ_FLAG_HIDDEN)) {
        const auto chat = SimLog::Recent(6);
        std::string chat_text;
        for (const auto& line : chat) {
            if (!chat_text.empty()) {
                chat_text += "\n";
            }
            chat_text += line;
        }
        if (std::getenv("XZS_DEBUG_TEXT") != nullptr) {
            std::fprintf(stderr, "[TXT]");
            for (unsigned char ch : chat_text) {
                std::fprintf(stderr, " %02X", ch);
            }
            std::fprintf(stderr, "\n");
        }
        const std::string safe_text = SanitizeForFont(chat_text);
        lv_label_set_text(g_modal_log, safe_text.empty() ? "（暂无对话）" : safe_text.c_str());
    }
}

void OnRefreshTimer(lv_timer_t*) { RefreshSimUi(); }

}  // namespace

void SimUiHandleEnterKey() {
    if (g_modal == nullptr || g_textarea == nullptr) {
        return;
    }
    if (lv_obj_has_flag(g_modal, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    SendCurrentText();
}

void SetSimUiFonts(const lv_font_t* big, const lv_font_t* small) {
    g_big = big;
    g_small = small;
}

void CreateSimControlPage(lv_obj_t* parent) {
    lv_obj_t* bg = lv_obj_create(parent);
    ResetObj(bg);
    lv_obj_set_size(bg, 480, 480);
    lv_obj_set_style_bg_color(bg, C_BG, 0);
    lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
    g_page = bg;

    MakeText(bg, "模拟器控制台", Big(), C_TEXT, 24, 2, 260);
    MakeButton(bg, 396, 8, 60, 30, "返回", OnBack, nullptr);

    /* ---- 麦克风 ---- */
    lv_obj_t* mic_card = MakeCard(bg, 24, 48, 432, 86, 16);
    MakeText(mic_card, "麦克风", Small(), C_MUTED, 16, 2, 120);
    g_mic_name = MakeText(mic_card, "--", Small(), C_TEXT, 16, 22, 330);
    MakeButton(mic_card, 356, 20, 28, 26, "<", OnMicPrev, nullptr);
    MakeButton(mic_card, 390, 20, 28, 26, ">", OnMicNext, nullptr);
    g_mic_state = MakeText(mic_card, "未采集", Small(), C_MUTED, 16, 48, 400);

    g_mic_level = lv_bar_create(mic_card);
    lv_obj_set_pos(g_mic_level, 16, 70);
    lv_obj_set_size(g_mic_level, 400, 8);
    lv_bar_set_range(g_mic_level, 0, 100);
    lv_obj_set_style_bg_color(g_mic_level, C_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(g_mic_level, 25, LV_PART_MAIN);
    lv_obj_set_style_bg_color(g_mic_level, C_GREEN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(g_mic_level, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(g_mic_level, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(g_mic_level, 4, LV_PART_INDICATOR);

    /* ---- 对话 ---- */
    lv_obj_t* talk_card = MakeCard(bg, 24, 138, 432, 72, 16);
    g_talk_hint = MakeText(talk_card, "对话", Small(), C_MUTED, 16, 2, 200);

    lv_obj_t* talk = lv_obj_create(talk_card);
    ResetObj(talk);
    lv_obj_set_pos(talk, 16, 26);
    lv_obj_set_size(talk, 240, 38);
    lv_obj_set_style_radius(talk, 10, 0);
    lv_obj_set_style_bg_color(talk, C_BLUE, 0);
    lv_obj_set_style_bg_opa(talk, LV_OPA_COVER, 0);
    lv_obj_add_flag(talk, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(talk, OnTalkPressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(talk, OnTalkReleased, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(talk, OnTalkReleased, LV_EVENT_PRESS_LOST, nullptr);
    lv_obj_t* talk_text = MakeText(talk, "按住说话", Small(), C_DARK, 0, 0, 0);
    lv_obj_center(talk_text);

    MakeButton(talk_card, 264, 26, 152, 38, "文本对话", OnTextOpen, nullptr);

    /* ---- 扬声器 ---- */
    lv_obj_t* spk_card = MakeCard(bg, 24, 214, 432, 84, 16);
    MakeText(spk_card, "扬声器", Small(), C_MUTED, 16, 2, 120);
    MakeButton(spk_card, 16, 24, 36, 30, "-", OnVolumeDown, nullptr);
    g_vol_label = MakeText(spk_card, "80%", Small(), C_TEXT, 60, 30, 62);
    MakeButton(spk_card, 128, 24, 36, 30, "+", OnVolumeUp, nullptr);
    g_mute_btn = MakeButton(spk_card, 176, 24, 88, 30, "静音", OnToggleMute, nullptr);
    MakeButton(spk_card, 272, 24, 144, 30, "测试提示音", OnTestSound, nullptr, true);
    g_spk_state = MakeText(spk_card, "未初始化", Small(), C_MUTED, 16, 58, 400);

    /* ---- 连接 / 激活 ---- */
    lv_obj_t* status_card = MakeCard(bg, 24, 302, 432, 56, 12);
    g_status_label = MakeText(status_card, "云端 未连接 ｜ 激活 未激活", Small(), C_MUTED, 16, 2, 320);
    g_code_label = MakeText(status_card, "", Small(), C_BLUE, 16, 26, 320);
    g_connect_btn = MakeButton(status_card, 340, 12, 76, 30, "连接云端", OnConnectClicked, nullptr);

    /* ---- 日志 ---- */
    lv_obj_t* log_card = MakeCard(bg, 24, 362, 432, 110, 14);
    g_log_label = MakeText(log_card, "（暂无日志）", Small(), C_MUTED, 16, 4, 400);
    lv_label_set_long_mode(g_log_label, LV_LABEL_LONG_CLIP);

    /* ---- 文本输入弹层 ---- */
    g_modal = lv_obj_create(bg);
    ResetObj(g_modal);
    lv_obj_set_pos(g_modal, 0, 0);
    lv_obj_set_size(g_modal, 480, 480);
    lv_obj_set_style_bg_color(g_modal, C_BG, 0);
    lv_obj_set_style_bg_opa(g_modal, LV_OPA_COVER, 0);
    lv_obj_add_flag(g_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_modal, LV_OBJ_FLAG_HIDDEN);

    MakeText(g_modal, "发送文本", Small(), C_TEXT, 24, 12, 200);
    MakeButton(g_modal, 300, 8, 80, 32, "发送", OnModalSend, nullptr, true);
    MakeButton(g_modal, 392, 8, 64, 32, "关闭", OnModalCancel, nullptr);

    g_textarea = lv_textarea_create(g_modal);
    lv_obj_set_pos(g_textarea, 24, 48);
    lv_obj_set_size(g_textarea, 432, 60);
    lv_textarea_set_one_line(g_textarea, true);
    lv_textarea_set_max_length(g_textarea, 200);
    lv_textarea_set_placeholder_text(g_textarea, "用电脑键盘输入，回车发送");
    lv_obj_set_style_text_font(g_textarea, Small(), 0);
    lv_obj_set_style_radius(g_textarea, 10, 0);
    lv_obj_add_event_cb(g_textarea, OnTextareaReady, LV_EVENT_READY, nullptr);

    MakeButton(g_modal, 24, 116, 128, 32, "你好", OnPresetText, const_cast<char*>("你好"));
    MakeButton(g_modal, 160, 116, 128, 32, "讲个笑话", OnPresetText,
               const_cast<char*>("讲个笑话"));
    MakeButton(g_modal, 296, 116, 160, 32, "现在几点", OnPresetText,
               const_cast<char*>("现在几点"));

    MakeText(g_modal, "回车发送 · 中文可直接用上面的预设", Small(), C_MUTED, 24, 156, 432);

    /* 对话区背景不透明，长文本自动换行 */
    lv_obj_t* chat_card = lv_obj_create(g_modal);
    ResetObj(chat_card);
    lv_obj_set_pos(chat_card, 24, 186);
    lv_obj_set_size(chat_card, 432, 282);
    lv_obj_set_style_radius(chat_card, 14, 0);
    lv_obj_set_style_bg_color(chat_card, lv_color_hex(0xFFFAF2), 0);
    lv_obj_set_style_bg_opa(chat_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chat_card, 1, 0);
    lv_obj_set_style_border_color(chat_card, C_CARD, 0);
    lv_obj_set_style_border_opa(chat_card, 30, 0);

    g_modal_log = lv_label_create(chat_card);
    lv_obj_remove_style_all(g_modal_log);
    lv_obj_set_pos(g_modal_log, 16, 10);
    lv_obj_set_width(g_modal_log, 396);
    lv_label_set_long_mode(g_modal_log, LV_LABEL_LONG_WRAP);
    lv_label_set_text(g_modal_log, "（暂无对话）");
    lv_obj_set_style_text_font(g_modal_log, Small(), 0);
    lv_obj_set_style_text_color(g_modal_log, C_TEXT, 0);

    if (g_refresh_timer == nullptr) {
        g_refresh_timer = lv_timer_create(OnRefreshTimer, 200, nullptr);
    }
    RefreshSimUi();

    /* 截图/调试用：XZS_OPEN_TEXT=1 直接展开文本输入弹层 */
    if (const char* open_text = std::getenv("XZS_OPEN_TEXT");
        open_text != nullptr && open_text[0] != '\0') {
        ShowTextModal(true);
    }
}
