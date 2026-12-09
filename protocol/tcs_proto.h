/* ===================================================================
 * protocol/tcs_proto.h — 协议**唯一源**（R1 AD-6，2026-11-15）
 *
 * 两端 project_tcs/App/tcs/tcs_proto.h 与 esp32/components/tcs_link/tcs_proto.h
 * 都只是 3 行包装（#include "../../../protocol/tcs_proto.h"）。
 * 禁止在包装文件里定义任何协议内容；改协议只改本文件。
 * 校验：python tools/proto_sync.py --check（两端包装一致 + 无重复定义）
 * =================================================================== */
/**
 * tcs_proto.h — 调温服 H743↔ESP32-S3 链路协议（双端共用一份，任务书 §4.2）
 *
 * 跑在 proto.c 帧层（AA 55|Len|Payload|CRC8）+ comm.c ARQ（500ms 超时×3 重传）之上。
 * 本头文件只定义消息号、载荷布局与 编码/解码 静态内联函数：
 *   - 零 HAL 依赖，仅 <stdint.h>/<string.h>，PC/H743/ESP32 三端同编译（§5.1 tcs_proto 跨端单测）
 *   - 多字节字段一律小端（任务书 §4.2 "字节级，小端"）
 *
 * 消息号段 0x10-0x15 / 0x20-0x22 / 0x90（与 GS 无人机协议 0x01-0x05/0x81-0x85 无冲突；
 * 0x16、0x91 未定义）。每个消息号的发送方见下面"方向表"，它是方向信息的唯一说明。
 *
 * ⚠️ 两端固件必须成对更新（2026-11-25，R5-01）：线上帧带方向位，屏写参数只用 0x12、
 *    参数镜像只用 0x11。只换一端时设备的表现在"方向"一节末尾。
 *
 * ⚠️ 长度核对记录（2026-10-18）：STATUS 逐字段相加 = 1+4+2+2+2+1+1+1+1+2+1+1 = 19B。
 *    任务书 §4.2 表尾标注 "17B" 为算术口径（漏加 online+rfu 两字节）；字段清单为准，
 *    双端同源本头文件 + proto_ref.py 同布局，字节级一致由单测保证。
 */
#ifndef TCS_PROTO_H
#define TCS_PROTO_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ====== 协议版本（STATUS.ver / SNAPSHOT.ver；不匹配→网页黄条、屏丢弃快照）======
 * 2026-11-25（R5-01）没有递增：屏端 POST 的 VER 自检项写死 TCS_PROTO_VER == 1
 * （project_tcs/App/tcs/post.c），递增会让交付档自检失败；方向位的不兼容是整帧级的
 * （见下），靠"必须成对更新"约束，不靠版本号。要递增须连同 POST 那一项一起改。
 * 2026-11-26（m1"模式"页，用户定的新功能）递增到 2：0x20 快照末尾追加 9 字节（两路输出方向 +
 * 两路电压电流），0x21 增量多了两个 mask 位。两端必须成对更新；屏端 POST 的 VER 自检项
 * （project_tcs/App/tcs/post.c）已随本处一起改成 == 2。
 * 2026-11-26（S 线 i3，P1-09 / X03-F-08 收口）递增到 3：0x20 快照末尾再追加 3 字节（命令意图 /
 * 模块回显 / 开关状态是否可信），屏据此把"模块离线时无从得知的 TEC 状态"显示成"未知"而不是"已关"。
 * 屏端 POST 的 VER 自检项同改成 == 3。
 * 2026-12-09（WP-ZONE，老师新要求"分区体温 + 模拟阀"）递增到 4：0x20 快照末尾再追加 18 字节
 * （4 个分区体温 float + 1 字节阀状态 + 1 字节分区标志），0x21 增量多两个 mask 位（bit11 / bit12），
 * 0x15 命令码新增 20..36（载荷仍是 1 字节，只增不改）。两端必须成对更新；屏端 POST 的 VER 自检项同改成 == 4。
 * ★ OTA 发布规则（D6 第八节的事故，2026-11-26）：主控可以经网页 OTA 升级，屏只能经探针烧录；
 * 协议版本一变，屏就拒收全部快照，表现为"主控连接中断"。OTA 包不得改变 TCS_PROTO_VER，
 * 除非屏固件同步升级（先烧屏、后 OTA 主控；细则见 docs 里的 OTA 发布规则）。*/
#define TCS_PROTO_VER       4U

/* ====== 方向：这一帧是谁发的（R5-01，2026-11-25）======
 *
 * 起因：2026-11-23 现场，ESP32 自己发出的参数镜像（0x11）经接线回声回到自己的 RX，被当成
 * "屏发来的改参"写进权威注册表，tc1_set 从 40.1 被改到下限 5.0。帧里原先没有任何字段能
 * 回答"这是谁发的"。
 *
 * 线上消息号字节（Payload[0]，整帧第 4 字节）= 消息号 | 方向位：
 *     bit6 (0x40) = 1 → 发送方是 ESP32（主控）
 *     bit6 (0x40) = 0 → 发送方是 H743（屏）
 * 在用的消息号（TCS 0x10-0x15 / 0x20-0x22 / 0x90，GS 遗留 0x01-0x05 / 0x81-0x85）bit6
 * 都是 0，所以一个机制对所有消息号生效；下方 _Static_assert 把"消息号不得占用 bit6"钉死。
 *
 * 方向位由 comm 层统一处理：发送时在出队处打上本端方向（发送点不需要、也不能自己打）；
 * 接收时在 ACK 处理、去重、交付之前先判方向。判定只看字节——不看长度、不看时刻。
 *
 * 极性为什么是"1 = ESP32"：只换一端时要倒向安全的一侧。旧屏固件发出的帧没有这一位
 * （读作"H743 发的"），新 ESP32 照常认——急停 0x15、写参数 0x12 仍然执行。若定成
 * "1 = H743"，旧屏的急停帧会被新 ESP32 当成"本端回送"整帧丢掉。
 *
 * 只换一端的实际表现（只为排障；两端固件必须成对更新）：
 *   新 ESP32 + 旧屏：屏不出数（旧屏不认带方向位的 0x20）；旧屏用 0x11 写的非 M207 参数被
 *                    按方向表丢弃（屏上改了又跳回）；ESP32 日志反复 link down (ARQ)。
 *   新屏 + 旧 ESP32：屏把旧 ESP32 的帧全当成"本端回送"丢弃——屏不出数；屏的写参数 0x12
 *                    与急停 0x15 仍会到达旧 ESP32 并执行。
 *
 * 方向表（"谁会发"由两端源码的收发分支决定；python tools/proto_sync.py --check 逐条核对
 * 两端的发送点与接收分支，改了代码没改这张表 → 门禁红）：
 *
 *   消息号  名称             谁会发        载荷   可靠性        接收方怎么处理
 *   ------  ---------------  ------------  ----  ------------  ----------------------------
 *   0x10    STATUS          H743          19B   免 ARQ        ESP32：链路判活 + 网页状态
 *   0x11    PARAM           ESP32          7B   免 ARQ        H743：权威镜像，静默落本地表
 *   0x12    SET_PARAM       H743           7B   等 ACK        ESP32：写权威注册表（屏的参数写入）
 *   0x13    GET_REGISTRY    ESP32          0B   等 ACK        H743：开始节拍化下发 0x14
 *   0x14    REGISTRY_ENTRY  H743         变长   免 ARQ        ESP32：注册表条目
 *   0x15    CMD             双向           1B   等 ACK        对端执行命令。ESP32→H743 方向
 *                                                      当前没有调用者（link_send_cmd 零调用）
 *   0x20    SNAPSHOT        ESP32         70B   免 ARQ        H743：全量快照（屏唯一读源；末尾自 v2 起追加方向 / 电学量 / 开关可信位，
 *                                                      v4 起再追加分区体温 + 阀状态 + 分区标志，见下方 0x20/0x21 段）
 *   0x21    DELTA           ESP32        变长   免 ARQ        H743：位图增量（mask 高 8 位里 0x0100 输出方向、0x0200 电压电流，
 *                                                     0x0400 泵状态，0x0800 分区体温，0x1000 阀状态）
 *   0x22    INFO            ESP32        变长   免 ARQ        H743：热点名/密码/网址/固件版本
 *   0x90    ACK             双向           7B   免 ARQ        comm 层消费（清 pending、判活）
 *
 * 其它消息号：没有登记的方向表项 → 两个方向都放行到收帧分发，由分发的 default 丢弃
 * （前向兼容：0x22 刚加进来时旧屏就是这样处理的）。*/
