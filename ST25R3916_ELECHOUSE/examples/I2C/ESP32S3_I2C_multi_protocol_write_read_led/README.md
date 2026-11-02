# ESP32-S3 I2C multi-protocol write/read LED test

This example drives an ELECHOUSE ST25R3916B Mini reader over I2C with its differential RF output. It continuously detects one card, writes a generated test payload, detects the same card again, reads the payload back, and compares it byte for byte.

> **Warning:** this is a destructive test. It overwrites card memory. Use only expendable test cards whose existing data may be replaced.

## Supported cards

| Card/protocol | Operation | Test location |
| --- | --- | --- |
| MIFARE Classic S50 | Default Key A authentication, write, read, compare | Block 4 |
| MIFARE Classic S70 | Default Key A authentication, write, read, compare | Block 4 |
| NTAG213 and compatible NFC Forum Type 2 tags | Write, read, compare | Page 8 |
| ISO15693 / NFC-V | Read System Information, write, read, compare | Block 8, or a safe fallback before the reserved tail |
| ISO14443B / NFC-B Type 4 | Detect ISO-DEP and a writable standard NDEF file, write, read, compare | NDEF message |

ISO14443B cards without ISO-DEP, cards without a standard writable NDEF application, read-only cards, locked cards, cards with changed Classic keys, and unsupported proprietary memory layouts are reported as failures without pretending that a write succeeded.

## Hardware connection

Tested with an ESP32-S3 SuperMini and an ST25R3916B Mini configured for I2C and differential antenna output.

| ESP32-S3 SuperMini | ST25R3916B Mini |
| --- | --- |
| 3V3 | 3.3 V |
| GND | GND |
| GPIO8 | SDA |
| GPIO9 | SCL |
| GPIO4 | IRQ |

The reader uses I2C address `0x50`. Startup probing runs at `100 kHz`; normal communication runs at `400 kHz`. The tested board's ordinary red LED and WS2812 RGB LED both use `GPIO48`, so the sketch generates a combined GPIO/RMT frame instead of driving them independently with the standard helpers.

## LED behavior

- Red LED on: a supported card identifier (UID or PUPI) was read.
- Blue RGB LED on: write, second detection, readback, and byte comparison all passed.
- Both LEDs off: no supported card was found or the current cycle failed.

The LEDs are cleared at the beginning of every cycle. A card that remains on the antenna is tested again after the configured `500 ms` inter-cycle interval.

## Serial output

Open the serial monitor at `115200 baud`. Important fields are:

- `TYPE`: detected card family.
- `UID` / `PUPI`: card identifier.
- `BLOCK` / `PAGE`: memory location used by the test.
- `DATA` / `NDEF-DATA`: generated payload.
- `AUTH-W`, `AUTH-R`, `WRITE`, `READ`: individual operation results.
- `SYSINFO`: ISO15693 System Information result.
- `NDEF-CTX`, `NDEF-DETECT`, `NDEF-STATE`: ISO14443B Type 4 NDEF checks.
- `VERIFY=MATCH PASS`: readback exactly matches the written payload.
- `TOTAL pass=... fail=... elapsed=...ms`: accumulated counters and complete cycle time.

Representative hardware-tested output:

```text
CYCLE 11 TYPE=S70 UID=3B 58 C0 38 BLOCK=4 DATA=0B A5 B5 50 3B 58 C0 38 53 37 30 20 54 45 53 54 AUTH-W=ERR_NONE(0) WRITE=ERR_NONE(0) AUTH-R=ERR_NONE(0) READ=ERR_NONE(0) VERIFY=MATCH PASS
TOTAL pass=11 fail=0 elapsed=368ms

SYSINFO=ERR_NONE(0) CYCLE 86 TYPE=ISO15693 UID=FA F3 E3 06 09 01 04 E0 BLOCK=8 SIZE=4 DATA=56 A5 B5 50 WRITE=ERR_NONE(0) READ=ERR_NONE(0) VERIFY=MATCH PASS
TOTAL pass=86 fail=0 elapsed=343ms

CYCLE 17 TYPE=ISO14443B PUPI=17 0E 0D 64 IFACE=1 NDEF-CTX=ERR_NONE(0) NDEF-DETECT=ERR_NONE(0) NDEF-STATE=READWRITE LEN=17 FREE=126 NDEF-DATA=... WRITE=ERR_NONE(0) READ=ERR_NONE(0) VERIFY=MATCH PASS
TOTAL pass=17 fail=0 elapsed=314ms
```

The exact payload and timing change each cycle. `ERR_NONE(0)` means that stage succeeded; other result names and numeric codes show where a failure occurred.

## Tested configuration

- ESP32-S3 SuperMini
- Arduino-ESP32 `esp32:esp32:esp32s3`
- USB CDC on boot
- ST25R3916B Mini over I2C, differential RF output
- Hardware-validated cards: MIFARE Classic S50, MIFARE Classic S70, ISO15693, and writable ISO14443B Type 4 NDEF
- NTAG213/Type 2 support is compiled through the same RFAL path; verify the exact tag's lock/configuration before using it
