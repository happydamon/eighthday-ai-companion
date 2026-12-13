#include "ideabox_app.h"

#include <esp_log.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>

#ifdef ESP_PLATFORM
#include <esp_err.h>
#include <nvs.h>
#else
#include <filesystem>
#endif

namespace ideabox {
namespace {

constexpr const char* kTag = "IdeaBox";
constexpr const char* kNvsNamespace = "ideabox";
constexpr const char* kNvsKey = "stats_v1";
constexpr size_t kRecentHistoryCap = 8;
constexpr size_t kMaxSavedCompletions = 8;

/* 28 个离线儿童安全活动库，覆盖 7 大类、4 档时长、室内/户外、独自/亲子、4 种类型。
 * 全部避开火源、高处、尖锐刀具等危险项；需家长参与或需材料均显式标注。 */
const Activity kLibrary[] = {
    /* ===== 1. 画画 / 手工 / 积木搭建 ===== */
    {
        1,
        "纸飞机飞行大赛",
        Category::kCraft,
        "亲手折一架稳稳滑翔的纸飞机，看看谁飞得更远更直。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kHandsOn,
        "简单",
        "一张 A4 纸（可加彩笔涂色）",
        false,
        "在客厅空地试飞，不要朝人或易碎物品投掷。",
        4,
        {"把 A4 纸沿长边对折再展开，压出清晰中线。",
         "上方两个角向中线折成尖角，再把斜边往中线折一次。", "沿中线向外对折，把两侧机翼向下折平。",
         "给机翼画上专属图案，在空旷处轻轻平推起飞！"},
        "孩子正在折纸飞机，可以和小智聊聊机翼折法、起个酷炫飞机名字，并玩飞机飞行距离猜想小挑战。",
    },
    {
        2,
        "图形大变身涂鸦",
        Category::kCraft,
        "从几个简单的圆圈和三角形出发，把它们变成神奇小动物或飞船。",
        15,
        Scene::kIndoor,
        Players::kSolo,
        Style::kHandsOn,
        "简单",
        "白纸、彩笔或蜡笔",
        false,
        "画完记得盖好笔帽，保持桌面整洁。",
        4,
        {"先在纸上随意画 3 个圆圈、2 个三角形和 1 个正方形。",
         "选一个圆圈，想想它能变成太阳、小猫的脸还是热气球。",
         "给每个图形添上眼睛、线条和背景，串成一幅小故事画。",
         "给你的作品起个名字，讲给小智或爸爸妈妈听！"},
        "孩子正在做图形变身画画，轮流让小智出奇思妙想（比如把三角形变成小狐狸或火箭）并夸奖孩子的创"
        "意。",
    },
    {
        3,
        "积木小桥承重赛",
        Category::kCraft,
        "用积木搭一座能稳稳架空的小桥，测试它能托起几个小玩具。",
        30,
        Scene::kIndoor,
        Players::kSolo,
        Style::kHandsOn,
        "挑战",
        "积木块若干、小玩偶或橡皮作为测试重物",
        false,
        "只在地面或稳固矮桌上搭建，不要搭得超过胸口高度。",
        4,
        {"先搭两个一样高的桥墩，中间留出一掌宽的“小河”。",
         "用长积木横向架起桥面，检查左右是否对称稳固。",
         "轻轻放上一块橡皮或小玩具，观察小桥有没有晃动。",
         "试着加固桥墩或改成拱形结构，看看能不能托住更多小物件！"},
        "孩子在搭积木小桥，小智可以像小小建筑师一样给加固建议（如三角形更稳）并一起数承重个数。",
    },
    {
        4,
        "树叶自然拓印画",
        Category::kCraft,
        "在户外捡几片落叶，用蜡笔拓印出清晰漂亮的叶脉纹理。",
        30,
        Scene::kOutdoor,
        Players::kParentChild,
        Style::kHandsOn,
        "适中",
        "掉落的树叶、白纸、蜡笔",
        true,
        "只捡地上的落叶不摘树枝，户外活动请家长全程陪伴。",
        4,
        {"和家长一起在公园或小区地上捡 3 片形状不同的落叶。",
         "把树叶叶脉朝上平铺在硬垫板上，上面盖一张白纸。",
         "用蜡笔侧着轻轻来回涂抹，叶子的花纹就会慢慢浮现。",
         "换不同颜色叠印，组成一片属于你的秋日小森林！"},
        "孩子在做树叶拓印画，小智可以科普叶脉输送水分的小知识并一起猜树叶像什么小动物。",
    },

    /* ===== 2. 猜谜语 / 脑筋急转弯 ===== */
    {
        5,
        "奇妙动物猜谜会",
        Category::kRiddle,
        "根据生活习性和外形线索，猜猜藏在谜语背后的小动物是谁。",
        5,
        Scene::kIndoor,
        Players::kSolo,
        Style::kBrain,
        "简单",
        "无需材料",
        false,
        "轻松动脑，猜不出来可以要提示哦。",
        3,
        {"先听线索：耳朵长长尾巴短，爱吃萝卜蹦蹦跳（猜一种动物）。",
         "再想一个：身上穿着黑白衣，圆圆滚滚爱吃竹子。",
         "点「陪我玩」，让小智连续出 5 道新谜语，你也可以考考小智！"},
        "请立刻开启连续「儿童动物猜谜」互动：每次只出 1 "
        "道适合孩子的动物谜语，等孩子回答后再给温柔反馈、提示或下一题，至少玩 3~5 轮。",
    },
    {
        6,
        "开心脑筋急转弯",
        Category::kRiddle,
        "跳出平常思维，来几道有趣又好笑的儿童脑筋急转弯。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kBrain,
        "适中",
        "无需材料",
        false,
        "开开心心大笑就好，不用纠结对错。",
        3,
        {"试一试：什么东西越洗越脏？（答案：水！）", "再来一题：什么门永远关不上？（答案：球门！）",
         "点「陪我玩」，让小智出更多好玩的儿童脑筋急转弯轮流猜！"},
        "请立刻开启连续「儿童脑筋急转弯」互动：每次只出 1 "
        "道简单有趣、适合孩子的脑筋急转弯，等孩子回答后给趣味点评再出下一题。",
    },
    {
        7,
        "成语接龙小达人",
        Category::kRiddle,
        "用上一个词的最后一个字接出下一个词语或成语，越接越顺畅。",
        10,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kBrain,
        "适中",
        "无需材料",
        false,
        "接同音字也可以，重在积累好听的词语。",
        3,
        {"先从简单的“一心一意”开始，下一个可以用“意”或同音字开头。",
         "比如：一心一意 → 意气风发 → 发奋图强。",
         "点「陪我玩」和小智轮流接龙，卡壳时小智会悄悄给小提示！"},
        "请立刻和孩子玩「儿童词语/"
        "成语接龙」：先说一个简单的四字成语（允许同音字），等孩子接上后再赞美并继续下一轮，卡壳时温"
        "柔给提示。",
    },
    {
        8,
        "反话大挑战",
        Category::kRiddle,
        "听到一个词立刻说出它的反义词，考验反应力和词汇量。",
        5,
        Scene::kIndoor,
        Players::kSolo,
        Style::kBrain,
        "简单",
        "无需材料",
        false,
        "语速慢慢加快会更好玩。",
        3,
        {"先热身：我说“大”，你说“小”；我说“快”，你说“慢”。",
         "升级一下：热—冷、高—矮、亮—暗、轻—重。",
         "点「陪我玩」，让小智出 10 个词，看看你能连续接对几个！"},
        "请立刻和孩子玩「反义词快问快答」反应挑战：每次说 1 "
        "个简单词，等孩子答出反义词后立刻夸奖并出下一个，逐步稍微提高趣味难度。",
    },

    /* ===== 3. 记忆力和观察力游戏 ===== */
    {
        9,
        "桌上宝物找不同",
        Category::kMemory,
        "记住桌上的几样小物件，闭眼后再睁开，找出哪一样悄悄躲起来了。",
        10,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kBrain,
        "简单",
        "5~6 件日常安全小物（橡皮、积木、勺子、发卡等）",
        true,
        "不要使用细小易误吞零件或尖锐文具。",
        4,
        {"在桌上摆好 5 件小物品，仔细观察 15 秒并大声记住它们的名字。",
         "挑战者闭上眼睛，家长悄悄拿走其中 1 件藏在身后。",
         "睁开眼快速说出少了哪一件，还可以说说它原来摆在哪儿。",
         "互换角色，换孩子来藏东西考考爸爸妈妈！"},
        "孩子在玩桌上找不同记忆游戏，小智可以帮着倒数 15 "
        "秒观察时间，也可以用语言玩“魔法口袋少了一样东西”记忆挑战。",
    },
    {
        10,
        "颜色顺序记忆链",
        Category::kMemory,
        "把颜色或水果按顺序连成一串，每轮多加一个，看你能记住多长。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kBrain,
        "适中",
        "无需材料（也可用彩色积木辅助）",
        false,
        "可以编成画面故事来记，更容易记住哦。",
        3,
        {"第 1 轮先记住 3 个：红苹果、黄香蕉、蓝鲸鱼。",
         "第 2 轮加 1 个：红苹果、黄香蕉、蓝鲸鱼、绿青蛙。",
         "点「陪我玩」，让小智陪你一轮轮加长记忆链条！"},
        "请立刻和孩子玩「词语顺序记忆链」游戏：第 1 轮给 3 个可爱词让孩子复述，成功后再在末尾加 1 "
        "个词继续挑战，不断鼓励。",
    },
    {
        11,
        "窗外风景观察员",
        Category::kMemory,
        "像小小侦探一样看看窗外或公园，找出 5 个平时没注意的小细节。",
        10,
        Scene::kOutdoor,
        Players::kParentChild,
        Style::kQuiet,
        "简单",
        "无需材料",
        true,
        "看窗外时务必远离飘窗边缘，不可探身或攀爬，请家长陪同。",
        4,
        {"站在安全的位置观察周围的树、云朵、建筑或路人。",
         "找出 3 种不同的绿色或 3 种不同形状的云朵。", "数一数能看到的圆形状东西有几个。",
         "把你最喜欢的发现讲给家长或小智听！"},
        "孩子正在做自然观察员游戏，小智可以一步步提问引导孩子描述云朵形状、树叶颜色和周围声音。",
    },
    {
        12,
        "声音辨别小侦探",
        Category::kMemory,
        "闭上眼睛静静倾听周围的声音，猜出声音是从哪里发出来的。",
        5,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kQuiet,
        "简单",
        "无需材料（可用轻敲杯子、翻书、拍手等声音）",
        true,
        "保持声音轻柔，不要在耳边突然发出巨大声响。",
        3,
        {"孩子轻轻闭上眼睛，深呼吸让耳朵变得更灵敏。",
         "家长轻轻制造一种生活声音（如翻书、摇笔袋、轻敲木桌）。",
         "猜出是什么声音，再换孩子出声音让家长猜！"},
        "孩子在玩声音小侦探，小智可以描述生活里各种有趣声音（雨滴、小火车、风铃）让孩子猜并一起模仿"
        "。",
    },

    /* ===== 4. 简单室内运动 ===== */
    {
        13,
        "可爱动物模仿操",
        Category::kSport,
        "学小青蛙跳、小企鹅摇摆、小天鹅伸展，活动全身又开心。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kActive,
        "简单",
        "无需材料（穿防滑袜或光脚在软垫上）",
        false,
        "清理周围玩具和桌角，不要在床或沙发上跳跃。",
        4,
        {"先学长颈鹿慢慢垫起脚尖，双手高高举起伸个大懒腰。",
         "学小企鹅双脚并拢，双手贴在身体两侧左右摇摆走 10 步。",
         "学小青蛙半蹲轻轻向前跳 5 下，落地轻柔像小猫。",
         "最后学蝴蝶张开双臂慢慢深呼吸 3 次放松！"},
        "请带领孩子玩「动物模仿操」：每次说一种小动物并倒数 5 "
        "秒让孩子模仿动作，问孩子像不像，再切换下一种动物。",
    },
    {
        14,
        "小鹤单脚平衡王",
        Category::kSport,
        "像优雅的小白鹤一样单脚站稳，看看左右脚各能坚持几秒。",
        5,
        Scene::kIndoor,
        Players::kSolo,
        Style::kActive,
        "简单",
        "无需材料",
        false,
        "在平坦防滑地面进行，周围避开坚硬家具边角。",
        3,
        {"双臂平举像小飞机翅膀一样帮自己保持平衡。",
         "轻轻抬起右脚，眼睛盯住前方一个不动的小点，数 1 到 10。",
         "换左脚再试一次，稳稳站住就给自己鼓掌吧！"},
        "孩子在玩单脚平衡挑战，小智可以帮孩子有节奏地数秒、加油打气，并增加“眨眨眼/"
        "摸摸鼻子”的小花样。",
    },
    {
        15,
        "废纸团投篮挑战",
        Category::kSport,
        "把旧废纸揉成松软纸团，瞄准纸箱或小篮子练习投篮。",
        15,
        Scene::kIndoor,
        Players::kSolo,
        Style::kActive,
        "适中",
        "3~5 张旧草稿纸、一个空收纳篮或纸箱",
        false,
        "只投轻软的纸团，不要投硬物，投完把纸团收进篮子。",
        4,
        {"把废纸揉成拳头大小的圆纸团，把篮子放在 1 米远处。",
         "站在起投线后，轻轻抛出一道彩虹弧线瞄准篮口。",
         "连投 5 球，数数进了几个；全进的话可以往后退半步！",
         "结束后把纸团放回回收箱，做个环保小能手。"},
        "孩子在玩纸团投篮，小智可以当热情的体育解说员，每投一轮就欢呼鼓励并出个趣味动作（如左手投篮"
        "）。",
    },
    {
        16,
        "客厅直线平衡走",
        Category::kSport,
        "沿着地板缝或纸胶带走直线，像小杂技演员一样稳步前进。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kActive,
        "简单",
        "地板缝或一卷纸胶带",
        false,
        "只在地面平走，切勿踩在椅子或高处练习。",
        3,
        {"在地上找一条笔直的地砖缝，或者贴一条 2 米长的纸胶带。",
         "脚尖贴着脚跟，张开双臂慢慢沿直线向前走到底。",
         "试着头顶一本轻薄小绘本再走一次，看看能不能稳稳送到终点！"},
        "孩子在玩直线平衡走，小智可以假装成探险队长，讲述正在走过彩虹桥的有趣情境。",
    },

    /* ===== 5. 阅读和故事探索 ===== */
    {
        17,
        "三个词编奇幻故事",
        Category::kStory,
        "抽三个毫不相干的词，用想象力把它们串成一个小故事。",
        15,
        Scene::kIndoor,
        Players::kSolo,
        Style::kQuiet,
        "适中",
        "无需材料",
        false,
        "天马行空最棒，没有标准答案。",
        3,
        {"今天的三个魔法词：小刺猬、会飞的雨伞、草莓蛋糕。",
         "先想想故事发生在哪里，小刺猬为什么需要雨伞。",
         "点「陪我玩」，和小智你一句我一句把故事接龙讲完！"},
        "请立刻和孩子玩「三词故事接龙」：先给 3 "
        "个有趣词语并讲出故事开头两句话，邀请孩子接下一句，每轮夸赞孩子的创意并续写下去。",
    },
    {
        18,
        "绘本封面小侦探",
        Category::kStory,
        "挑一本家里的绘本，先不翻开，只看封面猜猜里面讲了什么。",
        15,
        Scene::kIndoor,
        Players::kSolo,
        Style::kQuiet,
        "简单",
        "任意一本儿童绘本或故事书",
        false,
        "在光线充足的桌前阅读，注意保持一尺眼距。",
        4,
        {"从书架挑一本最吸引你的绘本，仔细看封面上的主角和表情。",
         "猜一猜：它现在开心还是着急？接下来会发生什么？",
         "慢慢翻开绘本阅读，看看有哪些地方和你猜的一样！",
         "读完后闭眼休息 20 秒，看看远处放松眼睛。"},
        "孩子正在看绘本，小智可以问孩子封面是什么颜色、主角是谁，然后一起猜剧情，激发阅读兴趣。",
    },
    {
        19,
        "故事结局大改编",
        Category::kStory,
        "选一个熟悉的童话（比如龟兔赛跑），给它想一个全新的快乐结局。",
        15,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kBrain,
        "适中",
        "无需材料",
        false,
        "鼓励友善、合作和幽默的新创意。",
        3,
        {"回忆一下《龟兔赛跑》原来的故事。",
         "如果小兔半路没睡懒觉，而是遇到了需要帮忙的小松鼠会怎样？",
         "点「陪我玩」把你改编的新结局讲给小智，和小智一起演出来！"},
        "请和孩子一起「改编经典童话结局」：先简短提一个童话（如龟兔赛跑或三只小猪），问孩子想怎么改"
        "写，并配合孩子演故事角色。",
    },
    {
        20,
        "小小朗读广播员",
        Category::kStory,
        "挑一首简短儿歌或古诗，用不同角色的声音有感情地读出来。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kQuiet,
        "简单",
        "一首喜欢的儿歌或古诗",
        false,
        "声音清晰自然就好，不要大喊伤嗓子。",
        3,
        {"选一首你喜欢的儿歌或小诗，先轻声读一遍。",
         "试着用“温柔小兔子”和“稳重熊爸爸”两种语气再读一遍。",
         "点「陪我玩」，让小智当听众为你打节拍并夸夸你的表现！"},
        "孩子在当小小广播员朗读，小智可以热情欢迎小广播员出场，听完后认真表扬语气和节奏，并可以一起"
        "接力读一首儿歌。",
    },

    /* ===== 6. 无需道具的小游戏 ===== */
    {
        21,
        "一二三木头人",
        Category::kNoProp,
        "听到“木头人”立刻定格成有趣造型，坚持不动才算过关。",
        10,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kActive,
        "简单",
        "无需材料",
        false,
        "慢走不猛跑，定格时注意脚下站稳防滑倒。",
        3,
        {"由家长或小智当口令员，其他人从房间一头慢慢往前走。",
         "听到“一二三，木头人！”立刻摆出一个搞笑造型定住。",
         "保持 5 秒钟不眨眼不摇晃，看看谁的造型最有趣！"},
        "请和小智一起玩「语音一二三木头人」：你喊口令并指定有趣造型（如小超人、小猫咪），停顿几秒后"
        "问孩子有没有坚持住，然后继续下一轮。",
    },
    {
        22,
        "节奏拍手模仿秀",
        Category::kNoProp,
        "听一段拍手节奏并准确模仿出来，锻炼听觉专注和节奏感。",
        5,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kBrain,
        "简单",
        "无需材料",
        false,
        "轻拍双手就好，不要拍太用力把手拍红。",
        3,
        {"先从 3 拍开始：拍—拍—停—拍。", "慢慢加入拍腿和拍肩，组成 5 拍小节拍。",
         "轮流当小小音乐指挥家，让对方模仿你的原创节奏！"},
        "请陪孩子玩「节奏模仿秀」：用“哒哒、哒、咚咚”的口头拟声节奏让孩子拍手跟着学，每次夸赞后再变"
        "化新节奏。",
    },
    {
        23,
        "趣味知识快问快答",
        Category::kNoProp,
        "探索恐龙、太空、海洋和植物世界的奇妙十万个为什么。",
        10,
        Scene::kIndoor,
        Players::kSolo,
        Style::kBrain,
        "适中",
        "无需材料",
        false,
        "答不对也没关系，每次都能学到新知识！",
        3,
        {"先猜一猜：太阳是行星还是恒星？章鱼有几颗心脏？",
         "想想你最感兴趣的话题：恐龙、宇宙还是海底世界？",
         "点「陪我玩」，让小智开启 5 题趣味科普闯关！"},
        "请立刻开启「儿童科普趣味问答」：每次只出 1 道有趣的自然/太空/动物选择题（给 A/B/C "
        "选项），等孩子答完后用生动一句话解释原理再出下一题。",
    },
    {
        24,
        "手指操灵活小魔法",
        Category::kNoProp,
        "跟着口诀动动十根小手指，既放松眼睛又让双手更灵活。",
        5,
        Scene::kIndoor,
        Players::kSolo,
        Style::kHandsOn,
        "简单",
        "无需材料",
        false,
        "动作轻柔舒展，写字画画累了最适合做。",
        3,
        {"双手握拳再突然张开，像夜空绽放小烟花，重复 5 次。",
         "大拇指依次轻轻点碰食指、中指、无名指和小指，再倒着点回来。",
         "左手比“1”右手比“2”，拍一下手立刻互换，试试能连续换几次！"},
        "请带领孩子做「趣味手指操」：一步步喊口令陪孩子练习手指点碰和左右手互换挑战，气氛轻松欢乐"
        "。",
    },

    /* ===== 7. 亲子互动游戏 ===== */
    {
        25,
        "你说我画默契赛",
        Category::kParentChild,
        "一个人用语言描述图案，另一个人不看原图凭描述画出来，笑声满满。",
        15,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kHandsOn,
        "适中",
        "两张白纸、两支笔",
        true,
        "描述时多用“上面、左边、圆圆的”等方位词，锻炼表达力。",
        4,
        {"两人背靠背坐好，描述者先悄悄画一个简单图形（如小房子加太阳）。",
         "描述者只能用嘴巴说步骤，不能说出图形名字。",
         "画画的人跟着指令画，画完后把两张画并排揭晓答案！", "哈哈大笑后再互换角色玩一轮！"},
        "孩子和家长在玩「你说我画」，小智可以出个秘密题目（如小船、机器人）并帮着提醒用方位词描述"
        "。",
    },
    {
        26,
        "家庭小小采访官",
        Category::kParentChild,
        "拿起“小话筒”采访爸爸妈妈，听听他们小时候最有趣的回忆。",
        15,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kQuiet,
        "简单",
        "无需材料（可用玩具或卷纸筒当小话筒）",
        true,
        "认真倾听对方说完再问下一个问题哦。",
        4,
        {"准备 3 个采访问题：小时候最爱玩什么？最怕什么？最得意的事是什么？",
         "礼貌地向“受访嘉宾”问好，开始你的专访。", "听完后说说你最惊讶的一个小故事。",
         "也可以让爸爸妈妈反过来采访你今天的开心事！"},
        "孩子在当家庭小记者，小智可以帮孩子想 3 "
        "个有趣又温暖的采访问题，采访完后一起总结今天的报道。",
    },
    {
        27,
        "户外色彩寻宝队",
        Category::kParentChild,
        "在小区或公园散步时，按彩虹颜色顺序找出对应颜色的自然景物。",
        30,
        Scene::kOutdoor,
        Players::kParentChild,
        Style::kActive,
        "简单",
        "无需材料",
        true,
        "户外请牵好家长手，远离马路、水边和陌生花草不乱摘。",
        4,
        {"和家长约定今天要找齐“红、黄、绿、蓝”四种颜色。",
         "边散步边用眼睛寻宝，找到后大声指出来并说出名字。", "说说每种颜色里你最喜欢哪一个发现。",
         "回家后还可以把找到的宝藏画成一张彩虹地图！"},
        "孩子和家长准备玩色彩寻宝，小智可以发布“彩虹寻宝任务卡”，每次给一个颜色挑战并听孩子汇报收获"
        "。",
    },
    {
        28,
        "影子剧场故事会",
        Category::kParentChild,
        "在光线柔和的墙面上用手电筒照出小手影子，一起演一场迷你皮影戏。",
        15,
        Scene::kIndoor,
        Players::kParentChild,
        Style::kHandsOn,
        "适中",
        "一只儿童手电筒（或台灯）、一面浅色墙",
        true,
        "切勿用手电筒直射眼睛，请在家长陪伴下使用灯具。",
        4,
        {"由家长把台灯或手电筒稳稳照向浅色白墙（绝不照眼睛）。",
         "试试用手比出小狗、展翅小鸟和小兔子耳朵的影子。",
         "给两只小影子起名字，轮流配音演一段相遇小故事。", "演完谢幕鞠躬，记得及时开灯保护眼睛！"},
        "孩子和家长在玩影子剧场，小智可以当旁白配音员，顺着小狗、小鸟和小兔子的互动即兴编一段温馨故"
        "事。",
    },
};

constexpr int kLibrarySize = static_cast<int>(sizeof(kLibrary) / sizeof(kLibrary[0]));

constexpr const char* kEncouragements[] = {
    "太棒啦！你专注地完成了一次有趣的挑战，为你点赞！",
    "哇，做得真认真！每一次尝试都会让你变得更厉害！",
    "耶！挑战成功！你的好奇心和动手能力真闪亮！",
    "真了不起！开开心心玩完这一项，休息一下喝口水吧！",
    "好厉害呀！能坚持把步骤做完，你已经是个小小探险家啦！",
};

#ifndef ESP_PLATFORM
std::string SimStoragePath() {
    const char* appdata = std::getenv("APPDATA");
    std::string dir =
        (appdata != nullptr && appdata[0] != '\0') ? (std::string(appdata) + "\\xiaozhi-sim") : ".";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir + "\\ideabox.dat";
}
#endif

bool MatchesFilter(const Activity& a, const Filter& f) {
    if (f.duration_min > 0 && a.duration_min != f.duration_min) {
        return false;
    }
    if (f.scene != Scene::kAny && a.scene != f.scene) {
        return false;
    }
    if (f.players != Players::kAny && a.players != f.players) {
        return false;
    }
    if (f.style != Style::kAny && a.style != f.style) {
        return false;
    }
    return true;
}

}  // namespace

IdeaBoxApp& IdeaBoxApp::GetInstance() {
    static IdeaBoxApp instance;
    return instance;
}

int IdeaBoxApp::LibraryCount() { return kLibrarySize; }

int IdeaBoxApp::ArtIdForActivity(int activity_id) {
    switch (activity_id) {
        case 1:
            return 0; /* 纸飞机飞行大赛 -> kPlane */
        case 2:
        case 25:
            return 1; /* 图形大变身涂鸦 / 你说我画 -> kDoodle */
        case 3:
        case 16:
            return 2; /* 积木小桥 / 直线平衡走 -> kBlocks */
        case 4:
        case 27:
            return 3; /* 树叶拓印 / 户外色彩寻宝 -> kLeaf */
        case 5:
        case 8:
        case 23:
            return 4; /* 动物猜谜 / 反话 / 趣味问答 -> kRiddle */
        case 6:
        case 7:
        case 24:
            return 5; /* 脑筋急转弯 / 成语接龙 / 手指操 -> kBrain */
        case 9:
        case 10:
            return 6; /* 桌上找不同 / 颜色记忆链 -> kMemory */
        case 11:
        case 12:
        case 20:
        case 22:
            return 7; /* 窗外观察 / 声音侦探 / 朗读 / 拍手节奏 -> kWindow */
        case 13:
        case 14:
        case 21:
            return 8; /* 动物模仿操 / 单脚平衡 / 一二三木头人 -> kSport */
        case 15:
            return 9; /* 废纸团投篮 -> kBasket */
        case 17:
        case 18:
        case 19:
        case 26:
            return 10; /* 三词故事 / 绘本侦探 / 改编结局 / 家庭采访 -> kStory */
        case 28:
            return 11; /* 影子剧场 -> kShadow */
        default:
            return 0;
    }
}

const char* IdeaBoxApp::CategoryName(Category cat) {
    switch (cat) {
        case Category::kCraft:
            return "手工绘画";
        case Category::kRiddle:
            return "猜谜急转弯";
        case Category::kMemory:
            return "记忆观察";
        case Category::kSport:
            return "室内运动";
        case Category::kStory:
            return "故事阅读";
        case Category::kNoProp:
            return "无道具游戏";
        case Category::kParentChild:
            return "亲子互动";
    }
    return "趣味活动";
}

const char* IdeaBoxApp::SceneName(Scene scene) {
    switch (scene) {
        case Scene::kIndoor:
            return "室内";
        case Scene::kOutdoor:
            return "户外";
        case Scene::kAny:
            return "不限";
    }
    return "不限";
}

const char* IdeaBoxApp::PlayersName(Players players) {
    switch (players) {
        case Players::kSolo:
            return "独自";
        case Players::kParentChild:
            return "亲子";
        case Players::kAny:
            return "不限";
    }
    return "不限";
}

const char* IdeaBoxApp::StyleName(Style style) {
    switch (style) {
        case Style::kQuiet:
            return "安静";
        case Style::kActive:
            return "运动";
        case Style::kBrain:
            return "动脑";
        case Style::kHandsOn:
            return "动手";
        case Style::kAny:
            return "不限";
    }
    return "不限";
}

long long IdeaBoxApp::CurrentDayKey() {
    const time_t now = time(nullptr);
    struct tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &now) != 0) {
        return 0;
    }
