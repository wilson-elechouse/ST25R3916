# ESP32-S3 I2C 多协议读写与 LED 测试

本示例通过 I2C 驱动差分天线输出的 ELECHOUSE ST25R3916B Mini。程序循环寻卡，写入测试数据，再次确认同一张卡，读回并逐字节比较。

> **注意：这是会改写卡片内容的测试。请只使用允许覆盖原数据的测试卡。**

## 支持范围

| 卡片/协议 | 测试动作 | 测试位置 |
| --- | --- | --- |
| MIFARE Classic S50 | 默认 Key A 认证、写入、读回、比较 | 块 4 |
| MIFARE Classic S70 | 默认 Key A 认证、写入、读回、比较 | 块 4 |
| NTAG213 及兼容 NFC Forum Type 2 标签 | 写入、读回、比较 | 页 8 |
| ISO15693 / NFC-V | 读取系统信息、写入、读回、比较 | 块 8；必要时选择保留尾部之前的安全块 |
| ISO14443B / NFC-B Type 4 | 检查 ISO-DEP 和可写标准 NDEF，写入、读回、比较 | NDEF 消息 |

不支持以下情况：没有 ISO-DEP 或标准可写 NDEF 的 ISO14443B 卡、只读/锁定卡、修改过默认密钥的 MIFARE Classic 卡，以及私有存储结构。程序会输出具体失败步骤，不会把失败误报成成功。

## 硬件连接

| ESP32-S3 SuperMini | ST25R3916B Mini |
| --- | --- |
| 3V3 | 3.3 V |
| GND | GND |
| GPIO8 | SDA |
| GPIO9 | SCL |
| GPIO4 | IRQ |

读卡器 I2C 地址为 `0x50`。上电探测使用 `100 kHz`，正常通信切换到 `400 kHz`。实测 ESP32-S3 SuperMini 的普通红灯和 WS2812 RGB 灯共用 `GPIO48`，程序使用组合 GPIO/RMT 波形驱动，避免两个灯互相干扰。

## LED 状态

- 红灯亮：已经读取到受支持卡片的 UID 或 PUPI。
- RGB 蓝灯亮：写入、再次寻卡、读回、逐字节比较全部成功。
- 两灯熄灭：没有检测到支持的卡，或本轮测试失败。

每轮开始都会先熄灯；卡片持续放在天线上时，间隔约 `500 ms` 后继续下一轮。

## 辅助串口输出

串口波特率为 `115200`。输出包含：

- `TYPE`：卡片类型。
- `UID` / `PUPI`：卡号。
- `BLOCK` / `PAGE`：测试块或页。
- `DATA` / `NDEF-DATA`：本轮写入的数据。
- `AUTH-W`、`AUTH-R`、`WRITE`、`READ`：每一步操作结果。
- `SYSINFO`：ISO15693 系统信息读取结果。
- `NDEF-CTX`、`NDEF-DETECT`、`NDEF-STATE`：ISO14443B Type 4 NDEF 检查结果。
- `VERIFY=MATCH PASS`：读回数据与写入数据完全一致。
- `TOTAL pass=... fail=... elapsed=...ms`：累计成功/失败次数和本轮总耗时。

实测输出示例：

```text
CYCLE 11 TYPE=S70 UID=3B 58 C0 38 BLOCK=4 DATA=... AUTH-W=ERR_NONE(0) WRITE=ERR_NONE(0) AUTH-R=ERR_NONE(0) READ=ERR_NONE(0) VERIFY=MATCH PASS
TOTAL pass=11 fail=0 elapsed=368ms

SYSINFO=ERR_NONE(0) CYCLE 86 TYPE=ISO15693 UID=FA F3 E3 06 09 01 04 E0 BLOCK=8 SIZE=4 DATA=... WRITE=ERR_NONE(0) READ=ERR_NONE(0) VERIFY=MATCH PASS
TOTAL pass=86 fail=0 elapsed=343ms

CYCLE 17 TYPE=ISO14443B PUPI=17 0E 0D 64 IFACE=1 NDEF-CTX=ERR_NONE(0) NDEF-DETECT=ERR_NONE(0) NDEF-STATE=READWRITE LEN=17 FREE=126 NDEF-DATA=... WRITE=ERR_NONE(0) READ=ERR_NONE(0) VERIFY=MATCH PASS
TOTAL pass=17 fail=0 elapsed=314ms
```

其中 `ERR_NONE(0)` 表示该步骤成功。测试数据和耗时每轮可能不同。

## 实测情况

已在 ESP32-S3 SuperMini、ST25R3916B Mini I2C 差分天线板上验证 MIFARE S50、S70、ISO15693 和可写 ISO14443B Type 4 NDEF 卡。NTAG213/Type 2 路径已编译通过；使用前请确认具体标签的锁定位和配置。
