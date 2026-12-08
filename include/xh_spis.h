/**
 * @file    xh_spis.h
 * @brief   X-HiBer-SPIStream —— 把 SPI 事务经 X-HiBer-CANStream 透传到对端，
 *          并在对端重新解码成 SPI 操作执行，同时计量往返延迟。
 *
 * 定位：
 *   - **底层**（寄存器级）SPI 事务原语：读写寄存器、批量读写；
 *   - **通道**（CAN）只搬字节，不理解 SPI 语义；
 *   - **延迟**（往返）在本地计量，给出 min/avg/max。
 *
 * 线上记录（定长 8 字节，正好一条 CANStream 定长记录）：
 *   [0] op    : 0x01 读请求 / 0x02 写请求 / 0x81 读应答 / 0x82 写确认
 *   [1] reg   : 寄存器地址
 *   [2] seq   : 事务序号（请求与应答配对用）
 *   [3] len   : 有效数据字节数（0..4）
 *   [4..7]    : 数据（大端无关，按字节序原样搬运）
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
/** @brief 单条记录最多携带的数据字节数。 */
#define XH_SPIS_DATA_BYTES 4u

/** @brief 记录里的操作码。 */
typedef enum XH_SPIS_Op : uint8_t {
  XH_SPIS_OP_READ = 0x01u,       /**< 读请求 */
  XH_SPIS_OP_WRITE = 0x02u,      /**< 写请求 */
  XH_SPIS_OP_READ_ACK = 0x81u,   /**< 读应答 */
  XH_SPIS_OP_WRITE_ACK = 0x82u   /**< 写确认 */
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
  uint32_t responses;     /**< 收到的应答数 */
  uint32_t timeouts;      /**< 超时未应答 */
  uint32_t errors;        /**< 记录格式错误 / 底层失败 */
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

/** @brief 读寄存器：发一条读请求，等应答，把数据拷到 buf。 */
XH_Status XH_SPIS_v1_Read(uint8_t reg, uint8_t *buf, uint8_t len, uint32_t timeout_ms);

/** @brief 写寄存器：发一条写请求；服务端回 ACK 后返回。 */
XH_Status XH_SPIS_v1_Write(uint8_t reg, const uint8_t *data, uint8_t len, uint32_t timeout_ms);

/** @brief 让底层记录泵跑一步（无 RTOS 时在循环里调；有线程时由线程调）。 */
void XH_SPIS_v1_Poll(void);

XH_Status XH_SPIS_v1_GetStats(XH_SPIS_Stats *out);

const char *XH_SPIS_v1_Version(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XH_SPIS_H */
