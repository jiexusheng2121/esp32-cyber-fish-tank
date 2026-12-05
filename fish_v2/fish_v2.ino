/*
 * ============================================================
 *  赛博养鱼 · v2 升级版（240x320 ILI9341 / ESP32-C3）
 * ------------------------------------------------------------
 *  v1 -> v2 新增:
 *    1. 进食动画: 张嘴 -> 食物被吸进嘴 -> 咀嚼 -> 满足冒泡
 *    2. 螃蟹: 在缸底左右爬, 会去吃沉底的残渣
 *    3. 残渣: 没被吃掉的鱼食落到底, 慢慢消失
 *    4. 水母: 每隔一阵从缸底浮上来, 飘到水面就散
 *    5. 水草开花: 草尖偶尔冒一朵小花
 *    6. 饿/饱: 决定鱼的游速和身子长短
 *    7. 投食时水面起涟漪
 *  投喂: 磁铁卡片靠近缸顶(霍尔 A3144) 或 按板上 BOOT 键
 * ------------------------------------------------------------
 *  v2.1 修正闪烁:
 *    原来每帧先 fillScreen(全黑) 再一个个画字 -> 屏幕先黑屏再慢慢长出来
 *    现在整帧画在内存(离屏缓冲)里, 再一次性推给屏, 永远显示完整画面
 *    同时去掉 delay(40), 帧率 8fps -> 约 25fps
 * ------------------------------------------------------------
 *  v2.6 追平参考视频的三件事:
 *    1) 抗锯齿: 换成 12x16 4-bit 灰度字模(16 级透明度), 边缘不再锯齿
 *    2) 帧率  : 只把「两帧里动过的格子」推给屏, 帧时间 33ms -> 约 6ms
 *    3) 身体起伏: 鱼的每个字按 sin 相位错开 y, 尾巴摆幅最大 -> 游起来是活的
 *    4) 追食放缓: 216px/s -> 78px/s 且靠近时减速, 吸食/咀嚼都拉长
 * ------------------------------------------------------------
 *  v2.5 亚像素运动(参考 B 站 全然不满 的 ASCII 鱼缸):
 *    鱼/气泡/鱼食 不再吸附到 12x18 的格子上, 改成按像素落点
 *    原来一格一跳(水平 12px / 垂直 18px), 现在每帧移 1~3px -> 连续
 * ------------------------------------------------------------
 *  v2.4 竖屏 + 修糊字（字体和鱼都保持原样）:
 *    字还是 FreeMono9pt7b, 鱼还是 ><((((o>, 只把格子改对:
 *    这个字体字宽步进 11、行高 18, 原来只给了 10x13 的格子,
 *    每个字都压到隔壁格子上 -> 糊成一片。
 *    现在 12x18 一格, 网格 20x17, 竖屏 rotation=0
 * ============================================================
 */

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include "font4.h"   // 12x16 4-bit 抗锯齿字模

// ---------------- 屏幕 / 引脚 ----------------
#define TFT_CS   7
#define TFT_DC   5
#define TFT_RST  3
#define PIN_SCK  4
#define PIN_MOSI 6
#define PIN_MISO 2

Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);

// ---------------- 字符格子 ----------------
// 格子必须 >= 字体的度量: FreeMono9pt7b 字宽步进 11、行高 18
// 之前给 10x13 就是在这儿糊掉的 —— 每个字都压到隔壁格子里
// 字模是 12x16 抗锯齿字形, 格子正好等于字形 -> 240/12=20 列, 320/16=20 行
#define CW 12
#define CH 16
#define GW 20
#define GH 20

#define FISH_N   2
#define FOOD_N   16
#define BUB_N    14
#define CRUMB_N  6

#define BOOT_PIN 9
#define HALL_PIN 10

#define COL_FISH   tft.color565(110, 232, 255)
#define COL_FAR    tft.color565(46, 118, 140)
#define COL_FOOD   tft.color565(255, 190, 66)
#define COL_CRUMB  tft.color565(150, 110, 50)
#define COL_BUB    tft.color565(120, 190, 255)
#define COL_PLANT  tft.color565(78, 220, 130)
#define COL_FLOWER tft.color565(255, 140, 190)
#define COL_TXT    tft.color565(226, 226, 232)
#define COL_SAND   tft.color565(46, 64, 76)
#define COL_CRAB   tft.color565(255, 120, 90)
#define COL_WHALE  tft.color565(120, 175, 235)
#define COL_DEAD   tft.color565(130, 140, 150)
#define COL_ZZZ    tft.color565(255, 255, 255)   // 打盹的 z：纯白（蓝色贴黑底太暗）

typedef char     Grid[GH][GW];
typedef uint16_t ColGrid[GH][GW];
Grid    g;
ColGrid c;

// ---------------- 离屏缓冲（解决闪烁） ----------------
// 原来的做法是每帧先 tft.fillScreen(黑) 再一个个画字：
// 屏幕在几十毫秒里先全黑、再慢慢长出来 -> 眼睛看到的就是"一直闪"。
// 现在改成：整帧先在内存里画好，再一次性推给屏，屏幕上永远是完整的一帧。
#define ROT 0                 // 竖屏。画面上下颠倒就改成 2
#define SCW (GW * CW)         // 240
#define SCH (GH * CH)         // 320
#define OY  0
// 整帧缓冲：用静态数组而不是 malloc。
// ESP32-C3 上 new/malloc 150KB 会因为「没有足够大的连续块」失败
// (实测 heap 285KB 空闲, 但 153KB 的单块拿不到) —— 静态数组由链接器保证连续。
static uint16_t frameBuf[(size_t)SCW * SCH];
bool  prevValid = false;      // 降级路径：上一帧的格子内容
char  pG[GH][GW];
uint16_t pC[GH][GW];
uint8_t dcell[GH][GW];   // 这一帧画过的格子
uint8_t dprev[GH][GW];   // 上一帧画过的格子
bool    gMark = true;    // 当前这次绘制要不要记脏

enum { F_SWIM = 0, F_SUCK = 1, F_CHEW = 2, F_HAPPY = 3 };

#define WEED_N 4
struct Weed { float x; uint8_t h; };
static Weed weeds[WEED_N];

struct Fish {
  float   x, y;
  int8_t  dir;
  float   full, t;
  uint8_t frame;
  uint8_t state;
  float   stT;       // 当前状态剩余时间
  int8_t  foodIdx;   // 正在吃的食物下标
  float   belly;     // 0..1 平滑体型
  float   chewT;
  bool    mouthOpen;
  float   suckT;     // 吸入进度计时
  float   sx, sy;    // 被吸食物的起点
  float   spd;       // 当前实际速度(平滑用)
  float   tgtT;      // 盯着同一粒食物追了多久
  float   giveUpT;   // 放弃冷却
  float   yGoal;     // 想去的水层
  bool    hasGoal;
  float   bubT;      // 下次自己吐泡泡的倒计时
  float   closeT;    // 和另一条鱼并排贴着的持续时间
  float   sepCD;     // 被挤开后的冷却（防止每帧都改目标 -> 抽风）
  uint8_t evt;       // 正在发生的偶发事件 (0=无)
  float   evtT;      // 事件剩余时间 / 下次事件倒计时
  bool    dead;      // 假死：翻肚皮
  float   napCD;     // 下次允许打盹的倒计时（睡完要隔很久才再睡）
};