#define MT_TCS_STATUS          0x10
#define MT_TCS_PARAM           0x11  /* 仅 ESP32→H743：权威参数镜像（屏显示跟随）*/
#define MT_TCS_SET_PARAM       0x12  /* 仅 H743→ESP32：屏写参数，等 ACK（R5-10 起所有参数都走它）*/
#define MT_TCS_GET_REGISTRY    0x13  /* 仅 ESP32→H743，无载荷 */
#define MT_TCS_REGISTRY_ENTRY  0x14  /* 仅 H743→ESP32 ×N 条 */
#define MT_TCS_CMD             0x15  /* 双向（ESP32→H743 当前无调用者）*/
#define MT_TCS_SNAPSHOT        0x20  /* 仅 ESP32→H743：全量快照（载荷见下方 0x20/0x21 段）*/
#define MT_TCS_DELTA           0x21  /* 仅 ESP32→H743：位图增量 */
#define MT_TCS_INFO            0x22  /* 仅 ESP32→H743：设备信息（载荷见下方 0x22 段）*/
#define MT_TCS_ACK             0x90  /* 双向 */

/* 方向位的三个取值：只有谁会发 */
#define TCS_DIR_H743_ONLY      1u    /* bit0：H743（屏）会发 */
#define TCS_DIR_ESP32_ONLY     2u    /* bit1：ESP32（主控）会发 */
#define TCS_DIR_BOTH           3u

/* 每个消息号的"谁会发"。改方向 = 改协议：同步改上面的表与两端代码分支。*/
#define MT_TCS_STATUS_DIR          TCS_DIR_H743_ONLY
#define MT_TCS_PARAM_DIR           TCS_DIR_ESP32_ONLY
#define MT_TCS_SET_PARAM_DIR       TCS_DIR_H743_ONLY
#define MT_TCS_GET_REGISTRY_DIR    TCS_DIR_ESP32_ONLY
#define MT_TCS_REGISTRY_ENTRY_DIR  TCS_DIR_H743_ONLY
#define MT_TCS_CMD_DIR             TCS_DIR_BOTH
#define MT_TCS_ACK_DIR             TCS_DIR_BOTH
#define MT_TCS_SNAPSHOT_DIR        TCS_DIR_ESP32_ONLY
#define MT_TCS_DELTA_DIR           TCS_DIR_ESP32_ONLY
#define MT_TCS_INFO_DIR            TCS_DIR_ESP32_ONLY

/* 本端身份（comm_init 的 self_side）*/
#define TCS_SIDE_H743          0u
#define TCS_SIDE_ESP32         1u

/* 消息号字节里的方向位与掩码 */
#define TCS_MT_DIR_ESP32       0x40u  /* bit6 = 1：发送方是 ESP32 */
#define TCS_MT_NUM_MASK        0xBFu  /* 去掉方向位 */
#define TCS_MT_DIR_MASK        0x40u

/* 在用的消息号都不得占用方向位（占用后"谁发的"就分不清了）*/
#define TCS_ASSERT_NO_DIR_(mt) _Static_assert(((mt) & TCS_MT_DIR_MASK) == 0u, \
    "message number uses the direction bit (0x40): " #mt)
TCS_ASSERT_NO_DIR_(MT_TCS_STATUS);     TCS_ASSERT_NO_DIR_(MT_TCS_PARAM);
TCS_ASSERT_NO_DIR_(MT_TCS_SET_PARAM);  TCS_ASSERT_NO_DIR_(MT_TCS_GET_REGISTRY);
TCS_ASSERT_NO_DIR_(MT_TCS_REGISTRY_ENTRY); TCS_ASSERT_NO_DIR_(MT_TCS_CMD);
TCS_ASSERT_NO_DIR_(MT_TCS_ACK);        TCS_ASSERT_NO_DIR_(MT_TCS_SNAPSHOT);
TCS_ASSERT_NO_DIR_(MT_TCS_DELTA);      TCS_ASSERT_NO_DIR_(MT_TCS_INFO);

/* 线上消息号字节 → 发送方（TCS_SIDE_*）*/
static inline uint8_t tcs_frame_sender(uint8_t mt_wire)
{
    return (mt_wire & TCS_MT_DIR_ESP32) ? TCS_SIDE_ESP32 : TCS_SIDE_H743;
}

/* 线上消息号字节 → 消息号（去掉方向位）*/
static inline uint8_t tcs_frame_mt(uint8_t mt_wire)
{
    return (uint8_t)(mt_wire & TCS_MT_NUM_MASK);
}

/* 消息号 + 发送方 → 线上消息号字节（comm 层出队时调用；已带方向位的输入先去掉再打）*/
static inline uint8_t tcs_frame_mark(uint8_t mt, uint8_t side)
{
    return (uint8_t)(tcs_frame_mt(mt) | (side == TCS_SIDE_ESP32 ? TCS_MT_DIR_ESP32 : 0u));
}

/* 消息号的"谁会发"（方向表）。未登记的消息号返回 0（两个方向都放行，见上）。*/
static inline uint8_t tcs_mt_dir(uint8_t mt)
{
    switch (mt) {
    case MT_TCS_STATUS:         return MT_TCS_STATUS_DIR;
    case MT_TCS_PARAM:          return MT_TCS_PARAM_DIR;
    case MT_TCS_SET_PARAM:      return MT_TCS_SET_PARAM_DIR;
    case MT_TCS_GET_REGISTRY:   return MT_TCS_GET_REGISTRY_DIR;
    case MT_TCS_REGISTRY_ENTRY: return MT_TCS_REGISTRY_ENTRY_DIR;
    case MT_TCS_CMD:            return MT_TCS_CMD_DIR;
    case MT_TCS_ACK:            return MT_TCS_ACK_DIR;
    case MT_TCS_SNAPSHOT:       return MT_TCS_SNAPSHOT_DIR;
    case MT_TCS_DELTA:          return MT_TCS_DELTA_DIR;
    case MT_TCS_INFO:           return MT_TCS_INFO_DIR;
    default:                    return 0u;
    }
}

/* 发送方 side 是否可能发出消息号 mt。未登记的消息号对两个方向都算"可能"。*/
static inline int tcs_mt_sent_by(uint8_t mt, uint8_t side)
{
    uint8_t d = tcs_mt_dir(mt);
    if (d == 0u) return 1;
    return (d & (1u << (side ? 1u : 0u))) != 0u;
}

/* 收帧判定的三种结果 */
#define TCS_RX_ACCEPT        0   /* 对端发来的、方向表允许的帧：照常处理 */
#define TCS_RX_ECHO          1   /* 本端发出的帧被回送：丢弃，不计入任何处理 */
#define TCS_RX_WRONG_DIR     2   /* 方向位说是对端，但对端不会发这个消息号（或 ACK 确认了一个
                                  * 本端不会发的消息号）：丢弃并单独计数——它不是回声，是坏帧或
                                  * 版本不匹配的对端 */

