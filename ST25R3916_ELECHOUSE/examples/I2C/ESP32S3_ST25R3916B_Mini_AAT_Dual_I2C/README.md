# ST25R3916B Mini AAT dual-antenna basic test

This test checks both antenna paths on the Mini AAT dual-antenna module (V1) using an ESP32-S3 Mini over I²C. It verifies that each antenna can write test data to a tag and read back the same bytes.

> **Use expendable writable tags only.** The sketch starts automatic testing after boot, overwrites tag data and leaves the test pattern on the tag. Keep all other cards outside the reading area. Remove the tag or send `s` when you finish a test.

## 1. Connect the hardware

Separate the two antenna frames before use. With power off, connect the small antenna (283 × 187 mm) to socket A and the large antenna (311 × 215 mm) to socket B using the supplied 40 cm leads. Leave the reader in its default I²C mode. Keep both antennas connected and clear of tags for startup tuning.

| Reader host pin | Signal | ESP32-S3 Mini reference connection |
| --- | --- | --- |
| 1 | IRQ | GPIO4 |
| 3 | SCL | GPIO9 |
| 5 | SDA | GPIO8 |
| 6 | Module supply | 5 V |
| 7 | Ground | GND |

Leave pins 2 and 4 open for I²C. Pin numbers refer to the reader host connector. The reference bus uses address `0x50` at 100 kHz. The 5 V connection is for module power. Use the ESP32-S3’s GPIO logic levels for the signals.

## 2. Build and flash

Download or clone this repository. Run the commands from its root, which contains `ST25R3916_ELECHOUSE` and `NFC-RFAL`. Install Arduino CLI and Arduino-ESP32 core `3.3.8`. Use a folder without spaces for the checkout if your shell or Arduino CLI toolchain has trouble with paths.

```powershell
arduino-cli core install esp32:esp32@3.3.8
arduino-cli board list
$board = 'esp32:esp32:esp32s3:USBMode=hwcdc,CDCOnBoot=cdc,FlashSize=4M,PSRAM=disabled'
$sketch = 'ST25R3916_ELECHOUSE/examples/I2C/ESP32S3_ST25R3916B_Mini_AAT_Dual_I2C'
$build = 'build/mini-aat-dual'
arduino-cli compile --fqbn $board --libraries . --build-property 'compiler.cpp.extra_flags=-DRFAL_DUAL_AAT=1' --build-path $build $sketch
arduino-cli upload --fqbn $board --port COM12 --input-dir $build $sketch
```

Replace `COM12` with your ESP32-S3’s native USB port. The build flag keeps the selected AAT values during protocol changes. After flashing, open a serial monitor at **115200 baud**. If there is no serial output, press the host’s reset button and check whether it reappeared on a different port.

## 3. Verify startup and both antennas

1. With no tags near either antenna, reset the host. Look for `IC_IDENTITY`, `PATH ant=A`, `PATH ant=B` and `AAT_BOOT status=PASS`. On the reference host, the blue LED comes on after a successful AAT startup check.
2. Send `1` and place one writable NDEF-formatted Type 2 test tag (for example, an NTAG215) close to the center of antenna A, parallel to the loop. Wait for `AUTO_RESULT ant=A … status=PASS`. Remove the tag.
3. Send `2` and repeat on antenna B. Look for `AUTO_RESULT ant=B … status=PASS`. Send `a` to check normal alternating operation with both paths enabled.
4. Send `s` to switch off the RF field. Send `i` to display setup and results. If wiring or tuning failed, check the power, I²C mode and both antenna connections before resetting.

`PASS` means that the sketch wrote a new test payload and compared the readback byte for byte. A UID or a discovery message indicates detection. `UNSUPPORTED` means the automatic test did not have a supported write operation for that tag. ISO/IEC 15693 uses writable block 8 in this example. Type 4B needs an existing writable NDEF mapping, and the reference setting for its large antenna is on port B. Use a single test tag at a time.

## 4. Optional read/write distance check

Keep the other antenna installed, select the test path, and hold the test tag parallel to the loop with its center above the loop center. Move it away in small increments. Record the farthest distance from the antenna plane for which a fresh write and matching readback succeed. Log the antenna, tag model and size, distance, 40 cm lead, and whether you used startup AAT or a manually selected drive/tuning setting. The published bench samples used 85 × 56 mm PVC cards for MIFARE Classic S70, ICODE SLIX2, ICODE SLI and ISO/IEC 14443 B. The NTAG215, ISO/IEC 15693 and M1 round samples were 25 mm in diameter. The range depends on the tag, the mounting environment and tuning.