struct Food  { float x, y, vy; bool live; int8_t owner; float ownerT; };  // owner: 谁认领了这粒
struct Bub   { float x, y, vy; bool live; uint8_t sz; };
struct Crumb { float x, life; bool live; };
struct Crab  { float x, vx, t, eatT; float pauseT, clawT, fleeT; };
// 水母删了，换成一条小鲸鱼
struct Whale {
  float x, y, t, spd, yGoal;
  float spoutT;    // 喷水剩余时间
  float songT;     // 下次唱歌倒计时
  int8_t dir;
};

Fish   fish[FISH_N];
Food   foods[FOOD_N];
Bub    bubs[BUB_N];
Crumb  crumbs[CRUMB_N];
Crab   crab;
static int8_t sepSign[FISH_N][FISH_N];   // 推开方向带迟滞，避免 |dy|≈0 时每帧翻面
Whale  whale = { 3.0f, 9.0f, 0, 1.2f, 9.0f, 0, 12.0f, 1 };

float nowSec = 0;
float lastFeedSec = 0;      // 上次喂食（秒），用来判断"饿死了"
#define DEAD_AFTER 10800.0f // 多久不喂就"假死"（3 小时）
float ripple = 0;
unsigned long lastFeedMs = 0;

char  popText[12] = "";
float popX, popY, popLife = 0;

// ================================================================
uint16_t fishColor(int i) { (void)i; return COL_FISH; }


int fishLen(int i) {
  // 身子几节: 饿的时候 2 节, 吃饱 4 节
  return 2 + (int)(fish[i].belly * 2.6f);
}

float fishMouthX(int i) {
  int len = fishLen(i);
  // 鱼身布局: > < ( ( ( ( o >   ——  o 是眼睛, 最外侧那个才是嘴
  return (fish[i].dir > 0) ? (fish[i].x + 3 + len) : (fish[i].x);
}

void putc1(int x, int y, char ch, uint16_t col) {
  if (x < 0 || x >= GW || y < 0 || y >= GH) return;
  g[y][x] = ch;
  c[y][x] = col;
}

void puts1(int x, int y, const char *s, uint16_t col) {
  for (int i = 0; s[i]; i++) putc1(x + i, y, s[i], col);
}

// sz: 0=小 .  1=中 o  2=大 O —— 让泡泡有大有小
void addBub(float x, float y, float vy, uint8_t sz) {
  for (int i = 0; i < BUB_N; i++)
    if (!bubs[i].live) {
      bubs[i].live = true; bubs[i].x = x; bubs[i].y = y;
      bubs[i].vy = vy * (0.7f + 0.3f * sz);   // 大的浮得稍快
      bubs[i].sz = sz;
      return;
    }
}

// 鱼/鲸鱼吐泡泡：一次 1~3 个，大小随机
void spitBub(float x, float y) {
  int n = 1 + random(0, 3);
  for (int k = 0; k < n; k++) {
    uint8_t sz = (uint8_t)random(0, 3);
    addBub(x + (float)random(-1, 2) * 0.7f, y - (float)k * 0.45f,
           -(0.8f + random(0, 10) / 10.0f), sz);
  }
}

void addCrumb(float x) {
  for (int i = 0; i < CRUMB_N; i++)
    if (!crumbs[i].live) {
      crumbs[i].live = true; crumbs[i].x = x; crumbs[i].life = 14.0f;
      return;
    }
}

// ================================================================
void feed() {
  if (millis() - lastFeedMs < 600) return;
  lastFeedMs = millis();
  lastFeedSec = nowSec;
  // 喂食 = 复活
  bool woke = false;
  for (int i = 0; i < FISH_N; i++)
    if (fish[i].dead) {
      fish[i].dead = false; fish[i].full = 55.0f; fish[i].state = F_SWIM;
      fish[i].evt = 0; fish[i].evtT = 18.0f;
      woke = true;
    }
  if (woke) {
    popX = GW / 2 - 2; popY = 3; popLife = 1.6f;
    strcpy(popText, "*!*");
  }
  int made = 0;
  for (int i = 0; i < FOOD_N && made < 4; i++) {
    if (!foods[i].live) {
      foods[i].live = true;
      foods[i].x  = GW / 2 + random(-5, 6);
      foods[i].y  = 1;
      foods[i].vy = 0.55f + random(0, 7) / 10.0f;   // 0.55~1.25 格/秒，慢慢沉
      foods[i].owner = -1;                          // 还没人认领
      foods[i].ownerT = 0;
      made++;
    }
  }
  popX = GW / 2 - 3; popY = 1; popLife = 1.0;
  strcpy(popText, "*plop*");
  ripple = 0.9;
}

// ================================================================
void setup() {
  Serial.begin(115200);
  delay(400);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  pinMode(HALL_PIN, INPUT_PULLUP);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, TFT_CS);
  SPI.setFrequency(40000000);

  tft.begin();
  tft.setRotation(ROT);
  tft.fillScreen(ILI9341_BLACK);
  tft.setTextWrap(false);

  // ---- 开离屏缓冲（240x320x2 = 150 KB，C3 的 RAM 够） ----
  Serial.printf("[fish] reset=%d heap=%u buffer=%uB\n",
                (int)esp_reset_reason(), (unsigned)ESP.getFreeHeap(),
                (unsigned)sizeof(frameBuf));
  memset(dprev, 0xFF, sizeof(dprev));   // 第一帧整屏推一次



  randomSeed(analogRead(0));
  for (int i = 0; i < FISH_N; i++) {
    fish[i].x   = 2 + i * 6;
    fish[i].y   = 3 + i * 7;
    fish[i].dir = (i % 2) ? -1 : 1;
    fish[i].full = 60;
    fish[i].t = i * 2.0;
    fish[i].frame = 0;
    fish[i].state = F_SWIM;
    fish[i].stT = 0;
    fish[i].foodIdx = -1;
    fish[i].belly = 0.6;
    fish[i].chewT = 0;
    fish[i].mouthOpen = false;
    fish[i].suckT = 0;
    fish[i].sx = fish[i].sy = 0;
    fish[i].spd = 3.0f;
    fish[i].tgtT = 0;
    fish[i].giveUpT = 0;
    fish[i].yGoal = 3.0f + (float)(i * 4);
    fish[i].hasGoal = true;
    fish[i].bubT = 1.0f + (float)i * 1.7f;    // 错开吐泡泡的时间
    fish[i].closeT = 0;
    fish[i].evt = 0;
    fish[i].evtT = 5.0f + (float)i * 7.0f;    // 两条鱼的事件错开
    fish[i].napCD = 90.0f + (float)i * 120.0f;  // 开机后 1.5 / 3.5 分钟才允许打盹
    fish[i].dead = false;
  }
  // 水草：位置固定，摆动改成像素级实时画（原来按格跳，很硬）
  for (int w = 0; w < WEED_N; w++) {
    weeds[w].x = 1.0f + (float)(w * 5);
    weeds[w].h = (uint8_t)(4 + (w * 5) % 4);
  }
  for (int i = 0; i < FOOD_N; i++)  foods[i].live  = false;
  for (int i = 0; i < BUB_N; i++)   bubs[i].live   = false;
  for (int i = 0; i < CRUMB_N; i++) crumbs[i].live = false;

  crab.x = 4; crab.vx = 1.0f; crab.t = 0; crab.eatT = 0;
  crab.pauseT = 0; crab.clawT = 0; crab.fleeT = 0;
  whale.x = 3.0f; whale.y = 9.0f; whale.t = 0; whale.spd = 1.2f;
  whale.yGoal = 9.0f; whale.spoutT = 0; whale.songT = 12.0f; whale.dir = 1;
}

