# X-HiBer-SPIStream

把 SPI 事务经 X-HiBer-CANStream 透传到对端执行，并计量往返延迟。

## 定位

- **字节级透传**：MASTER 提供要放上总线的事务字节，SERVANT 把它们原样打到 SPI 上，
  并把同拍收到的字节送回。命令帧（如 BMI088 的 `reg|0x80 + 哑元`）由掌握器件知识的
  一端构造，通道只搬字节。
- **延迟计量**：DWT 周期计数器（168 cycles/µs），min/avg/max + 样本数。
- **角色**：MASTER 发请求/配应答/测延迟；SERVANT 解析请求、驱动 SPI、回送应答
  （应答环形队列深度 4）。

## 线上记录（定长 8 字节 = 一条 CANStream 定长记录）

```
[0] op    : 0x01 事务请求 / 0x81 事务应答
[1] seq   : 事务序号（配对用）
[2] len   : 事务字节数 1..4
[3]       : 保留 0
[4..7]    : 请求 = 要打上 SPI 的字节；应答 = SPI 同拍收到的字节
```

> **勘误（v0.1 → 现）**：最初用「op + 寄存器地址」的读/写语义，但 SERVANT 从未把
> reg 变成总线命令（实际打出去的是全 0），寄存器语义是假的；改为字节级透传
> （`XH_SPIS_v1_Transfer`）后语义才成立。旧 `Read/Write` 已删除。

## 用法

```c
/* SERVANT（真正驱动 SPI 的一侧） */
XH_SPIS_Config cfg = {
  .role = XH_SPIS_ROLE_SERVANT,
  .session = cans_session,
  .transfer = my_spi_byte_pump,   /* ctx, tx, rx, len；自己管片选，逐字节 */
  .transfer_ctx = NULL,
  .timeout_ms = 300,
};
XH_SPIS_v1_Init(&cfg);
/* 挂到 XH_CANS_Config 的 src_fn=XH_SPIS_v1_Source / dst_fn=XH_SPIS_v1_Sink，
   record_len = XH_SPIS_RECORD_BYTES，RECORD_FIXED 模式 */

/* MASTER */
uint8_t tx[2] = {0x00u | 0x80u, 0x55u};  /* BMI088 陀螺 CHIP_ID 读命令 */
uint8_t rx[2] = {0};
XH_SPIS_v1_Transfer(tx, 2u, rx, 300u);   /* 成功时 rx[1] == 0x0F */
```

C++ 权威接口：`XH::SPIS::v1::{Core, Latency, Record}`（`Core::Transfer/Stats`，
`Latency::MinUs/AvgUs/MaxUs/Samples`）。

## 统计与观测

`XH_SPIS_Stats`：`requests / responses / timeouts / errors / late_acks`
（应答到达但无匹配请求——区分"没回来"与"回来晚"）/ `latency_{min,sum,max}_us /
latency_count` / SERVANT 侧 `servant_reqs / servant_xfers / servant_dropped`。

## 实测（RM C 双板，BMI088 陀螺 die，2026-12-08）

- 场景：板B=MASTER 经 CAN 读板A 陀螺（CHIP_ID 与 RATE_X），请求间隔 500 ms，
  超时 300 ms；总线上还有 100 B CANP 大包（50 ms 周期）与 CANStream demo 流量。
- 稳态 30 s 窗口：**171 请求 / 170 应答（99.4%）**，1 次超时与调试器附着同时刻
  （OpenOCD 连接瞬间的 CPU 停顿），`late=0`、`err=0`；
- 延迟：**min 3.99 ms**（≈4 个 1 ms 会话线程节拍的下限），**窗口均值 8.7 ms**
  （Δsum/Δcount = 1486492/170）；开机不同步窗口峰值 ~296 ms（两板启动时序错开
  + 期间软复位，计数器为开机累计，分析时用窗口差分）；
- SERVANT 侧：`req_recv == xfer_done`（每一条到达的请求都执行并应答），
  `resp_overwrite = 0`（深度 4 应答队列从未溢出）。

## 已知边界

- 一个 SPIS 实例绑一条片选（SERVANT 的 transfer 回调自己管 CS）；要同时透传
  两颗 die（如 BMI088 加速度），需要第二个会话/实例或记录格式 v2 增加 CS 字节。
- `Transfer` 单记录 ≤ 4 字节事务；更长的事务需要分片（暂未实现）。
- MASTER 一次只允许一个在途请求（`s_pend` 单槽，重复调用返回 BUSY）。
