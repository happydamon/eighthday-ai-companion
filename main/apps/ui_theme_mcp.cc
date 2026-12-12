/* 界面主题语音控制工具（self.screen.set_theme）。定义与固件/PC 共用（mcp::Registry）。 */
#include <algorithm>
#include <cctype>
#include <string>

#include "app_ui.h"
#include "mcp_tools.h"
#include "ui_theme.h"

namespace mcp {
namespace {

std::string ToLowerAscii(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return text;
}

std::string Trim(const std::string& text) {
    size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start]))) {
        ++start;
    }
    size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(start, end - start);
}

bool ContainsAny(const std::string& haystack, std::initializer_list<const char*> needles) {
    for (const char* needle : needles) {
        if (haystack.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string FormatThemeList() {
    std::string out = "当前主题是「" + std::string(ui_theme::CurrentName()) + "」，共 6 套主题：";
    for (int i = 0; i < ui_theme::kThemeCount; ++i) {
        if (i > 0) {
            out += "、";
        }
        out += std::to_string(i) + " " + ui_theme::NameAt(i);
    }
    out += "。";
    return out;
}

/* 解析自然语言/英文/序号到 0~5；返回 -1 表示无法识别 */
int ResolveThemeIndex(const std::string& raw) {
    const std::string q = ToLowerAscii(Trim(raw));
    if (q.size() == 1 && q[0] >= '0' && q[0] < '0' + ui_theme::kThemeCount) {
        return q[0] - '0';
    }
    if (ContainsAny(q, {"暗黑活力橙", "活力橙", "暗黑", "深色", "黑橙", "黑色", "黑", "暗", "夜间",
                        "dark", "black", "orange", "橙"})) {
        return static_cast<int>(ui_theme::ThemeId::kDarkOrange);
    }
    if (ContainsAny(q, {"极简高级灰", "高级灰", "极简灰", "灰色", "灰", "极简", "商务", "gray",
                        "grey", "slate"})) {
        return static_cast<int>(ui_theme::ThemeId::kMinimalGray);
    }
    if (ContainsAny(q, {"柔雾晴空蓝", "晴空蓝", "柔雾蓝", "天蓝", "蓝色", "蓝", "晴空", "柔雾",
                        "blue", "sky"})) {
        return static_cast<int>(ui_theme::ThemeId::kMistBlue);
    }
    if (ContainsAny(q, {"奶油暖阳黄", "暖阳黄", "奶油黄", "蜂蜜", "黄色", "黄", "奶油", "暖阳",
                        "yellow", "cream", "warm"})) {
        return static_cast<int>(ui_theme::ThemeId::kCreamYellow);
    }
    if (ContainsAny(q, {"晨曦蜜桃杏", "蜜桃杏", "蜜桃", "桃", "杏", "晨曦", "暖橘", "粉色", "粉",
                        "peach", "apricot", "pink"})) {
        return static_cast<int>(ui_theme::ThemeId::kPeachApricot);
    }
    if (ContainsAny(q, {"鼠尾草浅绿", "鼠尾草", "浅绿", "绿色", "绿", "浅色", "亮色", "明亮",
                        "默认", "清新", "light", "green", "sage", "default"})) {
        return static_cast<int>(ui_theme::ThemeId::kSageGreen);
    }
    return -1;
}

}  // namespace

void RegisterThemeTools(Registry& registry) {
    registry.Add(Tool{
        "self.screen.set_theme",
        "切换或查询屏幕界面主题（共 6 套，自动保存到 NVS 断电不丢失）："
        "0 鼠尾草浅绿（默认浅色）、1 晨曦蜜桃杏（暖橘粉）、2 奶油暖阳黄（黄色）、"
        "3 柔雾晴空蓝（蓝色）、4 极简高级灰（深灰顶栏）、5 暗黑活力橙（暗黑/深色模式）。"
        "theme "
        "可填主题名/"
        "颜色词（如「暗黑活力橙」「深色」「高级灰」「晴空蓝」「暖阳黄」「蜜桃杏」「浅绿」「浅色」）"
        "、"
        "序号 "
        "0~5、「next」（切换下一个/"
        "换个主题）、「prev」（上一个）、或「list」（查询当前与全部主题）。",
        {StringParam("theme", false, 32, "next")},
        [](const Args& args) -> Result {
            const std::string raw = Trim(args.Str("theme", "next"));
            const std::string q = ToLowerAscii(raw);

            if (ContainsAny(
                    q, {"list", "status", "query", "查询", "列表", "有哪些", "全部", "当前"})) {
                return Result::Ok(FormatThemeList());
            }

            int target = -1;
            if (q.empty() || ContainsAny(q, {"next", "cycle", "switch", "下一个", "下一套", "切换",
                                             "换一个", "换个", "随机"})) {
                target = (ui_theme::CurrentIndex() + 1) % ui_theme::kThemeCount;
            } else if (ContainsAny(q, {"prev", "previous", "上一个", "上一套"})) {
                target =
                    (ui_theme::CurrentIndex() + ui_theme::kThemeCount - 1) % ui_theme::kThemeCount;
            } else {
                target = ResolveThemeIndex(raw);
            }

            if (target < 0 || target >= ui_theme::kThemeCount) {
                return Result::Error("未识别的主题「" + raw + "」。" + FormatThemeList());
            }

            const bool changed = ui_theme::SetTheme(target, true);
            const auto& pal = ui_theme::PaletteAt(target);
            if (!changed) {
                return Result::Ok("当前已经是「" + std::string(pal.name) + "」主题了。");
            }
            AppUi::RequestThemeRefresh();
            return Result::Ok("已切换到「" + std::string(pal.name) + "」主题（" +
                              std::string(pal.short_desc) + "）。");
        }});
}

}  // namespace mcp