// ================================================================
void updateFish(int i, float dt) {
  Fish &f = fish[i];

  // 假死：停下来，慢慢浮到水面（外形/颜色不变，只有眼睛是 x）
  if (f.dead) {
    f.y += (2.0f - f.y) * min(1.0f, 1.2f * dt);
    f.spd = 0;
    f.t += dt * 0.5f;
    return;
  }

  // 时不时自己吐一串泡泡（原来是每帧随机喷，太密）
  f.bubT -= dt;
  if (f.bubT <= 0) {
    f.bubT = 3.5f + random(0, 500) / 100.0f;          // 3.5~8.5 秒
    if (nowSec > 1.5f) spitBub(fishMouthX(i), f.y);
  }

  float targetBelly = f.full / 100.0f;
  f.belly += (targetBelly - f.belly) * min(1.0f, 3.0f * dt);

  // ---------- 吸入 ----------
  if (f.state == F_SUCK) {
    // 0.45 秒的"吸"：食物从落点加速飞进嘴里
    f.stT -= dt;
    if (f.foodIdx < 0 || !foods[f.foodIdx].live) {
      f.state = F_SWIM; f.foodIdx = -1; f.mouthOpen = false;
    } else if (f.stT <= 0) {
      f.state = F_SWIM; f.foodIdx = -1; f.mouthOpen = false;
    } else {
      f.suckT += dt;
      float t = f.suckT / 0.60f;
      if (t > 1.0f) t = 1.0f;
      float e = t * t;                       // 越吸越快
      float mx = fishMouthX(i);
      foods[f.foodIdx].x = f.sx + (mx    - f.sx) * e;
      foods[f.foodIdx].y = f.sy + (f.y   - f.sy) * e;
      f.mouthOpen = true;
      if (t >= 1.0f) {
        foods[f.foodIdx].live = false;
        f.foodIdx = -1;
        f.full = min(100.0f, f.full + 24.0f);
        f.state = F_CHEW;
        f.stT = 0.70f;
        f.chewT = 0;
        f.mouthOpen = true;
        popX = f.x; popY = f.y - 2; popLife = 1.2f;
        strcpy(popText, "*crunch*");
      }
    }
    f.frame = ((int)(nowSec * 3) + i) % 2;
    return;
  }

  // ---------- 咀嚼 ----------
  if (f.state == F_CHEW) {
    f.stT -= dt;
    f.chewT += dt;
    // 慢慢嚼：每 0.14 秒合一次嘴（原来 9Hz，快得像抽筋）
    f.mouthOpen = ((int)(f.chewT / 0.14f) % 2) == 0;
    // 关键：不要定住。保持 30% 速度往前滑，像真的边嚼边游
    // 速度平滑衰减到 1.6（不再从 5.2 直接掉到 2.4，那一下就是"卡"的感觉）
    f.spd += (1.2f - f.spd) * min(1.0f, 5.0f * dt);
    f.x += f.dir * f.spd * dt;
    f.y += sin(f.t * 1.2f) * 0.9f * dt;
    if (f.x < 1) f.x = 1;
    if (f.x > GW - 10) f.x = GW - 10;
    if (f.y < 2) f.y = 2;
    if (f.y > GH - 3) f.y = GH - 3;
    f.t += dt * 2.2f;
    f.frame = ((int)(nowSec * 3) + i) % 2;
    if (f.stT <= 0) {
      f.state = F_HAPPY; f.stT = 0.9f; f.mouthOpen = false;
      if (random(100) < 30) {                       // 偶尔打个嗝
        spitBub(fishMouthX(i), f.y);
        popX = f.x; popY = f.y - 2; popLife = 1.4f;
        strcpy(popText, "*burp*");
      }
    }
    return;
  }

  // ---------- 满足 ----------
  if (f.state == F_HAPPY) {
    f.stT -= dt;
    f.spd += (0.8f - f.spd) * min(1.0f, 3.0f * dt);
    f.x += f.dir * f.spd * dt;
    if (f.x < 1) f.x = 1;
    if (f.x > GW - 10) f.x = GW - 10;
    f.t += dt * 2.0f;
    f.frame = ((int)(nowSec * 3) + i) % 2;
    if (f.stT <= 0) f.state = F_SWIM;
    return;
  }

  // ---------- 游动 / 追食 ----------
  if (f.giveUpT > 0) f.giveUpT -= dt;

  int best = -1;
  float bestD = 999;
  int otherIdx = (FISH_N - 1) - i;          // 另一条鱼
  if (f.full < 95 && f.giveUpT <= 0) {
    float mxH = fishMouthX(i);              // 按"嘴"的距离挑食物（原来按尾巴算）
    for (int k = 0; k < FOOD_N; k++) {
      if (!foods[k].live) continue;
      // 已经沉到鱼下潜极限以下的，够不到，不要锁着它
      if (foods[k].y > GH - 2.6f) continue;
      // 太靠右、嘴伸不到那儿的也跳过（不然会顶着右墙一直翻面）
      if (foods[k].x > (float)(GW - 10 + fishLen(i) + 3)) continue;
      // 已经被另一条鱼认领的先让给它 —— 两条鱼抢同一粒，永远是上面那条赢
      // 认领 2.5 秒后失效，避免那条鱼放弃后这粒食物谁都不要
      if (foods[k].owner >= 0 && foods[k].owner != i && foods[k].ownerT < 2.5f) continue;
      float dx = foods[k].x - mxH, dy = foods[k].y - f.y;
      float d = dx * dx + dy * dy * 1.5f;
      // 另一条鱼正在吃的东西就在旁边：强烈降权（去吃就会并排叠在一起），
      // 但不是完全禁止 —— 只剩这一片时照样得吃
      int8_t of = fish[otherIdx].foodIdx;
      if (of >= 0 && foods[of].live &&
          fabs(foods[of].x - foods[k].x) < 8.0f &&
          fabs(foods[of].y - foods[k].y) < 2.2f) d += 400.0f;
      if (d < bestD) { bestD = d; best = k; }
    }
  }

  // 同一粒食物追超过 6 秒还没咬到 -> 松口，冷却 5 秒
  // （防止因为某粒食物贴在水草里/角落里，鱼永远锁着它上下乱窜）
  if (best >= 0 && best == (int)f.foodIdx) {
    f.tgtT += dt;
    if (f.tgtT > 6.0f) {
      f.giveUpT = 5.0f;
      f.tgtT = 0;
      if (f.foodIdx >= 0) foods[f.foodIdx].owner = -1;
      f.foodIdx = -1;
      best = -1;
    }
  } else {
    f.foodIdx = (int8_t)best;
    f.tgtT = 0;
    if (best >= 0 && foods[best].owner != i) {
      foods[best].owner  = (int8_t)i;   // 认领这一粒
      foods[best].ownerT = 0;
    }
  }

  if (best >= 0) {
    // 打盹被食物打断：醒过来吃
    if (f.evt == 6) { f.evt = 0; f.evtT = 15.0f + random(0, 250) / 10.0f; }

    float dy  = foods[best].y - f.y;
    float fxp = foods[best].x;
    float fLm = (float)(fishLen(i) + 3);   // 锚点(尾/嘴)到嘴尖的格子数

    // 朝向：食物明显在身子左边就朝左、明显在右边就朝右；
    // 落在身子底下时保持原朝向（有迟滞，不会每帧翻面）
    if (fxp < f.x - 0.4f)            f.dir = -1;
    else if (fxp > f.x + fLm + 0.4f) f.dir =  1;

    // 让「嘴」去够食物：朝右时锚点是尾巴，朝左时锚点就是嘴
    float aim = (f.dir > 0) ? (fxp - fLm) : fxp;
    float rel = (f.dir > 0) ? (fxp - (f.x + fLm)) : (f.x - fxp);   // 食物在嘴前方多远
    float dist = fabs(rel) + fabs(dy) * 0.5f;   // 给下面的减速用

    // 吃到判定：食物必须就在嘴边（横向 -0.6~1.2 格、纵向 1.1 格内）。
    // 以前整条鱼身子都算"够得着"，食物落在肚皮底下也算吃到 —— 嘴根本没碰到
    if (rel > -0.6f && rel < 1.2f && fabs(dy) < 1.1f) {
      foods[best].live = false;
      f.full = min(100.0f, f.full + 14.0f);
      f.belly = min(1.0f, f.belly + 0.30f);      // 咬到的一瞬间身子鼓一下
      f.state = F_CHEW;
      f.stT = 0.75f;
      f.chewT = 0;
      f.mouthOpen = true;
      // 嘴边冒两个泡：让"在吃东西"看得出来
      foods[best].owner = -1;
      spitBub(fishMouthX(i), f.y);
      popX = foods[best].x - 2; popY = foods[best].y - 2; popLife = 1.1f;
      strcpy(popText, "*chomp*");
      return;
    }
    // 追食：比平时游得略快（饿的时候更快），只在最后 3 格轻轻收一下。
    // 原来一出现食物就掉到 1.2 格/秒，比平时还慢，所以看着"突然慢悠悠"
    float sp = (f.full < 30) ? 4.4f : 3.8f;
    if (dist < 3.0f) sp *= (0.60f + 0.40f * dist / 3.0f);
    f.spd += (sp - f.spd) * min(1.0f, 7.0f * dt);   // 平滑加/减速
    float step = f.spd * dt;
    f.t += dt * 2.4f;
    if (rel < -1.6f) {
      // 食物被压在身子底下：先往前游开，再从另一头绕回来（不倒着游）
      f.x += f.dir * step;
    } else {
      float dxa = aim - f.x;
      f.x += (dxa > 0 ? min(dxa, step) : max(dxa, -step));
    }
    // 竖直方向单独给速度（原来和水平共用一个 step，太慢，追不上食物的行）
    float vy = dy * 1.9f;
    if (vy >  1.9f) vy =  1.9f;
    if (vy < -1.9f) vy = -1.9f;
    f.y += vy * dt;
  } else {
    // ---------- 偶发小事件：平均 15~40 秒来一次 ----------
    f.evtT -= dt;
    if (f.napCD > 0) f.napCD -= dt;
    if (f.evt == 0) {
      if (f.evtT <= 0) {
        int o = (FISH_N - 1) - i;
        int r = random(0, 100);
        if (r < 20) {
          f.evt = 1; f.evtT = 1.2f;                       // 冲刺
        } else if (r < 35) {
          f.evt = 2; f.evtT = 2.0f;                       // 悬停发呆
        } else if (r < 48) {
          f.evt = 3; f.evtT = 1.8f;                       // 浮到水面
          f.yGoal = 2.0f; f.hasGoal = true;
          spitBub(fishMouthX(i), f.y);
          popX = f.x; popY = f.y - 2; popLife = 1.0f;
          strcpy(popText, "*blub*");
        } else if (r < 60) {
          f.evt = 4; f.evtT = 1.2f;                       // 抖一抖
        } else if (r < 74) {
          f.evt = 5; f.evtT = 3.0f;                       // 撞墙
          f.dir = (f.x < GW * 0.5f) ? -1 : 1;             // 冲向最近的那面
        } else if (r < 87) {
          if (f.napCD <= 0.0f) {
            f.evt = 6; f.evtT = 190.0f + random(0, 600) / 10.0f;   // 打盹 3~4 分钟
            f.yGoal = 7.0f + (float)random(0, 400) / 100.0f;       // 沉到中层睡，头顶才有地方画 z
            f.hasGoal = true;
          } else {
            f.evt = 2; f.evtT = 2.0f;                     // 刚睡过，还不许睡，先发会儿呆
          }
        } else {
          // 追：两条离得够远才追（贴在一起就没得追了，改成冲刺）
          if (fabs(fish[o].x - f.x) > 6.0f) {
            f.evt = 7; f.evtT = 3.2f;                     // 追
            fish[o].evt = 8; fish[o].evtT = 3.2f;         // 逃
            popX = f.x; popY = f.y - 2; popLife = 1.2f;
            strcpy(popText, "*!*");
          } else {
            f.evt = 1; f.evtT = 1.2f;
          }
        }
      }
    } else if (f.evtT <= 0) {
      if (f.evt == 6) f.napCD = 420.0f + random(0, 3000) / 10.0f;  // 睡醒后 7~12 分钟不再睡
      f.evt = 0;
      f.evtT = 15.0f + random(0, 250) / 10.0f;            // 冷却 15~40 秒
    }

    float sp = 2.9f;
    float wig = 1.15f;
    if (f.full < 30) { sp *= 1.16f; wig *= 1.25f; }  // 饿了略快，但不再疯跑
    if (f.evt == 1) { sp *= 2.4f; wig *= 1.5f; }     // 冲刺
    if (f.evt == 2) { sp = 0.22f; wig = 0.45f; }     // 悬停
    if (f.evt == 3) { sp = 1.7f; }                   // 上浮
    if (f.evt == 4) { sp = 1.3f; wig *= 1.5f; }      // 抖
    if (f.evt == 5) { sp = 7.5f; wig *= 1.9f; }      // 撞墙：猛冲
    if (f.evt == 6) { sp = 0.18f; wig = 0.22f;       // 打盹：几乎停住
                      if (random(100) < dt * 8) { popX = f.x + 2; popY = f.y - 2;
                        popLife = 2.2f; strcpy(popText, "z"); } }
    if (f.evt == 7) { int o = (FISH_N - 1) - i;
                      f.dir = (fish[o].x > f.x) ? 1 : -1; sp = 7.5f; wig *= 1.7f;
                      if (random(100) < dt * 45) addBub(f.x, f.y, -1.2f, 0); }
    if (f.evt == 8) { int o = (FISH_N - 1) - i;
                      f.dir = (fish[o].x > f.x) ? -1 : 1; sp = 6.5f; wig *= 1.8f;
                      if (random(100) < dt * 55) addBub(f.x, f.y, -1.2f, 0); }
    if (f.evt == 9) { sp = 0.0f; wig = 0.15f; }      // 撞晕：停住
    f.t += dt * wig;
    f.spd += (sp - f.spd) * min(1.0f, 4.0f * dt);
    f.x += f.dir * f.spd * dt;

    // 竖直方向：有个"想去的水层"，到了就换一层。
    // 原来只有 sin 的小摆动，幅度约 1 格，所以鱼会一辈子贴在同一层左右来回。
    if (f.evt != 3 && f.evt != 6 && (!f.hasGoal || fabs(f.y - f.yGoal) < 0.6f)) {
      // 新目标离当前位置至少 3 行：会上下巡游，但不会频繁横穿整缸
      float ng = f.yGoal;
      for (int t = 0; t < 12; t++) {
        ng = 2.0f + (float)random(0, GH - 5);
        if (fabs(ng - f.y) < 3.0f) continue;          // 别原地打转
        bool clash = false;
        for (int j = 0; j < FISH_N; j++) {
          if (j == i) continue;
          if (fabs(ng - fish[j].y) < 3.5f) clash = true;   // 别和另一条挤同一层
        }
        if (!clash) break;
      }
      f.yGoal = ng;
      f.hasGoal = true;
    }
    float vy = (f.yGoal - f.y) * 1.0f;
    if (vy >  1.2f) vy =  1.2f;
    if (vy < -1.2f) vy = -1.2f;
    if (f.evt == 4) vy = sin(f.t * 16.0f) * 0.8f;     // 打哆嗦：小幅高频
    f.y += vy * dt;
    f.y += sin(f.t) * 0.4f * dt;

    // 掉头：平时随机转；靠近墙时更容易转（不然总是贴到墙才拐）
    int turnPct = 9;                                       // 0.9% / 帧
    if ((f.dir < 0 && f.x < 4.0f) || (f.dir > 0 && f.x > GW - 13.0f))
      turnPct = 130;                                       // 13% / 帧，几百毫秒内就会拐
    if (f.evt == 0 && random(1000) < turnPct) f.dir = -f.dir;
  }

  if (f.x < 1)     { f.x = 1;     f.dir = 1; }
  if (f.x > GW - 10) { f.x = GW - 10; f.dir = -1; }
  if (f.evt == 5 && (f.x <= 1.2f || f.x >= GW - 10.2f)) {
    f.evt = 9; f.evtT = 0.9f;                       // 撞晕：停在墙边
    popX = f.x; popY = f.y - 2; popLife = 1.3f;
    strcpy(popText, "*bonk*");
    spitBub(fishMouthX(i), f.y);
  }
  if (f.y < 2)     f.y = 2;
  if (f.y > GH - 3) f.y = GH - 3;

  f.full = max(0.0f, f.full - 2.5f * dt);
  f.frame = ((int)(nowSec * 3) + i) % 2;
}