/* 收帧方向闸门（纯函数：两端 comm.c 同用，不依赖 HAL/RTOS）。
 *   mt_wire  = 帧载荷第 0 字节（消息号 | 方向位）
 *   self     = 本端身份（TCS_SIDE_*）
 *   payload  = 帧载荷（ACK 帧用它核对"被确认的消息号"），plen = 载荷长度（≥2）
 * 判定顺序不能换：先看方向位（回声一律不碰，包括 ACK），再看方向表。*/
static inline int tcs_rx_verdict(uint8_t mt_wire, uint8_t self,
                                 const uint8_t *payload, size_t plen)
{
    uint8_t sender = tcs_frame_sender(mt_wire);
    if (sender == self) return TCS_RX_ECHO;
    uint8_t mt = tcs_frame_mt(mt_wire);
    if (!tcs_mt_sent_by(mt, sender)) return TCS_RX_WRONG_DIR;
    /* ACK（0x90，及 GS 遗留的 0x04/0x84，布局相同：载荷 [2]=被确认 seq、[3]=被确认消息号）
     * 确认的必须是本端会发给对端的帧。本端发出的 ACK 回声即使方向位被改坏，它确认的也
     * 是对端发来的消息号——按方向表过不了这一关。*/
    if (mt == MT_TCS_ACK || mt == 0x04u || mt == 0x84u) {
        if (plen >= 4u && !tcs_mt_sent_by(tcs_frame_mt(payload[3]), self))
            return TCS_RX_WRONG_DIR;
    }
    return TCS_RX_ACCEPT;
}

/* TCS_CMD 命令码（§4.2）*/
#define TCS_CMD_TEC1_ON        1
#define TCS_CMD_TEC1_OFF       2
#define TCS_CMD_TEC2_ON        3
#define TCS_CMD_TEC2_OFF       4
#define TCS_CMD_FAN_TOGGLE     5
#define TCS_CMD_MODE_AUTO      6
#define TCS_CMD_MODE_MANUAL    7
#define TCS_CMD_ESTOP          8
#define TCS_CMD_ALARM_ACK      9
#define TCS_CMD_M207_SAVE     10   /* P3：保存到模块（R5 接 M207 `!` 传输）*/
#define TCS_CMD_OVERTEMP_STOP 11   /* R2-N-01：屏侧观测到超温 → 请求对端停机（**不是**急停：
                                    * 不置 ESTOP 锁存、不改手动模式，只锁 OVERTEMP 并关 TCSW）*/
/* WP-PUMP（2026-12-07 用户裁决）：双水泵三态手动。载荷仍 1B，命令码只增不改。
 * 12..17 屏（模式页"水泵"标签）与网页都发；安全态下 12..17 一律回 BUSY（两泵强制运行）。
 * 协议版本不递增：0x20 的线长不变，泵状态占用原 rfu 字节（见 tcs_snap_pl_t.pump）。*/
#define TCS_CMD_P1_AUTO       12   /* 泵1 回到自动（跟随 TEC1：TEC 开即开，TEC 关后延停 30s）*/
#define TCS_CMD_P1_ON         13   /* 泵1 强制开 */
#define TCS_CMD_P1_OFF        14   /* 泵1 强制关（TEC1 在运行则告警，不拦 TEC）*/
#define TCS_CMD_P2_AUTO       15   /* 泵2 回到自动（跟随 TEC2）*/
#define TCS_CMD_P2_ON         16   /* 泵2 强制开 */
#define TCS_CMD_P2_OFF        17   /* 泵2 强制关（TEC2 在运行则告警，不拦 TEC）*/
/* WP-ZONE（2026-12-09，老师新要求）：分区体温（模拟值）与分区阀（模拟的开关）。
 * 命令码只增不改；载荷仍是 1 字节。协议版本随本段递增到 4（0x20 线长变了）。
 * 20..23 / 24..27：分区 1..4 的模拟体温减 / 加 0.1°C（到范围端点回 CLAMP，值不再变）；
 *                 改的是主控内存里的模拟量——自动模式按它开关冷热阀，所以它会让泵 / TEC 真的动作。
 * 28..35：分区阀开 / 关**切换**（toggle）。28..31 = 泵1（冷源那一路）的分区 1..4，32..35 = 泵2 的分区 1..4。
 *                 屏端以主控回读为准：点一下之后等快照里这一位翻转，不抢先高亮。
 * 36：四个模拟体温恢复默认 36.5°C。
 * 自动模式与安全态（急停 / 超温锁存）下 28..35 一律回 BUSY（自动模式下阀归分区规则；急停 / 超温时阀被
 * 规则强制全关）；手动模式下、非急停 / 超温的安全态里照常接受；20..27 / 36 任何时候都接受。 */
#define TCS_CMD_ZONE1_DOWN    20
#define TCS_CMD_ZONE2_DOWN    21
#define TCS_CMD_ZONE3_DOWN    22
#define TCS_CMD_ZONE4_DOWN    23
#define TCS_CMD_ZONE1_UP      24
#define TCS_CMD_ZONE2_UP      25
#define TCS_CMD_ZONE3_UP      26
#define TCS_CMD_ZONE4_UP      27
#define TCS_CMD_V1_TOGGLE     28   /* 泵1 分区1 阀切换 */
#define TCS_CMD_V2_TOGGLE     29   /* 泵1 分区2 */
#define TCS_CMD_V3_TOGGLE     30   /* 泵1 分区3 */
#define TCS_CMD_V4_TOGGLE     31   /* 泵1 分区4 */
#define TCS_CMD_V5_TOGGLE     32   /* 泵2 分区1 */
#define TCS_CMD_V6_TOGGLE     33   /* 泵2 分区2 */
#define TCS_CMD_V7_TOGGLE     34   /* 泵2 分区3 */
#define TCS_CMD_V8_TOGGLE     35   /* 泵2 分区4 */
#define TCS_CMD_ZONE_RESET    36   /* 模拟体温恢复默认 */

/* WP-ZONE 命令码的合成 / 判别（屏端组命令、主控分发，两边同一份算式）。
 * zone = 0..3；pump = 1 / 2；up = 0 减 / 1 加。*/
static inline uint8_t tcs_cmd_zone_step(int zone, int up)
{
    return (uint8_t)((up ? TCS_CMD_ZONE1_UP : TCS_CMD_ZONE1_DOWN) + (zone & 3));
}
static inline uint8_t tcs_cmd_valve_toggle(int pump, int zone)
{
    return (uint8_t)(TCS_CMD_V1_TOGGLE + ((pump == 2) ? 4 : 0) + (zone & 3));
}
/* 0x15 的命令号是不是 WP-ZONE 这一段（20..36）：主控分发用 */
static inline uint8_t tcs_cmd_is_zone(uint8_t cmd)
{
    return (uint8_t)(cmd >= TCS_CMD_ZONE1_DOWN && cmd <= TCS_CMD_ZONE_RESET);
}

/* TCS_ACK status */
#define TCS_ACK_OK             0
#define TCS_ACK_CLAMP          1
#define TCS_ACK_BAD_ID         2
#define TCS_ACK_BUSY           3
/* X01-F-03（S 线 e1，2026-11-26）：status 的有效位。l1 把"这帧是谁发的"放在**消息号字节**
 * 的 bit6（见上面的方向一节），status 字节本身没有方向位；这里仍只认低 4 位——
 * 将来若有人往 status 的高位塞标志（曾经的计划是在最高位放方向位），解析方不会把它当成
 * 一个未知状态码。comm 层收到 0x90 后按本掩码取 status 再交给上层。*/
#define TCS_ACK_STATUS_MASK    0x0Fu

/* 0x10 online 位定义 */
#define TCS_ONLINE_M207        0x01
#define TCS_ONLINE_BODY_SENSOR 0x02
#define TCS_ONLINE_ESP_LINK    0x04