#else
    if (localtime_r(&now, &tmv) == nullptr) {
        return 0;
    }
#endif
    return static_cast<long long>(tmv.tm_year + 1900) * 1000LL + tmv.tm_yday;
}

std::string IdeaBoxApp::CurrentTimeHm() {
    const time_t now = time(nullptr);
    struct tm tmv{};
#ifdef _WIN32
    if (localtime_s(&tmv, &now) != 0) {
        return "--:--";
    }
#else
    if (localtime_r(&now, &tmv) == nullptr) {
        return "--:--";
    }
#endif
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
    return buf;
}

void IdeaBoxApp::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) {
        return;
    }
    initialized_ = true;
    rng_state_ ^= static_cast<uint32_t>(time(nullptr));
    if (rng_state_ == 0) {
        rng_state_ = 0x2468ACE1u;
    }
    LoadLocked();
    if (current_id_ == 0) {
        PickLocked(nullptr);
    }
    ESP_LOGI(kTag, "IdeaBox ready: %d offline activities, completed=%d", kLibrarySize,
             total_completed_);
}

const Activity* IdeaBoxApp::FindById(int id) const {
    for (int i = 0; i < kLibrarySize; ++i) {
        if (kLibrary[i].id == id) {
            return &kLibrary[i];
        }
    }
    return nullptr;
}