// ================================================================
void update(float dt) {
  nowSec += dt;
  if (ripple > 0) ripple -= dt;

  // ---- 气泡 ----
  // 自然气泡：原来约 2.4 个/秒太密，降到 0.4 个/秒，剩下的量交给鱼和鲸鱼自己吐
  if (random(100) < dt * 22) {
    uint8_t sz = (uint8_t)random(0, 3);
    addBub(random(1, GW - 1), GH - 2, -(0.7f + random(0, 12) / 10.0f), sz);
  }
  for (int i = 0; i < BUB_N; i++) {
    if (!bubs[i].live) continue;
    bubs[i].y += bubs[i].vy * dt;
    bubs[i].x += sin(bubs[i].y * 0.5) * 0.4 * dt;
    if (bubs[i].y < 1) bubs[i].live = false;
  }

  // ---- 鱼食 ----
  for (int i = 0; i < FOOD_N; i++) {
    if (!foods[i].live) continue;
    bool held = false;
    for (int k = 0; k < FISH_N; k++)
      if (fish[k].state == F_SUCK && fish[k].foodIdx == i) held = true;
    if (held) continue;
    // 像悬浮在水里的鱼食：不加速，慢慢下沉，左右轻轻摆
    if (foods[i].owner >= 0) foods[i].ownerT += dt;
    foods[i].y += foods[i].vy * dt;
    foods[i].x += sin(nowSec * 1.2f + i * 1.7f) * 0.5f * dt;
    if (foods[i].x < 1.0f)       foods[i].x = 1.0f;
    if (foods[i].x > GW - 2.0f)  foods[i].x = GW - 2.0f;
    if (foods[i].y >= GH - 2) {
      foods[i].live = false;
      addCrumb(foods[i].x);
    }
  }

  // ---- 残渣 ----
  for (int i = 0; i < CRUMB_N; i++) {
    if (!crumbs[i].live) continue;
    crumbs[i].life -= dt;
    if (crumbs[i].life <= 0) crumbs[i].live = false;
  }

  // ---- 螃蟹：横着走、会停下来张望、会举钳、鱼贴过来会溜 ----
  crab.t += dt;
  if (crab.eatT  > 0) crab.eatT  -= dt;
  if (crab.pauseT > 0) crab.pauseT -= dt;
  if (crab.clawT  > 0) crab.clawT  -= dt;
  if (crab.fleeT  > 0) crab.fleeT  -= dt;

  // 躲鱼：鱼沉到沙面附近、又贴着螃蟹，就赶紧横着跑开
  bool scared = false;
  for (int k = 0; k < FISH_N; k++)
    if (fish[k].y > GH - 5.5f && fabs(fish[k].x - crab.x) < 5.0f) scared = true;
  if (scared && crab.fleeT <= 0) {
    crab.fleeT  = 1.1f;
    crab.pauseT = 0;
    crab.vx     = (crab.x > GW * 0.5f) ? -2.8f : 2.8f;
  }

  int tgt = -1;
  float bd = 999;
  for (int i = 0; i < CRUMB_N; i++) {
    if (!crumbs[i].live) continue;
    float d = fabs(crumbs[i].x - crab.x);
    if (d < bd) { bd = d; tgt = i; }
  }

  if (crab.fleeT > 0) {
    // 逃跑中，不换方向
  } else if (crab.pauseT > 0) {
    crab.vx = 0;                       // 停下来张望
  } else if (tgt >= 0 && bd < 14) {
    crab.vx = (crumbs[tgt].x > crab.x) ? 2.0f : -2.0f;
    if (bd < 1.4f) { crumbs[tgt].live = false; crab.eatT = 0.6f; crab.clawT = 0.5f; }
  } else if (crab.t > 2.5f) {
    crab.t = 0;
    if (random(0, 100) < 45) {          // 走一段就停下来看看
      crab.pauseT = 0.7f + random(0, 90) / 100.0f;
      crab.vx = 0;
    } else {
      crab.vx = (random(0, 2) ? 1 : -1) * (0.9f + random(0, 7) / 10.0f);
      if (random(0, 100) < 62) crab.clawT = 0.85f;   // 经常举一下钳子
    }
  }
  crab.x += crab.vx * dt;
  if (crab.x < 0)      { crab.x = 0;      crab.vx =  fabs(crab.vx); }
  if (crab.x > GW - 5) { crab.x = GW - 5; crab.vx = -fabs(crab.vx); }

  // ---- 小鲸鱼：慢慢巡游、浮到水面喷一下、偶尔唱一句 ----
  {
    whale.t += dt * 2.2f;          // 摆动相位
    if (whale.spoutT > 0) whale.spoutT -= dt;

    // 想去的水层，到了就换一层（偏上层，但会下到中下层逛）
    if (fabs(whale.y - whale.yGoal) < 0.8f)
      whale.yGoal = 3.0f + (float)random(0, GH - 7);

    // 游到水面附近就喷一口气
    if (whale.y < 4.5f && whale.spoutT <= 0 && random(100) < 14) {
      whale.spoutT = 1.6f;
      for (int k = 0; k < 3; k++)
        addBub(whale.x + 2 + k * 0.7f, whale.y - 1.0f, -1.4f, 1);
      popX = whale.x; popY = whale.y - 2; popLife = 1.1f;
      strcpy(popText, "*pfff*");
    }

    // 偶尔唱一句：冒一串大小不一的泡泡
    whale.songT -= dt;
    if (whale.songT <= 0) {
      whale.songT = 15.0f + random(0, 180) / 10.0f;   // 15~33 秒一次
      for (int k = 0; k < 4; k++)
        addBub(whale.x + 5 + k * 0.6f, whale.y - 0.6f,
               -(0.9f + k * 0.25f), (uint8_t)(k % 3));
      popX = whale.x + 4; popY = whale.y - 2; popLife = 1.6f;
      strcpy(popText, "oO");
    }

    float vy = (whale.yGoal - whale.y) * 0.45f;
    if (vy >  0.65f) vy =  0.65f;
    if (vy < -0.65f) vy = -0.65f;
    whale.y += vy * dt;

    float wsp = (whale.spoutT > 0) ? 0.45f : 1.45f;   // 喷水时慢下来
    whale.spd += (wsp - whale.spd) * min(1.0f, 2.0f * dt);
    whale.x += whale.dir * whale.spd * dt;

    if (whale.x < 2)         { whale.x = 2;         whale.dir =  1; }
    if (whale.x > GW - 10)   { whale.x = GW - 10;   whale.dir = -1; }
    if (whale.y < 3.0f)      whale.y = 3.0f;
    if (whale.y > GH - 4.0f) whale.y = GH - 4.0f;
    if (random(1000) < 5) whale.dir = -whale.dir;
  }

  // ---- 太久没喂：翻肚皮 ----
  if (nowSec - lastFeedSec > DEAD_AFTER) {
    for (int i = 0; i < FISH_N; i++)
      if (!fish[i].dead) { fish[i].dead = true; fish[i].evt = 0; fish[i].state = F_SWIM; }
  }

  // ---- 鱼 ----
  for (int i = 0; i < FISH_N; i++) updateFish(i, dt);

  // 两条鱼贴太近就轻轻错开；并排超过 1.2 秒就让其中一条掉头走开
  for (int i = 0; i < FISH_N; i++) {
    if (fish[i].sepCD > 0) fish[i].sepCD -= dt;
    for (int j = i + 1; j < FISH_N; j++) {
      bool closeY = fabs(fish[i].y - fish[j].y) < 2.5f;
      bool closeX = fabs(fish[j].x - fish[i].x) < 7.0f;
      if (!(closeY && closeX)) {
        fish[i].closeT = 0; fish[j].closeT = 0;
        continue;
      }
      // 两条都在抢食：挑食物时已经互相避让了，这里再硬推只会一起抽
      if (fish[i].foodIdx >= 0 && fish[j].foodIdx >= 0) continue;

      // 一条在吃、一条路过：让"路过的"让开，正在吃的那条不动
      int keep  = (fish[i].foodIdx >= 0) ? i : ((fish[j].foodIdx >= 0) ? j : -1);
      int yield = (keep < 0) ? j : ((keep == i) ? j : i);
      int ref   = (keep < 0) ? i : keep;

      // 推开方向带迟滞：|dy| 很小时不会一帧一帧地翻面（抽风的主因）
      int8_t &sg = sepSign[i][j];
      if (sg == 0) sg = (fish[j].y >= fish[i].y) ? 1 : -1;
      if (fish[j].y > fish[i].y + 0.8f) sg =  1;
      if (fish[j].y < fish[i].y - 0.8f) sg = -1;
      float pd = (float)sg;
      if (pd > 0 && fish[j].y > GH - 6) pd = -1.0f;
      if (pd < 0 && fish[j].y < 4)      pd =  1.0f;
      if (fabs(fish[j].y - fish[i].y) < 1.0f) {
        if (yield == j) fish[j].y += pd * dt * 2.2f;     // 只轻推，不硬拽
        else            fish[i].y -= pd * dt * 2.2f;
      }

      // 换层只做一次，然后冷却 2.5 秒（原来每帧都改 yGoal -> 来回抖）
      if (fish[yield].sepCD <= 0) {
        float mid = (GH - 2) * 0.5f;
        float ng;
        if (fish[ref].y < mid) ng = mid + 1.0f + (float)random(0, 5);
        else                   ng = 2.0f + (float)random(0, 5);
        if (ng < 2.0f)      ng = 2.0f;
        if (ng > GH - 4.0f) ng = GH - 4.0f;
        fish[yield].yGoal = ng;
        fish[yield].hasGoal = true;
        fish[yield].sepCD = 2.5f;
      }
      // 并排久了：让"让开的那条"掉头 + 换层，别一直黏在一起并排游
      {
        fish[i].closeT += dt;
        fish[j].closeT += dt;
        if (fish[yield].closeT > 1.2f) {
          Fish &q = fish[yield];
          q.dir = -q.dir;
          q.hasGoal = false;
          fish[i].closeT = -1.5f;   // 冷却一下，别一秒一次地反复掉头
          fish[j].closeT = -1.5f;
        }
      }
    }
  }

  if (popLife > 0) { popLife -= dt; popY -= 1.2 * dt; }
}

