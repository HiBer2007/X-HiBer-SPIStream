# X-HiBer-SPIStream

把 SPI 事务经 X-HiBer-CANStream 透传到对端执行，并用 DWT 周期计数器计量往返延迟。

## 定位

- **字节级透传**：调用方提供要放上 SPI 总线的事务字节，对端把它们原样打到 SPI 上，并把同拍收到的字节送回。命令帧（如 BMI088 的 `reg|0x80 + 哑元`）由掌握器件知识的一端构造，本库不解释寄存器语义。
- **延迟计量**：DWT 周期计数器（168 cycles/µs @168 MHz），min/avg/max 与样本数一起给出。
- **角色**：`MASTER` 发请求、配对应答、测延迟；`SERVANT` 解析请求、驱动 SPI、回送应答（应答环形队列深度 4）。

适用场景：器件挂在远端节点上（例如陀螺仪在从板），控制板需要像本地一样对它做寄存器级访问。

## 依赖

X-HiBer-CANStream（通道）、X-HiBer-CAN / CANP / UART（间接）、X-HiBer-OS。

## 线上记录（定长 8 字节 = 一条 CANStream 定长记录）

```
[0] op    : 0x01 事务请求 / 0x81 事务应答
[1] seq   : 事务序号（请求与应答配对）
[2] len   : 事务字节数 1..4
[3]       : 保留 0
[4..7]    : 请求 = 要打上 SPI 的字节；应答 = SPI 同拍收到的字节
```

## 集成

```cmake
set(XH_SPIS_LIB_TYPE "STATIC" CACHE STRING "" FORCE)  # 或 OBJECT
add_subdirectory(submodules/X-HiBer-SPIStream)
target_link_libraries(app PRIVATE xhiber_spis)
```

## 快速上手

SERVANT（真正驱动 SPI 的一侧）：

```c
XH_CANS_Config cans = {
    .name = "spis", .src_fn = XH_SPIS_v1_Source, .dst_fn = XH_SPIS_v1_Sink,
    .chunk = XH_SPIS_RECORD_BYTES, .record = XH_CANS_RECORD_FIXED,
    .record_len = XH_SPIS_RECORD_BYTES, /* 其余字段同普通 CANStream 会话 */
};
XH_CANS_v1_Open(&cans, &session);

XH_SPIS_Config cfg = {
    .role = XH_SPIS_ROLE_SERVANT,
    .session = session,
    .transfer = my_spi_byte_pump,   /* int32_t (*)(ctx, tx, rx, len)：自管片选、逐字节 */
    .timeout_ms = 300,
};
XH_SPIS_v1_Init(&cfg);
```

MASTER：

```c
XH_SPIS_Config cfg = { .role = XH_SPIS_ROLE_MASTER, .session = session, .timeout_ms = 300 };
XH_SPIS_v1_Init(&cfg);

uint8_t tx[2] = {0x00u | 0x80u, 0x55u};   /* BMI088 陀螺 CHIP_ID 读命令 */
uint8_t rx[2] = {0};
XH_SPIS_v1_Transfer(tx, 2u, rx, 300u);    /* 成功时 rx[1] == 0x0F */
```

C++ 权威接口：`XH::SPIS::v1::Core`（`Init/Start/Transfer/Stats/Source/Sink`）与 `XH::SPIS::v1::Latency`（`MinUs/AvgUs/MaxUs/Samples`）。

## 配置参考

`XH_SPIS_Config`：

| 字段 | 说明 |
| --- | --- |
| `role` | `MASTER` / `SERVANT`；SERVANT 必须提供 `transfer` |
| `session` | 承载会话的 CANStream 句柄（仅登记诊断用） |
| `transfer` | SERVANT 的 SPI 执行回调：**自管片选、按 len 逐字节全双工** |
| `transfer_ctx` | 回调上下文 |
| `timeout_ms` | 应答等待上限；超时计 `timeouts` 并返回 `XH_STATUS_TIMEOUT` |

## 统计

`XH_SPIS_v1_GetStats`：`requests` / `responses` / `timeouts` / `errors` / `late_acks`（应答到达但已无匹配请求——区分"没回来"与"回来晚"）/ `latency_{min,sum,max}_us` + `latency_count`（avg = sum/count）/ SERVANT 侧 `servant_reqs` / `servant_xfers` / `servant_dropped`。

## 行为与约束

- **会话必须是定长记录模式**：`record = XH_CANS_RECORD_FIXED`、`record_len = XH_SPIS_RECORD_BYTES`，否则事务边界丢失。
- `Transfer` 单事务最多 `XH_SPIS_DATA_BYTES`（4）字节；更长事务需拆分。
- MASTER 一次只允许一个在途事务：`s_pend` 单槽，重入返回 `XH_STATUS_BUSY`。
- 一个 SPIS 实例绑一条片选（SERVANT 的 `transfer` 回调自己管 CS）；要同时访问另一颗 die，需第二组会话/实例，或扩展记录格式加 CS 选择字段。
- `Transfer` 阻塞等待应答，只能在任务上下文调用；记录泵由 CANStream 会话线程（或 `XH_CANS_v1_Poll`）驱动。

## 性能与资源开销

链接期占用取自真实固件 Release 映像的逐库统计（`-Os`）：FLASH 1104 B / SRAM 189 B。

## 许可证

本项目采用 **OH IT'S HiBer'S SHIT 私有许可证（OIHS）版本 1.2**。OIHS 是私有、源码可用的许可证，不是开源许可证，不向公众授予使用许可。

除 OIHS 1.2 明确允许的情形外，任何使用均须取得单独的书面 OIHS-UAL；商业使用须取得明确允许商业使用的 UAL。官方发布的二进制发行文件可无需 UAL 用于非商业用途。贡献受 OIHS-CLA 管辖（参见 https://github.com/HiBer2007/OIHS）。

- 英文正式文本：[LICENSE](LICENSE)
- 中文译本：[LICENSE.CN](LICENSE.CN)

SPDX-License-Identifier: LicenseRef-OIHS-1.2