/* alarm_bits（§6.2）*/
#define ALM_BODY_SENSOR        0x0001
#define ALM_M207               0x0002
#define ALM_ESTOP              0x0004
#define ALM_OVERTEMP           0x0008
#define ALM_EEPROM             0x0010
#define ALM_SENSOR_OPEN        0x0020  /* 通道探头开路（M207 在线但该通道温度不可用；与 ALM_M207 通信失联分离）*/
#define ALM_SERVICE            0x0040  /* 有后台服务没能启动（P1-12，S 线 e3a）：相应功能不可用，重启前不清。屏端与网页还没有这一位的文案 */
#define ALM_PROTO              0x0080  /* 对端协议版本与本地不一致（M11-F-09，S 线 e1）：0x10 STATUS 的 ver != TCS_PROTO_VER。
                                        * ESP32 在组 0x20/0x21 时按位或进 alarm；计数见 link_stats_t.proto_mismatch。
                                        * 屏端与网页还没有这一位的文案，位本身不参与任何安全判定。*/

/* ====== 0x10 TCS_STATUS（19B 小端）====== */
typedef struct {
    uint8_t  ver;        /* TCS_PROTO_VER */
    uint32_t seq;        /* 发送序号 */
    float    tc1_act;    /* 编解码按 i16÷10 传输（°C）*/
    float    tc2_act;
    float    body;
    uint8_t  tec1, tec2, fan, mode;
    uint16_t alarm;
    uint8_t  online;     /* TCS_ONLINE_* 位或 */
    uint8_t  rfu;
} tcs_status_pl_t;

#define TCS_STATUS_PL_LEN   19

/* ====== 0x11/0x12 PARAM（7B 小端）====== */
typedef struct {
    uint16_t id;
    uint8_t  type;       /* 0=f32 1=u8 2=u16（与 param_registry 一致）*/
    uint32_t value;      /* f32 按 IEEE754 位型小端存 */
} tcs_param_pl_t;

#define TCS_PARAM_PL_LEN    7

/* ====== 0x15 CMD（1B）====== */
#define TCS_CMD_PL_LEN      1

/* ====== 0x90 TCS_ACK（7B 小端）====== */
typedef struct {
    uint8_t  acked_seq;
    uint8_t  acked_mt;
    uint8_t  status;
    float    ret;        /* SET_PARAM 回实际写入值 */
} tcs_ack_pl_t;

#define TCS_ACK_PL_LEN      7

/* ====== 链路待发队列深度（X01-F-05，S 线 e1，2026-11-26）======
 * 两端 comm.h 的 MAX_TXQ 都取本值，两边各有一条 _Static_assert 与之相等。
 * R9-07（独立复核 R9，2026-11-26）：这里的动机原先写的是"原先一边 16 一边 8，同一条 0x14 突发
 * 在两端进入不同深度的队列，8 那一边更早满丢最老"——**与事实不符**：`f3b46d2` 的两份 comm.h
 * 都是 MAX_TXQ 16（`esp32/components/tcs_link/comm.h`、`project_tcs/App/comm/comm.h`），
 * 没有发生过"两端队列深度不同"的丢帧。那个"8"来自 H743 的一句注释（大意"注册表 8 条 + ACK
 * 全量入队不丢"），是把注释当成了代码。真实的问题只是**同一个值写死在两个地方、口径靠人记**：
 * 改一处忘另一处时才可能出现两端不同深。统一到协议头 + 两条 _Static_assert 本身仍然是对的。
 *
 * 容量模型（16 = 8 + 8）：
 *   8 = 同时等 ACK 的在途帧上限（COMM_MAX_PENDING：屏写参数 / 请求注册表 / 急停命令），
 *       comm_tick 的超时重传会把它们**同时**塞回待发队列，队列必须能整批容纳；
 *   8 = 免 ARQ 的周期帧与应答余量（快照 0x20 每 200ms 一帧、增量 0x21 变化即发、
 *       参数镜像 0x11 每 800ms、设备信息 0x22 每 3.2s、每次收帧回一条 0x90）。
 *
 * 为什么不按 param_count() 静态推导：注册表条数是运行期常量（表在 param_registry.c 里，
 * param_count() 不是编译期表达式），而待发队列是静态数组，尺寸必须是编译期常量。注册表
 * 全量下发（0x14 ×约 50 条）本身也不是一次塞满队列——H743 的 registry_dump_tick 每拍只下发
 * 1 帧，与 comm_poll_tx 的消费速率相等，队列稳态深度只有 1～2 帧。下面两条断言的职责分工：
 *   TCS_MAX_TXQ >= 16           —— 8 条在途重传 + 8 条周期帧余量（就是上面的模型）；
 *   MAX_TXQ >= COMM_MAX_PENDING —— 队列装得下整批重传（少一条就会在重传风暴里丢急停命令）。*/
#define TCS_MAX_TXQ         16u

/* ====== 0x14 REGISTRY_ENTRY（变长：count+idx 头 + 条目）====== */
typedef struct {
    uint8_t  count;      /* 本批总条数 */
    uint8_t  idx;        /* 本帧条目序号 0..count-1 */
    uint16_t id;
    uint8_t  type;
    uint8_t  flags;
    float    min, max, step;
    char     key[24];
    char     name[48];   /* UTF-8 */
    char     unit[8];
} tcs_reg_entry_t;

/* 编一条 0x14 载荷。返回载荷字节数；cap 不够返回 0（上层应拆帧）。 */
static inline size_t tcs_pl_registry_entry(uint8_t *out, size_t cap,
                                           const tcs_reg_entry_t *e)
{
    size_t kl = strlen(e->key), nl = strlen(e->name), ul = strlen(e->unit);
    size_t need = 2 + 2 + 1 + 1 + 12 + 1 + kl + 1 + nl + 1 + ul;
    if (cap < need || kl > 200 || nl > 200 || ul > 200) return 0;
    size_t o = 0;
    out[o++] = e->count;
    out[o++] = e->idx;
    out[o++] = (uint8_t)(e->id & 0xFF);
    out[o++] = (uint8_t)(e->id >> 8);
    out[o++] = e->type;
    out[o++] = e->flags;
    memcpy(&out[o], &e->min, 4); o += 4;   /* float 位型小端（ARM/PC 均小端）*/
    memcpy(&out[o], &e->max, 4); o += 4;
    memcpy(&out[o], &e->step, 4); o += 4;
    out[o++] = (uint8_t)kl;
    memcpy(&out[o], e->key, kl); o += kl;
    out[o++] = (uint8_t)nl;
    memcpy(&out[o], e->name, nl); o += nl;
    out[o++] = (uint8_t)ul;
    memcpy(&out[o], e->unit, ul); o += ul;
    return o;
}

/* 解 0x14 载荷 → 条目。返回 0=ok，-1=长度不合法。 */
static inline int tcs_scan_registry_entry(const uint8_t *pl, size_t len,
                                          tcs_reg_entry_t *e)
{
    if (len < 22) return -1;
    size_t o = 0;
    e->count = pl[o++];
    e->idx   = pl[o++];
    e->id    = (uint16_t)(pl[o] | ((uint16_t)pl[o + 1] << 8)); o += 2;
    e->type  = pl[o++];
    e->flags = pl[o++];
    memcpy(&e->min,  &pl[o], 4); o += 4;
    memcpy(&e->max,  &pl[o], 4); o += 4;
    memcpy(&e->step, &pl[o], 4); o += 4;
    uint8_t kl = pl[o++];
    if (o + kl > len) return -1;
    if (kl >= sizeof(e->key)) return -1;
    memcpy(e->key, &pl[o], kl); e->key[kl] = 0; o += kl;
    uint8_t nl = pl[o++];
    if (o + nl > len) return -1;
    if (nl >= sizeof(e->name)) return -1;
    memcpy(e->name, &pl[o], nl); e->name[nl] = 0; o += nl;
    uint8_t ul = pl[o++];
    if (o + ul > len) return -1;
    if (ul >= sizeof(e->unit)) return -1;
    memcpy(e->unit, &pl[o], ul); e->unit[ul] = 0; o += ul;
    return 0;
}