const Activity& IdeaBoxApp::PickLocked(bool* fell_back_to_all) {
    if (fell_back_to_all != nullptr) {
        *fell_back_to_all = false;
    }
    std::vector<int> candidates;
    candidates.reserve(kLibrarySize);
    for (int i = 0; i < kLibrarySize; ++i) {
        if (MatchesFilter(kLibrary[i], filter_)) {
            candidates.push_back(i);
        }
    }
    if (candidates.empty()) {
        if (fell_back_to_all != nullptr) {
            *fell_back_to_all = true;
        }
        for (int i = 0; i < kLibrarySize; ++i) {
            candidates.push_back(i);
        }
    }

    /* 过滤掉最近推荐过的活动，尽量避免短时间重复 */
    std::vector<int> fresh;
    fresh.reserve(candidates.size());
    for (int idx : candidates) {
        const int id = kLibrary[idx].id;
        if (std::find(recent_ids_.begin(), recent_ids_.end(), id) == recent_ids_.end()) {
            fresh.push_back(idx);
        }
    }
    const std::vector<int>& pool = fresh.empty() ? candidates : fresh;

    /* 轻量 xorshift32 伪随机（离线零依赖） */
    uint32_t x = rng_state_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state_ = (x == 0) ? 0x13579BDFu : x;

    int chosen_idx = pool[rng_state_ % pool.size()];
    if (pool.size() > 1 && kLibrary[chosen_idx].id == current_id_) {
        chosen_idx = pool[(rng_state_ + 1) % pool.size()];
    }

    current_id_ = kLibrary[chosen_idx].id;
    stage_ = Stage::kRecommend;
    in_challenge_ = false;
    challenge_step_ = 0;

    recent_ids_.push_back(current_id_);
    while (recent_ids_.size() > kRecentHistoryCap) {
        recent_ids_.erase(recent_ids_.begin());
    }
    ++revision_;
    return kLibrary[chosen_idx];
}