// ================================================================
//  v2.5 亚像素绘制
//  原来: (int)f.x  -> 鱼被吸附到 12x18 的格子, 一格一跳(12px), 看着发顿
//  现在: round(f.x*CW) -> 每个像素都在动, 和参考视频一样连续
// ================================================================
static inline int iround(float v) { return (int)(v < 0 ? v - 0.5f : v + 0.5f); }

static void markCells(int px, int py, int w, int h) {
  if (!gMark) return;
  int x0 = px / CW, x1 = (px + w - 1) / CW;
  int y0 = py / CH, y1 = (py + h - 1) / CH;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > GW - 1) x1 = GW - 1;
  if (y1 > GH - 1) y1 = GH - 1;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) dcell[y][x] = 1;
}

// 把 12x16 的 4-bit 字模混进 RGB565 画布缓冲
// 背景是黑的时候直接查渐变表, 否则做一次 565 混合
static void blit4(uint16_t *buf, int px, int py, char ch, uint16_t col, bool mark) {
  if (ch == ' ' || ch == 0) return;
  int idx = ch - F4_FIRST;
  if (idx < 0 || idx > (F4_LAST - F4_FIRST)) return;
  const uint8_t *g = F4_DATA + (uint32_t)idx * F4_BYTES;

  uint16_t ramp[16];
  uint16_t cr = (col >> 11) & 0x1F, cg = (col >> 5) & 0x3F, cb = col & 0x1F;
  ramp[0] = 0;
  for (int i = 1; i < 16; i++)
    ramp[i] = (uint16_t)((((cr * i + 7) / 15) << 11) |
                         (((cg * i + 7) / 15) << 5) |
                          ((cb * i + 7) / 15));

  for (int yy = 0; yy < F4_H; yy++) {
    int y = py + yy;
    if (y < 0 || y >= SCH) continue;
    const uint8_t *row = g + yy * (F4_W / 2);
    uint16_t *dst = buf + (uint32_t)y * SCW;
    for (int xx = 0; xx < F4_W; xx++) {
      int x = px + xx;
      if (x < 0 || x >= SCW) continue;
      uint8_t byte = row[xx >> 1];
      uint8_t a = (xx & 1) ? (byte & 0x0F) : (byte >> 4);
      if (!a) continue;
      uint16_t d = dst[x];
      if (d == 0) { dst[x] = ramp[a]; continue; }
      if (a == 15) { dst[x] = col; continue; }
      int dr = (d >> 11) & 0x1F, dg = (d >> 5) & 0x3F, db = d & 0x1F;
      dst[x] = (uint16_t)(((dr + ((int)cr - dr) * a / 15) << 11) |
                          ((dg + ((int)cg - dg) * a / 15) << 5) |
                           (db + ((int)cb - db) * a / 15));
    }
  }
  if (mark) { gMark = true; markCells(px, py, F4_W, F4_H); }
}

