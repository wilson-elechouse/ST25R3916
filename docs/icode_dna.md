# ICODE DNA on ESP32

`icode_dna.h` adds NXP ICODE DNA (SL2S6002) support to `ST25R3916_ELECHOUSE`. Install the existing `ST25R3916_ELECHOUSE` and `NFC-RFAL` directories together. The tag API uses an existing `RfalNfcClass` instance for either I²C or SPI.

## Examples

- [I²C identification and round-trip tests](../ST25R3916_ELECHOUSE/examples/I2C/ESP32_I2C_icode_dna). The ESP32-S3 SuperMini uses SDA 8, SCL 9, IRQ 4, and 100 kHz on the module's I²C interface at address `0x50`.
- [SPI identification](../ST25R3916_ELECHOUSE/examples/SPI/ESP32_SPI_icode_dna). Pin definitions follow the existing ESP32, ESP32-S3 and ESP32-C3 examples.

Open the serial monitor at 115200 baud with a newline terminator. Place one ICODE DNA card on the antenna for a round trip and use its displayed 16-character UID.

| I²C command | Result |
| --- | --- |
| `i` | Read UID, system information, blocks 0 and 62, counter, originality signature and NDEF status |
| `m` | Compare a read of all 63 user blocks with individual reads and print the full user-area snapshot |
| `w <UID> <block>` | Write a temporary pattern to one user block, verify it and restore the original bytes |
| `n <UID>` | Test the NDEF capacity boundary on a formatted tag and restore the original user area |
| `f <UID>` | Allow a temporary Type 5 format on an unformatted test tag, run the same NDEF test and restore the user area |

The write commands require a dedicated writable test card and the exact displayed UID. Keep the card on the antenna until `RESULT` reports `restored=1` and `counter_unchanged=1`. The sketch prints the user-area backup before every write test. Block 63 holds the 16-bit counter and is excluded from both user writes and Type 5 NDEF capacity. [NXP SL2S6002 data sheet](https://www.nxp.com/docs/en/data-sheet/SL2S6002_SDS.pdf#page=5)

## API

Start an NFC-V field with RFAL and inventory the tag. Pass `tag.InvRes.UID` in RFAL byte order. Keep the field active throughout the tag operations and end the field before switching pollers.

| Method | Purpose |
| --- | --- |
| `formatUid(uid, out)` | Format the UID in display order |
| `readSystemInfo(uid, info)` | Decode system-information fields and availability flags |
| `identify(uid, info)` | Match the NXP UID type bits and 64 × 4-byte memory layout |
| `readUserBlocks(uid, first, count, data, capacity)` | Read consecutive blocks in the range 0–62 |
| `writeUserBlock(uid, block, data)` | Write four bytes to one addressed user block |
| `readCounter(uid, counter)` | Read the counter and protection byte from block 63 |
| `readOriginalitySignature(uid, signature)` | Read the 32-byte signature |
| `detectNdef(uid, info, maxMessageLength)` | Detect Type 5 mapping and report writable capacity with room for the terminator |
| `readNdef()`, `writeNdef()` | Access raw messages on a formatted card through NFC-RFAL |

Check each RFAL return code. Call `identify()` before using the DNA-specific read APIs. After an ambiguous write result such as a timeout, read back the addressed data before retrying. Access to protected memory follows the card's configured privileges.

The optional [Python verifier](../tools/verify_icode_originality.py) uses the `ecdsa` package. Pass the displayed UID and signature hex strings as arguments. [NXP public key reference](https://github.com/RfidResearchGroup/proxmark3/blob/master/client/src/crypto/originality.c)

## Hardware validation

On 2026-12-11, the ESP32-S3 SuperMini with ST25R3916B V2 on COM10 passed the following checks at 100 kHz I²C using Arduino-ESP32 3.3.8.

| Check | Result |
| --- | --- |
| Identification | 64 blocks × 4 bytes, IC reference `0x01`, and both the first and last user blocks readable |
| Consecutive reads | All 252 user bytes matched individual reads. The API rejected out-of-range requests and insufficient buffers. |
| Originality | The 32-byte signature verified with the NXP key. Verification failed with a different UID. |
| Single-block write | Block 62 wrote, read back and restored successfully |
| Type 5 NDEF | A temporary format supported an exact-capacity 245-byte message. A 246-byte write returned `ERR_NOMEM`. |
| Restoration | After each write test, all 252 user bytes matched the original snapshot and block 63's counter remained 0 |

A single full-user-area read returned a CRC error on this setup. The library splits consecutive requests into groups of up to eight blocks and validates each response.

## Build validation

Builds used Arduino CLI 1.2.2 and Arduino-ESP32 3.3.8.

| Checkout | Board and bus | Sketches | Result |
| --- | --- | --- | --- |
| Baseline `266b30f` | ESP32-S3 I²C | ISO15693 scan, SLIX2 block read/write, generic NDEF round trip | Three builds passed |
| Baseline `266b30f` | ESP32-C3 SPI | ISO15693 scan, SLIX2 block read/write, generic NDEF round trip | Three builds passed |
| With ICODE DNA | ESP32-S3 I²C | ICODE DNA identification and round trip | Build and COM10 hardware tests passed |
| With ICODE DNA | ESP32-C3 SPI | ICODE DNA identification | Build passed |
| With ICODE DNA | Classic ESP32 SPI | Existing A/B/V scanner | Build passed |