const Activity& IdeaBoxApp::Current() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_) {
        initialized_ = true;
        LoadLocked();
    }
    if (const Activity* a = FindById(current_id_)) {
        return *a;
    }
    return PickLocked(nullptr);
}

const Activity& IdeaBoxApp::RecommendNext(bool* fell_back_to_all) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_) {
        initialized_ = true;
        LoadLocked();
    }
    return PickLocked(fell_back_to_all);
}

void IdeaBoxApp::SetFilter(const Filter& filter) {
    std::lock_guard<std::mutex> lock(mutex_);
    filter_ = filter;
    PickLocked(nullptr);
}

Filter IdeaBoxApp::GetFilter() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return filter_;
}

void IdeaBoxApp::ResetFilter() {
    std::lock_guard<std::mutex> lock(mutex_);
    filter_ = Filter{};
    PickLocked(nullptr);
}

Stage IdeaBoxApp::CurrentStage() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stage_;
}

void IdeaBoxApp::SetStage(Stage stage) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stage_ != stage) {
        stage_ = stage;
        in_challenge_ = (stage == Stage::kChallenge);
        if (stage != Stage::kChallenge) {
            challenge_step_ = 0;
        }
        ++revision_;
    }
}

void IdeaBoxApp::EnterPlay() {
    std::lock_guard<std::mutex> lock(mutex_);
    stage_ = Stage::kPlay;
    in_challenge_ = false;
    ++revision_;
}