// 旧的画字入口(保留签名, 内部走画布缓冲)
static void pxChar(Adafruit_GFX *tg, int px, int py, char ch, uint16_t col) {
  blit4(frameBuf, px, py, ch, col, gMark);
}

// 只把「两帧里动过的格子」推给屏
// 按「同一行里连续脏格」成段推，不把整行/整屏合并 —— 气泡、鱼散在各处,
// 一合并就退化成推全屏(30ms)，分段之后一帧只有几毫秒
static uint16_t pushTmp[(size_t)SCW * CH];   // 一段脏格拼成连续内存再用一次 SPI 发出去

static void pushDirty(uint16_t *buf) {
  for (int y = 0; y < GH; y++) {
    int x = 0;
    while (x < GW) {
      while (x < GW && !(dcell[y][x] || dprev[y][x])) x++;
      if (x >= GW) break;
      int x0 = x;
      while (x < GW && (dcell[y][x] || dprev[y][x])) x++;
      int px = x0 * CW, py = y * CH;
      int w = (x - x0) * CW;
      // 先把这条脏格拷成连续内存，再一次性 writePixels。
      // 原来每行发一次（16 次），光函数/事务开销就吃掉好几毫秒
      uint16_t *d = pushTmp;
      for (int r = 0; r < CH; r++, d += w)
        memcpy(d, buf + (uint32_t)(py + r) * SCW + px, (size_t)w * 2);
      tft.startWrite();
      tft.setAddrWindow(px, py, w, CH);
      tft.writePixels(pushTmp, w * CH);
      tft.endWrite();
    }
  }
  memcpy(dprev, dcell, sizeof(dprev));
}

