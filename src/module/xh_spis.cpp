/**
 * @file    xh_spis.cpp
 * @brief   X-HiBer-SPIStream 模块层：记录编解码、请求/应答配对、往返延迟统计。
 *
 * 两个角色共用同一套记录格式：
 *   MASTER  发请求、解析应答、计量延迟；
 *   SERVANT 解析请求、调用 transfer 回调真正驱动 SPI、回送应答。
 *
 * 线程模型：Source/Sink 由 CANStream 的会话线程（或 XH_CANS_v1_Poll）调用；
 * 应用 API（Read/Write）在业务线程里阻塞等待应答。
 *
 * 延迟用 DWT 周期计数器计量（168 MHz 下 1 µs ≈ 168 周期），比 1 ms 的 tick 精确得多。
 */
#include "xh_spis.h"
#include "xh_spis.hpp"

#include "xh_cans.h"

/* DWT 周期计数器：拿到 CMSIS 设备头才有；没有就退回 1ms tick 的粗粒度。 */
#if defined(__has_include)
#  if __has_include("stm32f4xx.h")
#    include "stm32f4xx.h"
#    define XH_SPIS_HAVE_DWT 1
#  endif
#endif

#include <cstring>

namespace
{

constexpr uint8_t kMaxData = XH_SPIS_DATA_BYTES;
constexpr uint32_t kCyclesPerUs = 168u; /* STM32F407 @168MHz */

struct Record {
  uint8_t op;
  uint8_t reg;
  uint8_t seq;
  uint8_t len;
  uint8_t data[kMaxData];
};

XH_SPIS_Role s_role;
XH_SPIS_TransferFn s_transfer;
void *s_transfer_ctx;
XH_SPIS_Stats s_stats;

/* MASTER：已发出、等待应答的请求 */
Record s_pend;
bool s_pend_active;
bool s_pend_sent;
uint32_t s_pend_t0_cycles;

/* MASTER：应答结果 */
uint8_t s_rx[kMaxData];
uint8_t s_rx_len;
bool s_done;
XH_Status s_result;

/* SERVANT：待回送的应答队列。
   原来是单槽：下一条请求在应答发出前到达就会覆盖上一条，实测 66 次执行只回了 5 条。 */
constexpr uint32_t kRespQueue = 4u;
Record s_resp[kRespQueue];
uint32_t s_resp_head;
uint32_t s_resp_tail;
uint32_t s_resp_overwrite;

uint8_t s_seq;
uint32_t s_req_recv;
uint32_t s_xfer_done;
bool s_inited;

uint32_t Cycles(void)
{
#if defined(XH_SPIS_HAVE_DWT) && defined(DWT_CTRL_CYCCNTENA_Msk)
  return DWT->CYCCNT;
#else
  return XH_OS_v1_TickGet() * 1000u; /* 退回毫秒粒度（单位仍是"微秒计数"） */
#endif
}

void Encode(const Record &r, uint8_t *out)
{
  out[0] = r.op;
  out[1] = r.reg;
  out[2] = r.seq;
  out[3] = r.len;
  const uint8_t n = (r.len > kMaxData) ? kMaxData : r.len;
  for (uint8_t i = 0u; i < n; ++i) {
    out[4u + i] = r.data[i];
  }
  for (uint8_t i = n; i < kMaxData; ++i) {
    out[4u + i] = 0u;
  }
}

bool Decode(const uint8_t *in, uint32_t len, Record *out)
{
  if ((in == nullptr) || (out == nullptr) || (len < XH_SPIS_RECORD_BYTES)) {
    return false;
  }
  out->op = in[0];
  out->reg = in[1];
  out->seq = in[2];
  out->len = in[3];
  if (out->len > kMaxData) {
    return false;
  }
  std::memcpy(out->data, &in[4], kMaxData);
  return true;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* 记录泵：由 CANStream 的源/汇回调驱动                                      */
/* ------------------------------------------------------------------------- */
extern "C" {

/**
 * @brief CANStream 源回调：本库要发出去字节。
 *        应用在 XH_CANS_Config 里把 src_fn 设成它即可。
 */
uint32_t XH_SPIS_v1_Source(void *ctx, uint8_t *buf, uint32_t cap)
{
  (void)ctx;
  if ((buf == nullptr) || (cap < XH_SPIS_RECORD_BYTES) || !s_inited) {
    return 0u;
  }

  const uint32_t token = XH_OS_v1_CriticalEnter();

  /* 服务端优先级更高：有应答就先把应答发出去 */
  if (s_resp_head != s_resp_tail) {
    Encode(s_resp[s_resp_tail], buf);
    s_resp_tail = (s_resp_tail + 1u) % kRespQueue;
    XH_OS_v1_CriticalExit(token);
    return XH_SPIS_RECORD_BYTES;
  }

  if (s_pend_active && !s_pend_sent) {
    Encode(s_pend, buf);
    s_pend_sent = true;
    s_pend_t0_cycles = Cycles();
    XH_OS_v1_CriticalExit(token);
    return XH_SPIS_RECORD_BYTES;
  }

  XH_OS_v1_CriticalExit(token);
  return 0u;
}

/**
 * @brief CANStream 汇回调：对端发来的字节。
 *        应用在 XH_CANS_Config 里把 dst_fn 设成它即可。
 */
void XH_SPIS_v1_Sink(void *ctx, const uint8_t *data, uint32_t len)
{
  (void)ctx;
  Record r;
  if (!s_inited || !Decode(data, len, &r)) {
    ++s_stats.errors;
    return;
  }

  if (s_role == XH_SPIS_ROLE_MASTER) {
    /* 只认应答；seq 不匹配视为陈旧应答丢弃 */
    if ((r.op != XH_SPIS_OP_READ_ACK) && (r.op != XH_SPIS_OP_WRITE_ACK)) {
      ++s_stats.errors;
      return;
    }
    if (!s_pend_active || (r.seq != s_pend.seq)) {
      return; /* 迟到的应答，忽略（不计错误） */
    }
    ++s_stats.responses;
    /* 延迟：从请求真正发出到应答到达 */
    const uint32_t dt = Cycles() - s_pend_t0_cycles;
    const uint32_t us = dt / kCyclesPerUs;
    if ((s_stats.latency_count == 0u) || (us < s_stats.latency_min_us)) {
      s_stats.latency_min_us = us;
    }
    if (us > s_stats.latency_max_us) {
      s_stats.latency_max_us = us;
    }
    s_stats.latency_sum_us += us;
    ++s_stats.latency_count;

    s_rx_len = r.len;
    std::memcpy(s_rx, r.data, kMaxData);
    s_result = XH_STATUS_OK;
    s_pend_active = false;
    s_done = true;
    return;
  }

  /* 服务端：执行真正的事务，把结果排进待发队列 */
  ++s_req_recv;
  if ((r.op != XH_SPIS_OP_READ) && (r.op != XH_SPIS_OP_WRITE)) {
    ++s_stats.errors;
    return;
  }
  if (s_transfer == nullptr) {
    ++s_stats.errors;
    return;
  }

  uint8_t tx[kMaxData] = {0};
  uint8_t rx[kMaxData] = {0};
  std::memcpy(tx, r.data, kMaxData);
  if (s_transfer(s_transfer_ctx, tx, rx, kMaxData) != 0) {
    ++s_stats.errors;
    return;
  }

  ++s_xfer_done;
  const uint32_t next = (s_resp_head + 1u) % kRespQueue;
  if (next == s_resp_tail) {
    ++s_resp_overwrite;              /* 队列满：丢最旧的一条 */
    s_resp_tail = (s_resp_tail + 1u) % kRespQueue;
  }
  Record &slot = s_resp[s_resp_head];
  slot.op = (r.op == XH_SPIS_OP_READ) ? XH_SPIS_OP_READ_ACK : XH_SPIS_OP_WRITE_ACK;
  slot.reg = r.reg;
  slot.seq = r.seq;
  slot.len = r.len;
  std::memcpy(slot.data, rx, kMaxData);
  s_resp_head = next;
}

/* ------------------------------------------------------------------------- */
/* 应用 API                                                                  */
/* ------------------------------------------------------------------------- */
XH_Status XH_SPIS_v1_Init(const XH_SPIS_Config *cfg)
{
  if (cfg == nullptr) {
    return XH_STATUS_ARG_ERR;
  }
  if ((cfg->role == XH_SPIS_ROLE_SERVANT) && (cfg->transfer == nullptr)) {
    return XH_STATUS_ARG_ERR;
  }

  s_role = cfg->role;
  s_transfer = cfg->transfer;
  s_transfer_ctx = cfg->transfer_ctx;
  s_stats = {};
  s_pend = {};
  s_pend_active = false;
  s_pend_sent = false;
  s_resp_head = 0u;
  s_resp_tail = 0u;
  s_resp_overwrite = 0u;
  s_done = false;
  s_result = XH_STATUS_OK;
  s_seq = 0u;
  s_req_recv = 0u;
  s_xfer_done = 0u;
  s_rx_len = 0u;

  /* DWT 周期计数器：用于微秒级延迟计量 */
  #if defined(XH_SPIS_HAVE_DWT) && defined(DWT_CTRL_CYCCNTENA_Msk)
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0u;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  #endif

  s_inited = true;
  return XH_STATUS_OK;
}

XH_Status XH_SPIS_v1_Start(void)
{
  return s_inited ? XH_STATUS_OK : XH_STATUS_STATE_ERR;
}

void XH_SPIS_v1_Poll(void)
{
  /* 记录泵由 CANStream 的会话线程驱动；无 RTOS 时应用调本函数之前应先调
     XH_CANS_v1_Poll()，这里没有额外工作。保留接口以统一生命周期。 */
}

XH_Status XH_SPIS_v1_Read(uint8_t reg, uint8_t *buf, uint8_t len, uint32_t timeout_ms)
{
  if ((buf == nullptr) || (len == 0u) || (len > kMaxData)) {
    return XH_STATUS_ARG_ERR;
  }
  if (!s_inited || (s_role != XH_SPIS_ROLE_MASTER)) {
    return XH_STATUS_STATE_ERR;
  }
  if (s_pend_active) {
    return XH_STATUS_BUSY;
  }

  const uint32_t token = XH_OS_v1_CriticalEnter();
  s_pend.op = XH_SPIS_OP_READ;
  s_pend.reg = reg;
  s_pend.seq = s_seq++;
  s_pend.len = len;
  std::memset(s_pend.data, 0, sizeof(s_pend.data));
  s_pend_active = true;
  s_pend_sent = false;
  s_done = false;
  s_result = XH_STATUS_TIMEOUT;
  ++s_stats.requests;
  XH_OS_v1_CriticalExit(token);

  const uint32_t t0 = XH_OS_v1_TickGet();
  while (!s_done) {
    if ((XH_OS_v1_TickGet() - t0) >= timeout_ms) {
      const uint32_t t = XH_OS_v1_CriticalEnter();
      s_pend_active = false;
      ++s_stats.timeouts;
      s_result = XH_STATUS_TIMEOUT;
      XH_OS_v1_CriticalExit(t);
      return XH_STATUS_TIMEOUT;
    }
    XH_OS_v1_Delay(1u);
  }

  if (s_result == XH_STATUS_OK) {
    std::memcpy(buf, s_rx, len);
  }
  return s_result;
}

XH_Status XH_SPIS_v1_Write(uint8_t reg, const uint8_t *data, uint8_t len, uint32_t timeout_ms)
{
  if ((data == nullptr) || (len == 0u) || (len > kMaxData)) {
    return XH_STATUS_ARG_ERR;
  }
  if (!s_inited || (s_role != XH_SPIS_ROLE_MASTER)) {
    return XH_STATUS_STATE_ERR;
  }
  if (s_pend_active) {
    return XH_STATUS_BUSY;
  }

  const uint32_t token = XH_OS_v1_CriticalEnter();
  s_pend.op = XH_SPIS_OP_WRITE;
  s_pend.reg = reg;
  s_pend.seq = s_seq++;
  s_pend.len = len;
  std::memset(s_pend.data, 0, sizeof(s_pend.data));
  std::memcpy(s_pend.data, data, len);
  s_pend_active = true;
  s_pend_sent = false;
  s_done = false;
  s_result = XH_STATUS_TIMEOUT;
  ++s_stats.requests;
  XH_OS_v1_CriticalExit(token);

  const uint32_t t0 = XH_OS_v1_TickGet();
  while (!s_done) {
    if ((XH_OS_v1_TickGet() - t0) >= timeout_ms) {
      const uint32_t t = XH_OS_v1_CriticalEnter();
      s_pend_active = false;
      ++s_stats.timeouts;
      s_result = XH_STATUS_TIMEOUT;
      XH_OS_v1_CriticalExit(t);
      return XH_STATUS_TIMEOUT;
    }
    XH_OS_v1_Delay(1u);
  }
  return s_result;
}

XH_Status XH_SPIS_v1_GetStats(XH_SPIS_Stats *out)
{
  if (out == nullptr) {
    return XH_STATUS_PTR_NULL;
  }
  s_stats.servant_reqs = s_req_recv;
  s_stats.servant_xfers = s_xfer_done;
  s_stats.servant_dropped = s_resp_overwrite;
  *out = s_stats;
  return XH_STATUS_OK;
}

const char *XH_SPIS_v1_Version(void)
{
  return XH_SPIS_VERSION_STRING_VALUE;
}

}  // extern "C"

// ===========================================================================
// 权威接口（C++）：XH::SPIS
// ===========================================================================
namespace XH {
namespace SPIS {
inline namespace v1 {

uint32_t Latency::MinUs()
{
  return s_stats.latency_min_us;
}

uint32_t Latency::AvgUs()
{
  return (s_stats.latency_count == 0u) ? 0u : (s_stats.latency_sum_us / s_stats.latency_count);
}

uint32_t Latency::MaxUs()
{
  return s_stats.latency_max_us;
}

uint32_t Latency::Samples()
{
  return s_stats.latency_count;
}

XH_Status Core::Init(const XH_SPIS_Config *cfg)
{
  return XH_SPIS_v1_Init(cfg);
}

XH_Status Core::Start()
{
  return XH_SPIS_v1_Start();
}

XH_Status Core::Read(uint8_t reg, uint8_t *buf, uint8_t len, uint32_t timeout_ms)
{
  return XH_SPIS_v1_Read(reg, buf, len, timeout_ms);
}

XH_Status Core::Write(uint8_t reg, const uint8_t *data, uint8_t len, uint32_t timeout_ms)
{
  return XH_SPIS_v1_Write(reg, data, len, timeout_ms);
}

void Core::Poll()
{
  XH_SPIS_v1_Poll();
}

XH_Status Core::Stats(XH_SPIS_Stats *out)
{
  return XH_SPIS_v1_GetStats(out);
}

const char *Core::Version()
{
  return XH_SPIS_v1_Version();
}

uint32_t Core::Source(void *ctx, uint8_t *buf, uint32_t cap)
{
  return XH_SPIS_v1_Source(ctx, buf, cap);
}

void Core::Sink(void *ctx, const uint8_t *data, uint32_t len)
{
  XH_SPIS_v1_Sink(ctx, data, len);
}

}  // namespace v1
}  // namespace SPIS
}  // namespace XH