void IdeaBoxApp::StartChallenge() {
    std::lock_guard<std::mutex> lock(mutex_);
    stage_ = Stage::kChallenge;
    in_challenge_ = true;
    challenge_step_ = 0;
    ++revision_;
}

bool IdeaBoxApp::InChallenge() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return in_challenge_;
}

int IdeaBoxApp::ChallengeStep() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return challenge_step_;
}

void IdeaBoxApp::NextStep() {
    std::lock_guard<std::mutex> lock(mutex_);
    const Activity* a = FindById(current_id_);
    const int max_step = (a != nullptr && a->step_count > 0) ? (a->step_count - 1) : 0;
    if (challenge_step_ < max_step) {
        stage_ = Stage::kChallenge;
        in_challenge_ = true;
        ++challenge_step_;
        ++revision_;
    }
}

void IdeaBoxApp::PrevStep() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (challenge_step_ > 0) {
        stage_ = Stage::kChallenge;
        in_challenge_ = true;
        --challenge_step_;
        ++revision_;
    }
}

void IdeaBoxApp::ExitChallenge() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (in_challenge_ || stage_ != Stage::kRecommend) {
        stage_ = Stage::kRecommend;
        in_challenge_ = false;
        challenge_step_ = 0;
        ++revision_;
    }
}

