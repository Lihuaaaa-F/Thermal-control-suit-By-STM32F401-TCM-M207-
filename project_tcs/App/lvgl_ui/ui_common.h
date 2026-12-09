/**
 * ui_common.h — 界面绘图原语（LVGL 9，MCU 版：原生样式，零大 sprite）
 *
 * 排版口径（U 线 S1/S3）：字体已改为比例步进，**文字宽度必须实测**（ui_text_w），
 * 居中一律用 LVGL 的对齐（ui_text_center / ui_button / ui_pill）——文字变了仍然居中。
 * 不要再按"字数 × 字号"估算，也不要给透明点击区单独贴一层。
 *
 * 颜色走 token（tcs_tokens_lvgl.h，单源 ui_layout.h）。
 */
#ifndef UI_COMMON_H
#define UI_COMMON_H

#include "lvgl.h"
#include "tcs_tokens_lvgl.h"
#include "tcs_profile.h"     /* TCS_PROFILE：控件坐标登记只在台架 / 仿真档 */

LV_FONT_DECLARE(tcs_font_lv24);
LV_FONT_DECLARE(tcs_font_lv_ext);
LV_FONT_DECLARE(tcs_font_lv32);
LV_FONT_DECLARE(tcs_font_lv96);
LV_FONT_DECLARE(tcs_font_lv48);
LV_FONT_DECLARE(tcs_font_lv20);

void ui_screen_init(lv_obj_t *scr);

/* ---- 基本图元（都不可点击）---- */
lv_obj_t *ui_box(lv_obj_t *p, int x, int y, int w, int h, lv_color_t c, int r);
void ui_hline(lv_obj_t *p, int x0, int x1, int y, lv_color_t c);
void ui_vline(lv_obj_t *p, int x, int y0, int y1, lv_color_t c);
void ui_outline(lv_obj_t *p, int x0, int y0, int x1, int y1, lv_color_t c);
/* 卡片：圆角 8 + 1px 全包络描边 + 2px 底饰线 */
lv_obj_t *ui_card(lv_obj_t *p, int x, int y, int w, int h, lv_color_t base, lv_color_t bd);

/* ---- 文字 ---- */
lv_obj_t *ui_lab(lv_obj_t *p, int x, int y, const lv_font_t *f, lv_color_t c, const char *text);
void ui_lab_set(lv_obj_t *o, const char *s);       /* 同文不重设（不触发重排/重绘）*/
lv_obj_t *ui_text24(lv_obj_t *p, int x, int y, const char *s, lv_color_t c);
lv_obj_t *ui_text32(lv_obj_t *p, int x, int y, const char *s, lv_color_t c);
lv_obj_t *ui_text48(lv_obj_t *p, int x, int y, const char *s, lv_color_t c);
lv_obj_t *ui_text96(lv_obj_t *p, int x, int y, const char *s, lv_color_t c);
lv_obj_t *ui_aux20(lv_obj_t *p, int x, int y, const char *s, lv_color_t c);

int  ui_text_w(const lv_font_t *f, const char *s);   /* 实测文字宽度 px */
int  ui_line_h(const lv_font_t *f);                  /* 行高 */
int  ui_text_dy(const lv_font_t *f);                 /* 竖向光学居中微调（数字/汉字坐在基线上）*/
int  ui_text24_w(const char *s);
int  ui_text32_w(const char *s);
int  ui_aux20_w(const char *s);

/* 相对 parent 居中的文字（LVGL 对齐，文字变化后仍居中）*/
lv_obj_t *ui_text_center(lv_obj_t *parent, const lv_font_t *f, lv_color_t c, const char *text);

/* ---- 按钮：一个可点对象 = 底 + 居中文字，自带按下态 ---- */
#define UI_BTN_PRIMARY  0     /* 白底蓝边蓝字（常规操作）*/
#define UI_BTN_DISABLED 1     /* 灰边灰字，不可点（主控断了时的模式键 / 风扇卡）*/
#define UI_BTN_DANGER   2     /* 红底白字（急停）*/
#define UI_BTN_GHOST    5     /* 白底灰边次级字（返回 / 取消）*/
#define UI_BTN_LATCHED  6     /* 灰底白字：急停已锁存，解除后回红 */
#define UI_BTN_CARD     7     /* 卡片外观的整块可点区（按下变浅蓝底）*/
#define UI_BTN_CARD_SEL 8     /* 卡片被选中：浅蓝底 + 蓝边 */
/* m1"模式"页（2026-11-26）：当前生效的方向键高亮——制冷蓝、制热暖色、暂停灰；可点（点了就是重选它）*/
#define UI_BTN_ON_COOL   9
#define UI_BTN_ON_HEAT   10
#define UI_BTN_ON_PAUSE  11
/* WP-ZONE（2026-12-09）：开着的分区阀 / 热阀状态块——红底白字（冷阀沿用 UI_BTN_ON_COOL 的蓝）*/
#define UI_BTN_ON_HOT    12

