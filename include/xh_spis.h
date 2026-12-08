/**
 * @file    xh_spis.h
 * @brief   X-HiBer-SPIStream —— 把 SPI 事务经 X-HiBer-CANStream 透传到对端，
 *          并在对端重新解码成 SPI 操作执行，同时计量往返延迟。
 *
 * 定位：
 *   - **底层**（字节级）SPI 事务原语：MASTER 提供要放上总线的事务字节，
 *     SERVANT 把这些字节原样打到 SPI 上，并把同拍收到的字节送回；
 *   - **通道**（CAN）只搬字节，不理解 SPI 语义；
 *   - **延迟**（往返）在本地计量，给出 min/avg/max。
 *
 * 线上记录（定长 8 字节，正好一条 CANStream 定长记录）：
 *   [0] op    : 0x01 事务请求 / 0x81 事务应答
 *   [1] seq   : 事务序号（请求与应答配对用）
 *   [2] len   : 实际事务字节数（1..4）
 *   [3]       : 保留（0）
 *   [4..7]    : 请求 = 要打上 SPI 的字节；应答 = SPI 同拍收到的字节
 *
 * 说明：v0.1 曾用「op+寄存器地址」的读/写语义，但 SERVANT 端从未把 reg 变成
 * 总线命令（实际打出去的是全 0），语义是假的；改为字节级透传后，命令帧
 * （如 BMI088 的 reg|0x80 + 哑元）由掌握器件知识的一端构造。
 *
 * 依赖：X-HiBer-CANStream（通道）、X-HiBer-UART/CAN/CANP（间接）、X-HiBer-OS。
 */
#ifndef XH_SPIS_H
#define XH_SPIS_H

#include "xh_def.h"
#include "xh_os.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief 一条线上记录的字节数（定长）。 */
#define XH_SPIS_RECORD_BYTES 8u
/** @brief 单条记录最多携带的事务字节数。 */
#define XH_SPIS_DATA_BYTES 4u

/** @brief 记录里的操作码。 */
typedef enum XH_SPIS_Op : uint8_t {
  XH_SPIS_OP_XFER = 0x01u,      /**< 事务请求：data[] = 要打上 SPI 的字节 */
  XH_SPIS_OP_XFER_ACK = 0x81u   /**< 事务应答：data[] = SPI 同拍收到的字节 */
} XH_SPIS_Op;

/** @brief 本端角色。 */
typedef enum XH_SPIS_Role : int32_t {
  XH_SPIS_ROLE_MASTER = 0, /**< 发起方：产生请求、解析应答、计量延迟 */
  XH_SPIS_ROLE_SERVANT = 1 /**< 执行方：解析请求、真正驱动 SPI、回送应答 */
} XH_SPIS_Role;

/**
 * @brief 执行一次 SPI 事务的回调（执行方使用）。
 *
 * @param ctx  上下文
 * @param tx   要发出去的字节（MOSI），长度 len
 * @param rx   收进来的字节（MISO），长度 len；实现方必须填满
 * @param len  字节数
 * @return     0 成功，非 0 失败
 */
typedef int32_t (*XH_SPIS_TransferFn)(void *ctx, const uint8_t *tx, uint8_t *rx, uint32_t len);

/** @brief 统计（含往返延迟）。 */
typedef struct XH_SPIS_Stats {
  uint32_t requests;      /**< 发出的请求数 */
  uint32_t responses;     /**< 收到的应答数（seq 匹配） */
  uint32_t timeouts;      /**< 超时未应答 */
  uint32_t errors;        /**< 记录格式错误 / 底层失败 */
  uint32_t late_acks;     /**< 应答到达但已无匹配请求（seq 不符或已超时） */
  uint32_t latency_min_us;
  uint32_t latency_max_us;
  uint32_t latency_sum_us;
  uint32_t latency_count; /**< 参与统计的样本数，avg = sum/count */
  uint32_t servant_reqs;  /**< SERVANT：收到的请求记录数 */
  uint32_t servant_xfers; /**< SERVANT：实际执行的 SPI 事务数 */
  uint32_t servant_dropped; /**< SERVANT：应答队列溢出丢弃数 */
} XH_SPIS_Stats;

/** @brief 配置。 */
typedef struct XH_SPIS_Config {
  XH_SPIS_Role role;
  /**
   * @brief 承载本会话的 CANStream 会话句柄（由 XH_CANS_v1_Open 得到）。
   *        仅作登记与诊断；本库通过导出 XH_SPIS_v1_Source / XH_SPIS_v1_Sink
   *        两个回调挂在 XH_CANS_Config 上，自己不碰 CAN。
   */
  void *session;
  /** @brief 服务端执行 SPI 事务的回调；MASTER 角色可留空。 */
  XH_SPIS_TransferFn transfer;
  void *transfer_ctx;
  /** @brief 应答超时（毫秒）；超时计一次 timeouts，并让调用返回 TIMEOUT。 */
  uint32_t timeout_ms;
} XH_SPIS_Config;

/**
 * @brief CANStream 源回调：把待发记录交给流（挂到 XH_CANS_Config::src_fn）。
 *        record_len 必须配成 XH_SPIS_RECORD_BYTES（8），模式用 RECORD_FIXED。
 */
uint32_t XH_SPIS_v1_Source(void *ctx, uint8_t *buf, uint32_t cap);

/** @brief CANStream 汇回调：解析对端记录（挂到 XH_CANS_Config::dst_fn）。 */
void XH_SPIS_v1_Sink(void *ctx, const uint8_t *data, uint32_t len);

XH_Status XH_SPIS_v1_Init(const XH_SPIS_Config *cfg);
XH_Status XH_SPIS_v1_Start(void);

/**
 * @brief 执行一次 SPI 事务（经 CAN 透传到 SERVANT）：
 *        把 tx[0..len) 逐字节打上总线，收到的同拍字节写进 rx[0..len)。
 *
 *        命令帧由调用方构造（如 BMI088 陀螺读寄存器 r：
 *        tx = {r|0x80, 0x55}，结果在 rx[1]）。
 *
 * @param tx         事务字节（1..4）
 * @param len        字节数
 * @param rx         出参：同拍收到的字节（可为空，只要发起不要结果）
 * @param timeout_ms 应答等待上限
 */
XH_Status XH_SPIS_v1_Transfer(const uint8_t *tx, uint8_t len, uint8_t *rx,
                              uint32_t timeout_ms);

/** @brief 让底层记录泵跑一步（无 RTOS 时在循环里调；有线程时由线程调）。 */
void XH_SPIS_v1_Poll(void);

XH_Status XH_SPIS_v1_GetStats(XH_SPIS_Stats *out);

const char *XH_SPIS_v1_Version(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XH_SPIS_H */