// 画一串字符。cx/cy 是格子坐标; pix=true 时按像素取整(亚格子), 否则按格
static void cellRun(Adafruit_GFX *tg, float cx, float cy, const char *s,
                    uint16_t col, bool pix, float cOff = 0.0f) {
  int bx, by;
  if (pix) { bx = iround((cx + cOff) * CW); by = iround(cy * CH); }
  else     { bx = (int)(cx + cOff) * CW;    by = (int)cy * CH;      }
  for (int k = 0; s[k]; k++) pxChar(tg, bx + k * CW, by, s[k], col);
}

void drawFishTo(Adafruit_GFX *tg, int i, bool pix) {
  Fish &f = fish[i];
  // 长度必须恒定。以前这里跟着 f.frame 3Hz 抖一格，而锚点在左边：
  // 头朝右时身子变长 = 头往右伸、变短 = 缩回来（像"伸缩脖子"）；
  // 头朝左时锚点在嘴上，抖的是尾巴，所以看不出来。
  int len = fishLen(i);
  uint16_t col = fishColor(i);
  // o 是眼睛(永远不动)；最外侧的 > / < 才是嘴。
  // 吃东西时嘴在 > 和 < 之间切换 -> 一张一合
  bool eating = (f.state == F_CHEW || f.state == F_HAPPY);
  char mouthR = eating ? (f.mouthOpen ? '<' : '>') : '>';
  char mouthL = eating ? (f.mouthOpen ? '>' : '<') : '<';

  int bx = iround(f.x * CW);
  int by = iround(f.y * CH);



  char buf[16];
  int n = 0;
  if (f.dir > 0) {
    buf[n++] = '>'; buf[n++] = '<';
    for (int k = 0; k < len && n < 12; k++) buf[n++] = '(';
    buf[n++] = f.dead ? 'x' : 'o';   // 眼睛（假死时变 x）
    buf[n++] = mouthR;       // 嘴
  } else {
    buf[n++] = mouthL;       // 嘴
    buf[n++] = f.dead ? 'x' : 'o';   // 眼睛（假死时变 x）
    for (int k = 0; k < len && n < 12; k++) buf[n++] = ')';
    buf[n++] = '>'; buf[n++] = '<';
  }
  // 打盹：头顶冒 z（画在鱼身上，不会被别的弹字顶掉）
  if (f.evt == 6 && f.y > 2.2f) {
    blit4(frameBuf, bx + 3 * CW, by - CH, 'z', COL_ZZZ, true);
    if (f.y > 3.4f) blit4(frameBuf, bx + 4 * CW, by - CH * 2, 'z', COL_ZZZ, true);
  }

  // 身体起伏：k=0 是尾巴 -> 尾巴摆幅最大，头几乎不动
  uint16_t *cbuf = frameBuf;
  float span = (n > 1) ? (float)(n - 1) : 1.0f;
  for (int k = 0; k < n; k++) {
    float t01 = (span - k) / span;       // 1=尾巴  0=头
    float amp = 0.7f + 2.2f * t01;
    int dy = iround(sin(f.t * 6.5f - k * 0.85f) * amp);
    blit4(cbuf, bx + k * CW, by + dy, buf[k], col, true);
  }
}