std::string IdeaBoxApp::MarkCurrentCompleted() {
    std::lock_guard<std::mutex> lock(mutex_);
    const Activity* a = FindById(current_id_);
    const long long today = CurrentDayKey();
    if (today_day_key_ != today) {
        today_day_key_ = today;
        today_completed_ = 0;
    }
    ++total_completed_;
    ++today_completed_;
    stage_ = Stage::kCelebrate;
    in_challenge_ = false;
    challenge_step_ = 0;

    if (a != nullptr) {
        CompletionRecord rec;
        rec.activity_id = a->id;
        rec.title = a->title;
        rec.day_key = today;
        rec.time_str = CurrentTimeHm();
        recent_completions_.insert(recent_completions_.begin(), std::move(rec));
        if (recent_completions_.size() > kMaxSavedCompletions) {
            recent_completions_.resize(kMaxSavedCompletions);
        }
    }
    SaveLocked();
    const size_t n = sizeof(kEncouragements) / sizeof(kEncouragements[0]);
    last_praise_ = kEncouragements[static_cast<size_t>(total_completed_) % n];
    ++revision_;

    return last_praise_;
}

std::string IdeaBoxApp::LastPraise() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_praise_;
}

Stats IdeaBoxApp::GetStats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Stats s;
    s.total_completed = total_completed_;
    s.today_completed = (today_day_key_ == CurrentDayKey()) ? today_completed_ : 0;
    s.recent = recent_completions_;
    return s;
}

