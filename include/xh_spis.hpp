/**
 * @file    xh_spis.hpp
 * @brief   X-HiBer-SPIStream 的权威接口（C++）。
 *
 * 这是**默认接口**：用户直接用这里的类；`xh_spis.h` 里的 C 函数是浅封装兼容层。
 * 约定：无虚函数、无异常、无 RTTI、无动态分配。
 */
#ifndef XH_SPIS_HPP
#define XH_SPIS_HPP

#include "xh_spis.h"

namespace XH {
namespace SPIS {
/** @brief 当前默认 API 版本；将来加 v2 时把 inline 从 v1 换成 v2 即可切换。 */
inline namespace v1 {

/** @brief 往返延迟统计。 */
class Latency {
 public:
  /** @brief 最小 / 平均 / 最大（微秒）；没有样本时返回 0。 */
  static uint32_t MinUs();
  static uint32_t AvgUs();
  static uint32_t MaxUs();
  /** @brief 样本数。 */
  static uint32_t Samples();
};

/** @brief SPI 事务记录（8 字节线上格式的 C++ 视图）。 */
struct Record {
  uint8_t op;    /**< XH_SPIS_Op */
  uint8_t reg;   /**< 寄存器地址 */
  uint8_t seq;   /**< 事务序号 */
  uint8_t len;   /**< 数据字节数 0..4 */
  uint8_t data[XH_SPIS_DATA_BYTES];

  static constexpr uint32_t Bytes() { return XH_SPIS_RECORD_BYTES; }
};

/**
 * @brief 流的一端。
 *
 * 用法（MASTER）：
 * @code
 * XH::SPIS::Core::Init(&cfg);
 * uint8_t who = 0;
 * XH::SPIS::Core::Read(0x75u, &who, 1u, 100u);
 * @endcode
 */
class Core {
 public:
  static XH_Status Init(const XH_SPIS_Config *cfg);
  static XH_Status Start();

  /** @brief 读寄存器（阻塞直到应答或超时）。 */
  static XH_Status Read(uint8_t reg, uint8_t *buf, uint8_t len,
                        uint32_t timeout_ms = 100u);

  /** @brief 写寄存器（阻塞直到 ACK 或超时）。 */
  static XH_Status Write(uint8_t reg, const uint8_t *data, uint8_t len,
                         uint32_t timeout_ms = 100u);

  /** @brief 无 RTOS 时的泵（有 CANStream 线程时无需调用）。 */
  static void Poll();

  static XH_Status Stats(XH_SPIS_Stats *out);
  static const char *Version();

  /** @brief 挂到 XH_CANS_Config 的 src_fn / dst_fn。 */
  static uint32_t Source(void *ctx, uint8_t *buf, uint32_t cap);
  static void Sink(void *ctx, const uint8_t *data, uint32_t len);
};

}  // namespace v1
}  // namespace SPIS
}  // namespace XH

#endif /* XH_SPIS_HPP */