void draw() {

  for (int y = 0; y < GH; y++)
    for (int x = 0; x < GW; x++) { g[y][x] = ' '; c[y][x] = ILI9341_BLACK; }

  // 水面
  char surf = (ripple > 0 && ((int)(nowSec * 10) % 2)) ? '-' : '~';
  for (int x = 0; x < GW; x += 2) putc1(x, 0, surf, COL_BUB);
  if (ripple > 0)
    for (int x = 2; x < GW - 2; x += 3) putc1(x, 1, '~', COL_BUB);

  // 沙
  for (int x = 0; x < GW; x += 2) putc1(x + (x / 7) % 2, GH - 1, '.', COL_SAND);


  // ---------------- 画进离屏缓冲 ----------------
  uint16_t *buf = frameBuf;
  memset(buf, 0, (uint32_t)SCW * SCH * 2);
  memset(dcell, 0, sizeof(dcell));

  Adafruit_GFX *tg = nullptr;   // 绘制不再走 Adafruit，只做占位
  const bool pix = true;

  // 静态背景（水面 / 沙 / 水草）：内容没变就不记脏，否则每帧都会推全屏
  for (int y = 0; y < GH; y++)
    for (int x = 0; x < GW; x++) {
      if (g[y][x] != pG[y][x] || c[y][x] != pC[y][x]) {
        gMark = true;
        markCells(x * CW, y * CH, CW, CH);
        pG[y][x] = g[y][x];
        pC[y][x] = c[y][x];
      }
      if (g[y][x] != ' ') blit4(buf, x * CW, y * CH, g[y][x], c[y][x], false);
    }

  // ---------------- 动态元素：像素级 ----------------
  // 水草：越往上摆得越大，整体随水流走 —— 像素级偏移，不再一格一格跳
  for (int w = 0; w < WEED_N; w++) {
    float wx = weeds[w].x;
    int h = weeds[w].h;
    for (int i = 0; i < h; i++) {
      float t01 = (float)i / (float)h;
      float sway = sin(nowSec * 1.15f + w * 1.9f + t01 * 2.2f) * (0.12f + 1.25f * t01);
      char s[2];
      s[0] = (i & 1) ? ')' : '(';
      s[1] = 0;
      cellRun(tg, wx + sway, (float)(GH - 1 - i), s, COL_PLANT, pix);
    }
    if (((int)(nowSec * 0.6f) + w * 3) % 11 == 0) {
      float sway = sin(nowSec * 1.15f + w * 1.9f + 2.2f) * 1.37f;
      cellRun(tg, wx + sway, (float)(GH - 1 - h), "*", COL_FLOWER, pix);
    }
  }

  // 残渣
  for (int i = 0; i < CRUMB_N; i++)
    if (crumbs[i].live) cellRun(tg, crumbs[i].x, GH - 2, "*", COL_CRUMB, pix);

  // 鱼食
  for (int i = 0; i < FOOD_N; i++)
    if (foods[i].live) cellRun(tg, foods[i].x, foods[i].y, "*", COL_FOOD, pix);

  // 气泡（小 . / 中 o / 大 O）
  for (int i = 0; i < BUB_N; i++)
    if (bubs[i].live)
      cellRun(tg, bubs[i].x, bubs[i].y,
              bubs[i].sz == 0 ? "." : (bubs[i].sz == 2 ? "O" : "o"), COL_BUB, pix);

  // 小鲸鱼：3 行（背 / 身子+眼睛 / 肚子），尾巴随水摆
  {
    static const char *WR[3] = { "  _____  ", "<-( o   )", "  '-----'" };
    static const char *WL[3] = { "  _____  ", "(   o )->", "  '-----'" };
    const char **sp = (whale.dir > 0) ? WR : WL;
    int bx = iround(whale.x * CW);
    int by = iround(whale.y * CH);
    for (int r = 0; r < 3; r++) {
      for (int k = 0; sp[r][k]; k++) {
        char ch = sp[r][k];
        if (ch == ' ') continue;
        float t01 = (float)k / 8.0f;                       // 0=尾 1=头
        int dx = iround(sin(whale.t - k * 0.55f) * (0.35f + 1.45f * (1.0f - t01)));
        int dy = iround(sin(whale.t * 0.7f) * 0.7f);
        blit4(frameBuf, bx + k * CW + dx, by + (r - 1) * CH + dy, ch, COL_WHALE, true);
      }
    }
    if (whale.spoutT > 0 && whale.y > 3.2f)
      cellRun(tg, whale.x + 5, whale.y - 2, "'''", COL_WHALE, pix);
  }

  // 螃蟹：下一行是身子，上一行是爪子（爪子会一上一下地动）
  {
    const char *body = " (@) ";
    const char *claw = "     ";
    if (crab.eatT > 0)        { body = " *@* "; claw = " * * "; }
    else if (crab.clawT > 0)  { body = " (@) "; claw = " v v "; }
    else if (crab.pauseT > 0) { body = " (o) "; claw = "     "; }
    else if (fabs(crab.vx) > 0.15f && ((int)(nowSec * 4.0f) & 1))
                              { body = " (@) "; claw = " v v "; }
    cellRun(tg, crab.x, GH - 2, body, COL_CRAB, pix);
    cellRun(tg, crab.x, GH - 3, claw, COL_CRAB, pix);
  }

  // 鱼（远景先画）
  for (int i = FISH_N - 1; i >= 0; i--) drawFishTo(tg, i, pix);

  // 弹字
  if (popLife > 0) cellRun(tg, popX, popY, popText, COL_TXT, pix);

  // ---------------- 推屏 ----------------
  static int frameNo = 0;
  frameNo++;
  if (frameNo == 1) {
    tft.drawRGBBitmap(0, 0, buf, SCW, SCH);   // 已知可用，先整屏推一次
    memcpy(dprev, dcell, sizeof(dprev));
  } else {
    pushDirty(buf);
  }
}

// ================================================================
void loop() {
  static unsigned long last = 0;
  unsigned long now = millis();
  float dt = (now - last) / 1000.0;
  last = now;
  if (dt > 0.2) dt = 0.2;

  static bool hallLast = false;
  bool hallNow = digitalRead(HALL_PIN) == LOW;
  if (hallNow && !hallLast) feed();
  hallLast = hallNow;

  static bool bootLast = HIGH;
  bool bootNow = digitalRead(BOOT_PIN);
  if (bootLast == HIGH && bootNow == LOW) feed();
  bootLast = bootNow;

  unsigned long t0 = millis();
  update(dt);
  draw();
  unsigned long spent = millis() - t0;

  // 串口每 2 秒报一次帧率，方便对比调参
  static unsigned long fpsT = 0, frames = 0, worst = 0;
  frames++;
  if (spent > worst) worst = spent;
  if (millis() - fpsT >= 2000) {
    Serial.printf("[fps] %lu  fps   frame %lu ms (worst %lu)\n",
                  frames * 1000 / (millis() - fpsT), spent, worst);
    frames = 0; worst = 0; fpsT = millis();
  }

  if (spent < 10) delay(10 - spent);   // 上限约 90fps
}