unsigned IdeaBoxApp::Revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void IdeaBoxApp::LoadLocked() {
    std::string raw;
#ifdef ESP_PLATFORM
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) == ESP_OK) {
        size_t len = 0;
        if (nvs_get_str(handle, kNvsKey, nullptr, &len) == ESP_OK && len > 1 && len <= 512) {
            raw.resize(len);
            if (nvs_get_str(handle, kNvsKey, raw.data(), &len) == ESP_OK) {
                while (!raw.empty() && raw.back() == '\0') {
                    raw.pop_back();
                }
            } else {
                raw.clear();
            }
        }
        nvs_close(handle);
    }
#else
    std::ifstream ifs(SimStoragePath());
    if (ifs.is_open()) {
        std::ostringstream oss;
        oss << ifs.rdbuf();
        raw = oss.str();
    }
#endif
    if (raw.empty()) {
        return;
    }
    /* 格式：total|day_key|today|id@HH:MM,id@HH:MM,... */
    std::istringstream iss(raw);
    std::string tok;
    if (std::getline(iss, tok, '|')) {
        total_completed_ = std::max(0, std::atoi(tok.c_str()));
    }
    if (std::getline(iss, tok, '|')) {
        today_day_key_ = std::strtoll(tok.c_str(), nullptr, 10);
    }
    if (std::getline(iss, tok, '|')) {
        today_completed_ = std::max(0, std::atoi(tok.c_str()));
    }
    recent_completions_.clear();
    if (std::getline(iss, tok, '|')) {
        std::istringstream list(tok);
        std::string item;
        while (std::getline(list, item, ',')) {
            const auto at = item.find('@');
            if (at == std::string::npos) {
                continue;
            }
            const int id = std::atoi(item.substr(0, at).c_str());
            const Activity* act = FindById(id);
            if (act == nullptr) {
                continue;
            }
            CompletionRecord rec;
            rec.activity_id = id;
            rec.title = act->title;
            rec.day_key = today_day_key_;
            rec.time_str = item.substr(at + 1);
            recent_completions_.push_back(std::move(rec));
            if (recent_completions_.size() >= kMaxSavedCompletions) {
                break;
            }
        }
    }
}

void IdeaBoxApp::SaveLocked() {
    std::ostringstream oss;
    oss << total_completed_ << '|' << today_day_key_ << '|' << today_completed_ << '|';
    for (size_t i = 0; i < recent_completions_.size(); ++i) {
        if (i > 0) {
            oss << ',';
        }
        oss << recent_completions_[i].activity_id << '@' << recent_completions_[i].time_str;
    }
    const std::string encoded = oss.str();
#ifdef ESP_PLATFORM
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &handle) == ESP_OK) {
        esp_err_t err = nvs_set_str(handle, kNvsKey, encoded.c_str());
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "save stats failed: %s", esp_err_to_name(err));
        }
    }
#else
    std::ofstream ofs(SimStoragePath(), std::ios::trunc);
    if (ofs.is_open()) {
        ofs << encoded;
    }
#endif
}

}  // namespace ideabox
