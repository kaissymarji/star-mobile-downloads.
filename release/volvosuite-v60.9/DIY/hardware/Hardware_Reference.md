# ESP32-S3 standalone CEM bench hardware

This design moves the search controller onto the bench CAN pair. It does not use the Autel V200. The ESP32-S3's TWAI peripheral provides the classical CAN controller, and an external 3.3 V CAN transceiver supplies the differential bus interface. The ESP32-S3 has Bluetooth Low Energy (BLE), not Bluetooth Classic/SPP; the existing V200 Android transport cannot connect to it without a new BLE monitor mode.

## Prototype parts

| Part | Purpose |
| --- | --- |
| ESP32-S3-DevKitC-1 with native USB port and onboard addressable RGB LED | TWAI, USB serial status, BLE status, built-in indicator and button control. Check v1.1 versus v1.0 before selecting firmware. |
| 3.3 V SN65HVD230 CAN breakout | Classical high-speed CAN physical layer, rated to 1 Mbit/s. A protected TCAN3414 design is preferable on a permanent board. Do not substitute a 5 V-only transceiver without level shifting. |
| MB85RC256V I2C FRAM breakout, 32 KiB | Power-loss-resistant checkpoint journal. Its specified endurance is at least 10^12 read/write cycles per byte. |
| DevKitC-1 onboard BOOT button | Physical control and short PIN/E2 BLE unlock window; no extra button wire. |
| Regulated 5 V supply from the current-limited bench supply | Powers the DevKit while unattended. Do not put bench 12 V on the DevKit 5 V or 3V3 pins. |
| SPST switch S1 in the regulator's 5 V output, or an engineered power mux | Disconnects bench 5 V before USB monitoring; keep S1 closed for unattended/BLE operation. |
| CAN termination jumper/resistor as required | 120 ohms at each physical end of the bus; avoid a third termination. |

## ESP32-S3-DevKitC-1 prototype wiring

| DevKit pin | Connect to |
| --- | --- |
| GPIO4 | CAN transceiver TXD/D input |
| GPIO5 | CAN transceiver RXD/R output |
| 3V3 | CAN transceiver VCC and FRAM VCC |
| GND | Transceiver GND, FRAM GND, bench CEM ground |
| GPIO8 | FRAM SDA (pull up to 3.3 V if breakout lacks pullups) |
| GPIO9 | FRAM SCL (pull up to 3.3 V if breakout lacks pullups) |
| Onboard RGB LED | Already wired on the DevKitC-1: GPIO38 on v1.1 or GPIO48 on v1.0. No external LED or resistor. |
| GPIO0 | Already wired to onboard BOOT button; press after firmware starts. Do not hold during reset. |
| Native USB port | USB CDC/serial host for status and control |

On a bare MB85RC256V, tie A0/A1/A2 to GND for I2C address **0x50** and WP to GND to enable writes. Place a 0.1 µF ceramic decoupling capacitor close to its VCC/GND pins. A breakout may already provide address straps, pullups, and decoupling; verify its schematic rather than adding duplicate strong pullups.

For an SN65HVD230, connect its **Rs** pin to GND for normal high-speed mode. Connect transceiver CANH and CANL to the existing verified CEM bench CAN-H and CAN-L. Keep the ESP and CEM grounds common for this non-isolated prototype. The CEM remains on its own fused/current-limited 12 V bench power. **Do not connect 12 V to CANH, CANL, ESP GPIO, 3V3, or 5V.** Use the verified bench harness; this document does not guess CEM connector pin numbers.

The ESP32-S3 native USB uses GPIO19/GPIO20 internally, so keep those pins free. GPIO4/5/8/9 are brought out on the DevKitC-1. UART0 FTDI uses GPIO43 TX/GPIO44 RX at 115200. The onboard RGB LED is addressable, so the firmware uses RMT. This build targets DevKitC-1 v1.0/GPIO48. The onboard BOOT button pulls GPIO0 low while the application runs, but holding it low through reset selects ROM download mode. FTDI DTR can also pull GPIO0 low, so it is not strong physical authentication when a serial host is connected. No external LED or button is required.

