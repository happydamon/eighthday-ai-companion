#ifndef IDEABOX_ART_H
#define IDEABOX_ART_H

#include <lvgl.h>

namespace ideabox_art {

constexpr int kArtW = 224;
constexpr int kArtH = 126;
constexpr int kArtCount = 13;

enum class ArtId : int {
    kPlane = 0,     /* 纸飞机飞行 */
    kDoodle = 1,    /* 涂鸦绘画 / 你说我画 */
    kBlocks = 2,    /* 积木小桥 / 平衡走 */
    kLeaf = 3,      /* 树叶拓印 / 户外寻宝 */
    kRiddle = 4,    /* 动物猜谜 / 反话 / 趣味问答 */
    kBrain = 5,     /* 脑筋急转弯 / 成语接龙 / AI 陪玩机器人 */
    kMemory = 6,    /* 桌上找不同 / 记忆链 */
    kWindow = 7,    /* 窗外观察 / 声音侦探 / 拍手朗读 */
    kSport = 8,     /* 动物模仿操 / 单脚平衡 / 木头人 */
    kBasket = 9,    /* 纸团投篮 */
    kStory = 10,    /* 魔法绘本故事 / 家庭采访 */
    kShadow = 11,   /* 影子剧场 */
    kCelebrate = 12 /* 完成挑战金星奖杯庆祝 */
};

/* 返回当前选中插图的原生 RGB565 LVGL 图像描述符（仅在 LVGL 线程调用，PSRAM 单缓冲复用） */
const lv_image_dsc_t* GetImage(ArtId id);

}  // namespace ideabox_art

#endif  // IDEABOX_ART_H