typedef struct { lv_obj_t *obj; lv_obj_t *label; uint8_t style; } ui_button_t;

ui_button_t ui_button(lv_obj_t *p, int x, int y, int w, int h, const char *text, int style,
                      const lv_font_t *f, lv_event_cb_t cb, void *user);
void ui_button_set_text(ui_button_t *b, const char *text);
void ui_button_set_style(ui_button_t *b, int style);

/* ---- 长按连调（WP-ZONE，2026-12-09）----
 * 与 ui_button 相同，另外把同一个回调、同一份 user 也挂给 LV_EVENT_PRESSED / LONG_PRESSED / LONG_PRESSED_REPEAT：
 * 按住 UI_REPEAT_FIRST_MS 走第一步，之后每 UI_REPEAT_MS 一步。节拍是输入设备的 long_press_time /
 * long_press_repeat_time（lv_port_indev.c 设成这两个常量）。
 * LVGL 的规则：长按过，松开时照样发 CLICKED——回调里用 ui_press_was_long() 把这一下滤掉，否则松手多走一步：
 *     static void clk(lv_event_t *e) {
 *         if (lv_event_get_code(e) == LV_EVENT_PRESSED) return;
 *         if (lv_event_get_code(e) == LV_EVENT_CLICKED && ui_press_was_long(lv_event_get_target(e))) return;
 *         ...走一步...
 *     } */
ui_button_t ui_button_repeat(lv_obj_t *p, int x, int y, int w, int h, const char *text, int style,
                             const lv_font_t *f, lv_event_cb_t cb, void *user);
/* 这一下按压过程中有没有发生过长按（只对 ui_button_repeat 建的键有意义）*/
int ui_press_was_long(lv_obj_t *btn);

/* ---- 状态块：外观同按钮、不可点，只用来显示"开 / 关"这类状态（自动页的阀状态）---- */
ui_button_t ui_chip(lv_obj_t *p, int x, int y, int w, int h, const char *text, const lv_font_t *f);
void ui_chip_set(ui_button_t *c, const char *text, int style);

/* ---- 矢量 − / ＋：不依赖字库里的符号，粗细位置都可控；颜色可随后改（置灰 / 选中）---- */
typedef struct { lv_obj_t *a, *b; } ui_sym_t;       /* b = 竖臂（减号没有，为 NULL）*/
ui_sym_t ui_symbol(lv_obj_t *btn, int plus, int arm, int thick, lv_color_t c);
void ui_symbol_color(const ui_sym_t *s, lv_color_t c);

#if TCS_PROFILE >= 1
/* ---- 台架 / 仿真档：控件坐标登记（交付档不编译）----
 * ui_button / ui_card / ui_chip 建的时候把自己的矩形记进 g_ui_rects（屏幕绝对坐标），
 * 主机端 tools/site/ui_rects.py 经探针读出来，逐页查重叠 / 出屏 / 键高 / 间距。
 * 每条 5 个字：x, y, w, h, kind（1 可点键 2 卡片 3 状态块）。切页时清零。*/
#define UI_RECT_MAX  96
extern volatile uint32_t g_ui_rects[UI_RECT_MAX * 5];
extern volatile uint32_t g_ui_rect_n;
void ui_rect_reset(void);
#endif

/* ---- 状态胶囊：圆点 + 文字，整组居中；宽度随文字 ---- */
typedef struct { lv_obj_t *obj; lv_obj_t *dot; lv_obj_t *label; int h; } ui_pill_t;

#define UI_PILL_DOT_R  5       /* 圆点半径 px */
#define UI_PILL_PAD    12      /* 左右内边距 */
#define UI_PILL_GAP    8       /* 圆点与文字间距 */

ui_pill_t ui_pill(lv_obj_t *p, int x, int y, int h, const lv_font_t *f);
/* 设文案与配色。dot_r=0 不画圆点。胶囊宽度随文字变（左上角不动）。*/
void ui_pill_set(ui_pill_t *pp, const char *text, lv_color_t bg, lv_color_t fg,
                 int dot_r, lv_color_t dot_c);
/* 按给定文案算胶囊宽度（不画，供调用方排布）*/
int  ui_pill_width(const lv_font_t *f, const char *text, int dot_r);
void ui_pill_move(ui_pill_t *pp, int x, int y);

/* ---- 小图标 ---- */
void ui_icon_tri20(lv_obj_t *p, int x, int y, lv_color_t fg, lv_color_t bg);   /* 警告三角 */
void ui_icon_sq20(lv_obj_t *p, int x, int y, lv_color_t fg);                   /* 实心方块（危险）*/
void ui_mask_dots(lv_obj_t *p);                                               /* 弹窗点阵遮罩 */
lv_obj_t *ui_image_take_rgb565(lv_obj_t *p, int x, int y, int w, int h, uint8_t *buf);

#endif