The firmware currently stores confirmed decimal PINs as plaintext NVS blobs protected by CRC, not by flash encryption. Treat physical access to the board as access to saved PINs. BLE controls require bonded encryption and a brief button unlock, but headless Just Works pairing has no man-in-the-middle identity check.

### Power and termination

Power the DevKit from **one managed 5 V source**. The DevKitC-1 documentation lists USB and the 5V/GND header as alternative power methods. The schematic's S1 opens the bench regulator's 5 V output before USB is connected; close it for unattended/BLE operation. If you need seamless changeover, use a verified power-mux/isolated-VBUS arrangement instead. Do not simply tie two 5 V supplies together. For the first bench test, use USB power alone, or open S1 before plugging USB while retaining the separate CEM 12 V supply. BLE status needs no USB cable.

High-speed CAN normally has a 120 ohm terminator at each end. With all equipment powered off, roughly 60 ohms across H and L indicates two parallel 120 ohm terminators. A different measurement requires checking the verified bench harness and whether the CEM or breakout already contains a terminator. Do not add a third 120 ohm resistor by default. The transceiver and MCU must be set for 500 kbit/s, matching the earlier bench traffic.

### Durable checkpoint and indicator behavior

Store CRC-protected journal slots in FRAM with a monotonically increasing sequence. Persist the VIN and next index after each exact negative response. Persist an **in-flight candidate before sending its key**. An explicit, persistent **Arm** setting authorizes unattended start/resume; disarming stops and blocks further automatic resume. After an ambiguous reply or power loss during a key write, do not silently advance. While armed, the monitor retries a fresh live VIN read and automatically replays the same candidate once if the VIN matches; the replay-used marker is durable before key TX. A second ambiguity stops in error for review. Legacy uncertain records need explicit replay. A positive result should be confirmed in a fresh session/seed, then stored. The onboard RGB LED gives a brief white boot pulse, blinks blue while searching, remains solid green when a working equivalent is confirmed, and turns OFF for stopped/exhausted/error states. Read the USB/BLE status to distinguish those OFF states.

## Primary references

- [Espressif ESP32-S3 TWAI guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/peripherals/twai.html): external transceiver is required; TWAI TX/RX can be routed to GPIO.
- [Espressif ESP32-S3 Bluetooth capability](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/bt-architecture/overview.html): ESP32-S3 supports BLE and lacks Bluetooth Classic.
- [Espressif DevKitC-1 hardware guide](https://docs.espressif.com/projects/esp-idf/en/v5.0/esp32s3/hw-reference/esp32s3/user-guide-devkitc-1.html): pin breakout and mutually exclusive power options.
- [Espressif DevKitC-1 RGB LED pin FAQ](https://docs.espressif.com/projects/esp-faq/en/latest/hardware-related/development-board.html): v1.1 GPIO38, v1.0 GPIO48.
- [Espressif ESP32-S3 boot mode selection](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/advanced-topics/boot-mode-selection.html): BOOT pulls GPIO0 low; GPIO0 low through reset selects the downloader.
- [Espressif USB Serial/JTAG guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/usb-serial-jtag-console.html): native USB CDC serial and GPIO19/GPIO20.
- [TI SN65HVD230 product data](https://www.ti.com/product/SN65HVD230): 3.3 V CAN transceiver, up to 1 Mbit/s, Rs mode selection.
- [TI TCAN3414 product data](https://www.ti.com/product/TCAN3414): 3.3 V protected transceiver supporting classical CAN and ±58 V bus faults.
- [RAMXEED MB85RC256V product data](https://www.ramxeed.com/products/feram/i3.html): 32 KiB I2C FRAM, 10^12 cycles per byte.
- [TI CAN termination reference](https://www.ti.com/tool/TIDA-01238): terminators at the two farthest bus nodes.