/* ====== 通用小端打包/解包 ====== */
static inline void tcs_put_u16(uint8_t *p, uint16_t v)
{ p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8); }

static inline uint16_t tcs_get_u16(const uint8_t *p)
{ return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }

static inline void tcs_put_u32(uint8_t *p, uint32_t v)
{ p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

static inline uint32_t tcs_get_u32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static inline void tcs_put_i16(uint8_t *p, int16_t v)
{ tcs_put_u16(p, (uint16_t)v); }

static inline int16_t tcs_get_i16(const uint8_t *p)
{ return (int16_t)tcs_get_u16(p); }

/* float ↔ 位型（无硬件浮点依赖的纯位操作）*/
static inline uint32_t tcs_f2b(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float    tcs_b2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* ====== 0x10 STATUS 编解码 ====== */
static inline size_t tcs_pl_status(uint8_t *out, size_t cap, const tcs_status_pl_t *s)
{
    if (cap < TCS_STATUS_PL_LEN) return 0;
    size_t o = 0;
    out[o++] = s->ver;
    tcs_put_u32(&out[o], s->seq); o += 4;
    tcs_put_i16(&out[o], (int16_t)(s->tc1_act * 10.0f + ((s->tc1_act < 0) ? -0.5f : 0.5f))); o += 2;
    tcs_put_i16(&out[o], (int16_t)(s->tc2_act * 10.0f + ((s->tc2_act < 0) ? -0.5f : 0.5f))); o += 2;
    tcs_put_i16(&out[o], (int16_t)(s->body     * 10.0f + ((s->body     < 0) ? -0.5f : 0.5f))); o += 2;
    out[o++] = s->tec1;
    out[o++] = s->tec2;
    out[o++] = s->fan;
    out[o++] = s->mode;
    tcs_put_u16(&out[o], s->alarm); o += 2;
    out[o++] = s->online;
    out[o++] = s->rfu;
    return o;
}

static inline int tcs_scan_status(const uint8_t *pl, size_t len, tcs_status_pl_t *s)
{
    if (len < TCS_STATUS_PL_LEN) return -1;
    size_t o = 0;
    s->ver = pl[o++];
    s->seq = tcs_get_u32(&pl[o]); o += 4;
    s->tc1_act = (float)tcs_get_i16(&pl[o]) / 10.0f; o += 2;
    s->tc2_act = (float)tcs_get_i16(&pl[o]) / 10.0f; o += 2;
    s->body    = (float)tcs_get_i16(&pl[o]) / 10.0f; o += 2;
    s->tec1 = pl[o++];
    s->tec2 = pl[o++];
    s->fan  = pl[o++];
    s->mode = pl[o++];
    s->alarm = tcs_get_u16(&pl[o]); o += 2;
    s->online = pl[o++];
    s->rfu = pl[o++];
    return 0;
}

/* ====== 0x11/0x12 PARAM 编解码 ====== */
static inline size_t tcs_pl_param(uint8_t *out, size_t cap, const tcs_param_pl_t *p)
{
    if (cap < TCS_PARAM_PL_LEN) return 0;
    tcs_put_u16(&out[0], p->id);
    out[2] = p->type;
    tcs_put_u32(&out[3], p->value);
    return TCS_PARAM_PL_LEN;
}

static inline int tcs_scan_param(const uint8_t *pl, size_t len, tcs_param_pl_t *p)
{
    if (len < TCS_PARAM_PL_LEN) return -1;
    p->id   = tcs_get_u16(&pl[0]);
    p->type = pl[2];
    p->value = tcs_get_u32(&pl[3]);
    return 0;
}

/* ====== 0x15 CMD / 0x90 ACK ====== */
static inline size_t tcs_pl_cmd(uint8_t *out, size_t cap, uint8_t cmd)
{
    if (cap < 1) return 0;
    out[0] = cmd;
    return 1;
}

static inline size_t tcs_pl_ack(uint8_t *out, size_t cap, const tcs_ack_pl_t *a)
{
    if (cap < TCS_ACK_PL_LEN) return 0;
    out[0] = a->acked_seq;
    out[1] = a->acked_mt;
    out[2] = a->status;
    tcs_put_u32(&out[3], tcs_f2b(a->ret));
    return TCS_ACK_PL_LEN;
}

static inline int tcs_scan_ack(const uint8_t *pl, size_t len, tcs_ack_pl_t *a)
{
    if (len < TCS_ACK_PL_LEN) return -1;
    a->acked_seq = pl[0];
    a->acked_mt  = pl[1];
    a->status    = pl[2];
    a->ret       = tcs_b2f(tcs_get_u32(&pl[3]));
    return 0;
}

/* ====== 0x20 TCS_SNAPSHOT / 0x21 TCS_DELTA（R2 架构 v2：ESP32→H743 200ms 全量，
 * fire-and-forget）。本段与本文件其余部分一样只有一份（R1 AD-6：两端包装文件只是
 * include 本文件，不存在"两份逐字同源"的文本）；字节格式以本文件为准，
 * 两端各自的单测（project_tcs/tests、esp32/tests）与 project_tcs/tools/proto_ref.py
 * 对同一组字节向量。====== */
typedef struct {
    uint8_t  ver;        /* TCS_PROTO_VER */
    uint32_t seq;        /* 帧序号（发送侧自增；收端做单调性检查 F15）*/
    uint32_t ms;         /* ESP boot 毫秒戳 */
    float    tc1_act, tc2_act, body;
    float    tc1_set, tc2_set;
    uint8_t  tec1, tec2, fan, mode;
    uint16_t alarm;
    uint8_t  online;     /* TCS_ONLINE_* 位或 */
    uint16_t fresh_ms;   /* M207 温度缓存龄 ms（0xFFFF=未知/离线）*/
    uint8_t  badge;      /* 布防角标 0/1/2（post_arm_t）*/
    uint8_t  pump;       /* WP-PUMP（2026-12-07）：原 rfu（恒 0）。bit0=p1_on bit1=p2_on
                          * bit2-3=p1_mode bit4-5=p2_mode bit6=p1_warn bit7=p2_warn
                          * （mode：0 自动 1 强制开 2 强制关）。打包见 tcs_pump_byte。
                          * 旧屏忽略这一字节；旧主控发 0 = 两泵停止 / 自动。线长与版本都不变。*/
    /* ---- m1"模式"页（2026-11-26）：末尾追加 9B。TCS_PROTO_VER 2 ---- */
    uint8_t  tec_dir;    /* 输出方向：低半字节第一路、高半字节第二路，取值 TCS_TEC_DIR_* */
    int16_t  tec1_v;     /* TEC1 实际输出电压，0.01 V（制热为负）；TCS_ELEC_V_UNKNOWN = 未知 */
    uint16_t tec1_i;     /* TEC1 实际输出电流，0.01 A；TCS_ELEC_I_UNKNOWN = 未知 */
    int16_t  tec2_v;
    uint16_t tec2_i;
    /* ---- i3（S 线，2026-11-26；P1-09 / X03-F-08 收口）：末尾再追加 3B。TCS_PROTO_VER 3 ----
     * 前面的 tec1 / tec2 是新旧两种含义混用的那个字段（控制写命令意图，模块回显也会改写它），
     * 保留给旧消费者；要分清"要它开 / 它实际开着 / 这句话可不可信"，读下面三个。*/
    uint8_t  tec_cmd;    /* 命令意图：bit0=tec1 bit1=tec2（控制要 TEC 开关是什么）*/
    uint8_t  tec_act;    /* 模块回显：bit0=tec1 bit1=tec2（模块上次回读的 TCSW；模块离线期是旧值）*/
    uint8_t  tec_known;  /* 开关状态是否可信：bit0=tec1 bit1=tec2。1 = 模块在线；0 = 未知（离线）——
                            界面必须显示"未知"，不得显示"已关"（P1-09）*/
    /* ---- WP-ZONE（2026-12-09，老师新要求）：末尾再追加 18B。TCS_PROTO_VER 4 ----
     * 四个分区体温（腋下 / 前胸 / 后背 / 手臂）现在是**模拟值**：主控内存里的一份，屏 / 网页 / 控制台
     * 用 0x15 命令 20..27 / 36 改，三端读写同一份数据。上电一律 36.5°C，范围 30.0..42.0。
     * 自动模式按"分区实际体温 对 分区目标温度"开关下面的阀：某区实际 > 目标 + 1.5 → 该区冷阀开、热阀关；
     * 实际 < 目标 − 1.0 → 热阀开、冷阀关；中间保持。目标温度是参数 0x0B..0x0E。*/
    float    zone[4];    /* 分区 1..4 的体温（°C，模拟值）*/
    uint8_t  valve;      /* 分区阀（模拟的开关，没有实物）：bit0-3 = 泵1 的分区 1..4，bit4-7 = 泵2 的分区 1..4；1 = 开 */
    uint8_t  zflags;     /* 分区标志：bit0 = 1 分区体温是模拟值（TCS_ZFLAG_SIM）；其余保留，发 0 */
} tcs_snap_pl_t;

#define TCS_SNAP_PL_LEN   70   /* 1+4+4+20+4+2+1+2+1+1 + 1+2+2+2+2 + 1+1+1 + 16+1+1 */

/* WP-ZONE：阀字节 / 分区标志的取用（纯函数，两端同编译）*/
#define TCS_ZFLAG_SIM     0x01u   /* 分区体温是模拟值 */
/* 某一路泵（1 / 2）某个分区（0..3）的阀开着没有：返回 0 / 1 */
static inline uint8_t tcs_valve_get(uint8_t valve, int pump, int zone)
{
    return (uint8_t)((valve >> (((pump == 2) ? 4 : 0) + (zone & 3))) & 1u);
}
/* 把某一路泵某个分区的阀置成 on（0 / 1），其余位不动 */
static inline uint8_t tcs_valve_set(uint8_t valve, int pump, int zone, uint8_t on)
{
    uint8_t bit = (uint8_t)(1u << (((pump == 2) ? 4 : 0) + (zone & 3)));
    return (uint8_t)(on ? (valve | bit) : (valve & (uint8_t)~bit));
}
/* 某一路泵（1 / 2）是否至少有一个阀开着 */
static inline uint8_t tcs_valve_any(uint8_t valve, int pump)
{
    return (uint8_t)((pump == 2) ? ((valve >> 4) & 0x0Fu) : (valve & 0x0Fu));
}
/* 屏端镜像用的逻辑位：bit0-3 泵1、bit4-7 泵2，与线上字节同构（tcs_valve_get 直接吃镜像）*/

/* 某一路的 TEC 开关状态是否可信（0x20.tec_known：bit0=tec1 bit1=tec2）。ch = 1 / 2 */
static inline uint8_t tcs_tec_known_ch(uint8_t tec_known, int ch)
{
    return (uint8_t)((tec_known >> (ch == 1 ? 0 : 1)) & 1u);
}

/* 输出方向（0x20.tec_dir 的每个半字节）。屏端"模式"页据此高亮"制冷 / 暂停 / 制热" */
#define TCS_TEC_DIR_PAUSE   0u  /* 通道关 */
#define TCS_TEC_DIR_COOL    1u  /* 制冷 */
#define TCS_TEC_DIR_HEAT    2u  /* 制热 */
#define TCS_TEC_DIR_EXT     3u  /* 通道开着，但不是"模式"页设的方向（网页 / 台架的旧命令）*/

/* 电压 / 电流的"未知"值（没取到、太旧、模块不支持这两个参数）*/
#define TCS_ELEC_V_UNKNOWN  ((int16_t)0x8000)
#define TCS_ELEC_I_UNKNOWN  ((uint16_t)0xFFFF)

/* 取 / 合半字节：ch = 1 取低半字节，ch = 2 取高半字节 */
static inline uint8_t tcs_tec_dir_get(uint8_t tec_dir, int ch)
{
    return (uint8_t)((ch == 1) ? (tec_dir & 0x0Fu) : ((tec_dir >> 4) & 0x0Fu));
}
static inline uint8_t tcs_tec_dir_pack(uint8_t dir1, uint8_t dir2)
{
    return (uint8_t)((dir1 & 0x0Fu) | (uint8_t)((dir2 & 0x0Fu) << 4));
}

/* 电压（V）/ 电流（A）→ 定点。非有限值或超出定点范围 → "未知" */
static inline int16_t tcs_elec_pack_v(float volt)
{
    float c;
    if (!(volt == volt) || volt > 320.0f || volt < -320.0f) return TCS_ELEC_V_UNKNOWN;
    c = volt * 100.0f;
    return (int16_t)(c < 0.0f ? (c - 0.5f) : (c + 0.5f));
}
static inline uint16_t tcs_elec_pack_i(float amp)
{
    if (!(amp == amp) || amp < 0.0f || amp > 600.0f) return TCS_ELEC_I_UNKNOWN;
    return (uint16_t)(amp * 100.0f + 0.5f);
}

#define TCS_D_TC1_SET  (1u << 0)
#define TCS_D_TC2_SET  (1u << 1)
#define TCS_D_TEC      (1u << 2)   /* 1B：bit0=tec1 bit1=tec2 */
#define TCS_D_FAN      (1u << 3)
#define TCS_D_MODE     (1u << 4)
#define TCS_D_ALARM    (1u << 5)
#define TCS_D_BODY     (1u << 6)
#define TCS_D_BADGE    (1u << 7)
/* m1"模式"页（2026-11-26）：mask 的高 8 位 */
#define TCS_D_TEC_DIR  (1u << 8)   /* 1B：两路输出方向（半字节编码同 0x20.tec_dir）*/
#define TCS_D_ELEC     (1u << 9)   /* 8B：tec1_v(i16) tec1_i(u16) tec2_v(i16) tec2_i(u16) */
/* WP-PUMP（2026-12-07）：mask bit10，1B，位定义同 0x20.pump。字段排在 bit9 的 8 字节之后 */
#define TCS_D_PUMP     (1u << 10)
/* WP-ZONE（2026-12-09）：mask bit11 / bit12，字段排在 bit10 的 1 字节之后 */
#define TCS_D_ZONE     (1u << 11)   /* 16B：分区 1..4 体温 float×4 */
#define TCS_D_VALVE    (1u << 12)   /* 2B：valve（位定义同 0x20.valve）+ zflags */

/* 泵控制模式码（与 esp32 pump_policy.h 的 PUMP_MODE_* 同构；屏端 / 主控共用唯一源）*/
#define TCS_PUMP_MODE_AUTO  0u
#define TCS_PUMP_MODE_ON    1u
#define TCS_PUMP_MODE_OFF   2u

/* 泵状态字节（0x20.pump / 0x21 的 TCS_D_PUMP 字段）的位定义 */
#define TCS_PUMP_P1_ON      0x01u
#define TCS_PUMP_P2_ON      0x02u
#define TCS_PUMP_P1_MODE_S  2u
#define TCS_PUMP_P2_MODE_S  4u
#define TCS_PUMP_P1_WARN    0x40u
#define TCS_PUMP_P2_WARN    0x80u

/* 打包泵状态字节。warn 是逻辑位：bit0=泵1 告警、bit1=泵2 告警；这里映射到字节的 bit6 / bit7。
 * （2026-12-07 自查：首版直接 &0x40/0x80，控制层传 1/2 时告警在线上永远丢。）*/
static inline uint8_t tcs_pump_byte(uint8_t p1_on, uint8_t p2_on,
                                    uint8_t p1_mode, uint8_t p2_mode,
                                    uint8_t warn)
{
    return (uint8_t)((p1_on ? TCS_PUMP_P1_ON : 0u) |
                     (p2_on ? TCS_PUMP_P2_ON : 0u) |
                     ((uint8_t)((p1_mode & 3u) << TCS_PUMP_P1_MODE_S)) |
                     ((uint8_t)((p2_mode & 3u) << TCS_PUMP_P2_MODE_S)) |
                     ((warn & 0x01u) ? TCS_PUMP_P1_WARN : 0u) |
                     ((warn & 0x02u) ? TCS_PUMP_P2_WARN : 0u));
}
/* 取某一路：on / mode / warn。ch = 1 / 2 */
static inline uint8_t tcs_pump_on(uint8_t pump, int ch)
{
    return (uint8_t)((ch == 1) ? (pump & TCS_PUMP_P1_ON) : ((pump & TCS_PUMP_P2_ON) ? 1u : 0u));
}
static inline uint8_t tcs_pump_mode(uint8_t pump, int ch)
{
    return (uint8_t)((ch == 1) ? ((pump >> TCS_PUMP_P1_MODE_S) & 3u)
                               : ((pump >> TCS_PUMP_P2_MODE_S) & 3u));
}
/* 逻辑告警位：bit0 = 泵1、bit1 = 泵2（与 g_tcs.pump_warn 同构）*/
static inline uint8_t tcs_pump_warn(uint8_t pump)
{
    return (uint8_t)(((pump & TCS_PUMP_P1_WARN) ? 1u : 0u) |
                     ((pump & TCS_PUMP_P2_WARN) ? 2u : 0u));
}

typedef struct {             /* 全量源值；编码按 mask 摘取，解码只填 mask 内字段 */
    float    tc1_set, tc2_set, body;
    uint8_t  tec;        /* bit0=tec1 bit1=tec2 */
    uint8_t  fan, mode, badge;
    uint16_t alarm;
    /* m1"模式"页 + WP-PUMP（pump 占 tec_dir 后的 1B 对齐空位，不增结构体大小）*/
    uint8_t  tec_dir;
    uint8_t  pump;       /* WP-PUMP：泵状态打包字节（tcs_pump_byte）*/
    int16_t  tec1_v, tec2_v;
    uint16_t tec1_i, tec2_i;
    /* WP-ZONE：分区体温（16B）与阀状态 + 分区标志（2B）*/
    float    zone[4];
    uint8_t  valve, zflags;
} tcs_delta_src_t;

static inline size_t tcs_pl_snapshot(uint8_t *out, size_t cap, const tcs_snap_pl_t *s)
{
    if (cap < TCS_SNAP_PL_LEN) return 0;
    size_t o = 0;
    out[o++] = s->ver;
    tcs_put_u32(&out[o], s->seq); o += 4;
    tcs_put_u32(&out[o], s->ms);  o += 4;
    tcs_put_u32(&out[o], tcs_f2b(s->tc1_act)); o += 4;
    tcs_put_u32(&out[o], tcs_f2b(s->tc2_act)); o += 4;
    tcs_put_u32(&out[o], tcs_f2b(s->body));    o += 4;
    tcs_put_u32(&out[o], tcs_f2b(s->tc1_set)); o += 4;
    tcs_put_u32(&out[o], tcs_f2b(s->tc2_set)); o += 4;
    out[o++] = s->tec1; out[o++] = s->tec2; out[o++] = s->fan; out[o++] = s->mode;
    tcs_put_u16(&out[o], s->alarm); o += 2;
    out[o++] = s->online;
    tcs_put_u16(&out[o], s->fresh_ms); o += 2;
    out[o++] = s->badge;
    out[o++] = s->pump;
    /* m1"模式"页（末尾追加）*/
    out[o++] = s->tec_dir;
    tcs_put_i16(&out[o], s->tec1_v); o += 2;
    tcs_put_u16(&out[o], s->tec1_i); o += 2;
    tcs_put_i16(&out[o], s->tec2_v); o += 2;
    tcs_put_u16(&out[o], s->tec2_i); o += 2;
    /* i3（末尾追加）*/
    out[o++] = s->tec_cmd;
    out[o++] = s->tec_act;
    out[o++] = s->tec_known;
    /* WP-ZONE（末尾追加）*/
    for (int i = 0; i < 4; i++) { tcs_put_u32(&out[o], tcs_f2b(s->zone[i])); o += 4; }
    out[o++] = s->valve;
    out[o++] = s->zflags;
    return o;                              /* == TCS_SNAP_PL_LEN */
}

static inline int tcs_scan_snapshot(const uint8_t *pl, size_t len, tcs_snap_pl_t *s)
{
    if (len < TCS_SNAP_PL_LEN) return -1;
    size_t o = 0;
    s->ver = pl[o++];
    s->seq = tcs_get_u32(&pl[o]); o += 4;
    s->ms  = tcs_get_u32(&pl[o]); o += 4;
    s->tc1_act = tcs_b2f(tcs_get_u32(&pl[o])); o += 4;
    s->tc2_act = tcs_b2f(tcs_get_u32(&pl[o])); o += 4;
    s->body    = tcs_b2f(tcs_get_u32(&pl[o])); o += 4;
    s->tc1_set = tcs_b2f(tcs_get_u32(&pl[o])); o += 4;
    s->tc2_set = tcs_b2f(tcs_get_u32(&pl[o])); o += 4;
    s->tec1 = pl[o++]; s->tec2 = pl[o++]; s->fan = pl[o++]; s->mode = pl[o++];
    s->alarm = tcs_get_u16(&pl[o]); o += 2;
    s->online = pl[o++];
    s->fresh_ms = tcs_get_u16(&pl[o]); o += 2;
    s->badge = pl[o++];
    s->pump = pl[o++];
    /* m1"模式"页（末尾追加；长度不够在函数开头就已拒绝）*/
    s->tec_dir = pl[o++];
    s->tec1_v = tcs_get_i16(&pl[o]); o += 2;
    s->tec1_i = tcs_get_u16(&pl[o]); o += 2;
    s->tec2_v = tcs_get_i16(&pl[o]); o += 2;
    s->tec2_i = tcs_get_u16(&pl[o]); o += 2;
    /* i3（末尾追加；长度不够在函数开头就已拒绝）*/
    s->tec_cmd = pl[o++];
    s->tec_act = pl[o++];
    s->tec_known = pl[o++];
    /* WP-ZONE（末尾追加；长度不够在函数开头就已拒绝）*/
    for (int i = 0; i < 4; i++) { s->zone[i] = tcs_b2f(tcs_get_u32(&pl[o])); o += 4; }
    s->valve  = pl[o++];
    s->zflags = pl[o++];
    return 0;
}

static inline size_t tcs_pl_delta(uint8_t *out, size_t cap, uint16_t mask,
                                  const tcs_delta_src_t *d)
{
    size_t need = 2;
    if (mask & TCS_D_TC1_SET) need += 4;
    if (mask & TCS_D_TC2_SET) need += 4;
    if (mask & TCS_D_TEC)     need += 1;
    if (mask & TCS_D_FAN)     need += 1;
    if (mask & TCS_D_MODE)    need += 1;
    if (mask & TCS_D_ALARM)   need += 2;
    if (mask & TCS_D_BODY)    need += 4;
    if (mask & TCS_D_BADGE)   need += 1;
    if (mask & TCS_D_TEC_DIR) need += 1;
    if (mask & TCS_D_ELEC)    need += 8;
    if (mask & TCS_D_PUMP)    need += 1;
    if (mask & TCS_D_ZONE)    need += 16;
    if (mask & TCS_D_VALVE)   need += 2;
    if (cap < need) return 0;
    size_t o = 0;
    tcs_put_u16(&out[o], mask); o += 2;
    if (mask & TCS_D_TC1_SET) { tcs_put_u32(&out[o], tcs_f2b(d->tc1_set)); o += 4; }
    if (mask & TCS_D_TC2_SET) { tcs_put_u32(&out[o], tcs_f2b(d->tc2_set)); o += 4; }
    if (mask & TCS_D_TEC)     { out[o++] = d->tec; }
    if (mask & TCS_D_FAN)     { out[o++] = d->fan; }
    if (mask & TCS_D_MODE)    { out[o++] = d->mode; }
    if (mask & TCS_D_ALARM)   { tcs_put_u16(&out[o], d->alarm); o += 2; }
    if (mask & TCS_D_BODY)    { tcs_put_u32(&out[o], tcs_f2b(d->body)); o += 4; }
    if (mask & TCS_D_BADGE)   { out[o++] = d->badge; }
    /* m1"模式"页：mask 位序在低 8 位之后，字段也排在低 8 位的字段之后 */
    if (mask & TCS_D_TEC_DIR) { out[o++] = d->tec_dir; }
    if (mask & TCS_D_ELEC) {
        tcs_put_i16(&out[o], d->tec1_v); o += 2;
        tcs_put_u16(&out[o], d->tec1_i); o += 2;
        tcs_put_i16(&out[o], d->tec2_v); o += 2;
        tcs_put_u16(&out[o], d->tec2_i); o += 2;
    }
    /* WP-PUMP：mask 位序在 bit9 之后，字段也排在最后 */
    if (mask & TCS_D_PUMP)    { out[o++] = d->pump; }
    /* WP-ZONE：mask 位序在 bit10 之后，字段排在更后 */
    if (mask & TCS_D_ZONE) {
        for (int i = 0; i < 4; i++) { tcs_put_u32(&out[o], tcs_f2b(d->zone[i])); o += 4; }
    }
    if (mask & TCS_D_VALVE)   { out[o++] = d->valve; out[o++] = d->zflags; }
    return o;
}

static inline int tcs_scan_delta(const uint8_t *pl, size_t len, tcs_delta_src_t *d,
                                 uint16_t *mask_out)
{
    if (len < 2) return -1;
    uint16_t mask = tcs_get_u16(&pl[0]);
    size_t o = 2;
    if (mask & TCS_D_TC1_SET) { if (len < o+4) return -1; d->tc1_set = tcs_b2f(tcs_get_u32(&pl[o])); o += 4; }
    if (mask & TCS_D_TC2_SET) { if (len < o+4) return -1; d->tc2_set = tcs_b2f(tcs_get_u32(&pl[o])); o += 4; }
    if (mask & TCS_D_TEC)     { if (len < o+1) return -1; d->tec = pl[o++]; }
    if (mask & TCS_D_FAN)     { if (len < o+1) return -1; d->fan = pl[o++]; }
    if (mask & TCS_D_MODE)    { if (len < o+1) return -1; d->mode = pl[o++]; }
    if (mask & TCS_D_ALARM)   { if (len < o+2) return -1; d->alarm = tcs_get_u16(&pl[o]); o += 2; }
    if (mask & TCS_D_BODY)    { if (len < o+4) return -1; d->body = tcs_b2f(tcs_get_u32(&pl[o])); o += 4; }
    if (mask & TCS_D_BADGE)   { if (len < o+1) return -1; d->badge = pl[o++]; }
    if (mask & TCS_D_TEC_DIR) { if (len < o+1) return -1; d->tec_dir = pl[o++]; }
    if (mask & TCS_D_ELEC) {
        if (len < o+8) return -1;
        d->tec1_v = tcs_get_i16(&pl[o]); o += 2;
        d->tec1_i = tcs_get_u16(&pl[o]); o += 2;
        d->tec2_v = tcs_get_i16(&pl[o]); o += 2;
        d->tec2_i = tcs_get_u16(&pl[o]); o += 2;
    }
    /* WP-PUMP：bit10 的 1 字节排在最后 */
    if (mask & TCS_D_PUMP)    { if (len < o+1) return -1; d->pump = pl[o++]; }
    /* WP-ZONE：bit11 的 16 字节、bit12 的 2 字节排在更后 */
    if (mask & TCS_D_ZONE) {
        if (len < o+16) return -1;
        for (int i = 0; i < 4; i++) { d->zone[i] = tcs_b2f(tcs_get_u32(&pl[o])); o += 4; }
    }
    if (mask & TCS_D_VALVE)   { if (len < o+2) return -1; d->valve = pl[o++]; d->zflags = pl[o++]; }
    *mask_out = mask;
    return 0;
}

/* ====== 0x22 TCS_INFO（U 线 W3：ESP32→H743 设备信息，免 ARQ 周期推送）======
 * 载荷 = UTF-8 文本，每行 "key=value"，行间 '\n'，结尾不带 '\n'；总长 ≤ TCS_INFO_MAX_LEN。
 * 现有键：ssid（热点名）/ pass（热点密码）/ url（控制台网址）/ fw（主控固件版本）。
 * 值里的 '\n' 与 '=' 被换成空格（保证一行一键）；键为空或含这两个字符的整对跳过。
 * 旧屏固件对未知消息号静默丢弃（on_frame 的 default 分支）→ 前向兼容。*/
#define TCS_INFO_MAX_LEN     120

/* 编 n 对 key=value。返回载荷字节数（不含结尾 NUL）；一对都放不下或参数非法返回 0。*/
static inline size_t tcs_pl_info(char *out, size_t cap, const char *const *keys,
                                 const char *const *vals, int n)
{
    size_t o = 0;
    if (!out || cap < 2 || !keys || !vals || n <= 0) return 0;
    out[0] = '\0';
    for (int i = 0; i < n; i++) {
        const char *k = keys[i] ? keys[i] : "";
        const char *v = vals[i] ? vals[i] : "";
        if (!*k || strchr(k, '=') || strchr(k, '\n')) continue;
        size_t need = strlen(k) + 1u + strlen(v) + (o ? 1u : 0u);
        if (need > cap - 1u - o) return 0;      /* 放不下：整条不发（收端不做半截解析）*/
        if (o) out[o++] = '\n';
        while (*k) out[o++] = *k++;
        out[o++] = '=';
        while (*v) { out[o++] = (*v == '\n' || *v == '=') ? ' ' : *v; v++; }
    }
    out[o] = '\0';
    return o;
}

/* 取 key 对应的值（拷贝到 out，含 NUL）。返回值长度；未找到/参数非法/值放不下返回 -1
 * （热点名与密码不能被截断显示——放不下宁可显示"未知"）。*/
static inline int tcs_info_get(const char *pl, size_t len, const char *key,
                               char *out, size_t cap)
{
    if (!pl || !key || !out || cap == 0) return -1;
    size_t klen = strlen(key);
    if (klen == 0) return -1;
    size_t i = 0;
    while (i <= len) {
        size_t j = i;
        while (j < len && pl[j] != '\n') j++;
        if (j - i > klen && pl[i + klen] == '=' && memcmp(pl + i, key, klen) == 0) {
            size_t vlen = j - i - klen - 1u;
            if (vlen >= cap) return -1;
            memcpy(out, pl + i + klen + 1u, vlen);
            out[vlen] = '\0';
            return (int)vlen;
        }
        if (j >= len) break;
        i = j + 1u;
    }
    return -1;
}

#endif /* TCS_PROTO_H */
