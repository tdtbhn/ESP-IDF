"""
Client BLE chạy trên laptop để nói chuyện với ESP32-S3 (Nordic UART Service).

Cài đặt:   pip install bleak
Chạy:      python tools/ble_client.py            (mặc định tìm "ESP32-S3-BLE")
           python tools/ble_client.py MyName
Gõ một dòng rồi Enter để gửi xuống ESP32; gõ "exit" để thoát.
"""
import asyncio
import sys

from bleak import BleakClient, BleakScanner

NUS_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  # laptop -> ESP32
NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  # ESP32 -> laptop


async def main(name: str) -> None:
    print(f"Đang quét tìm '{name}'...")
    device = await BleakScanner.find_device_by_name(name, timeout=10.0)
    if device is None:
        print("Không tìm thấy thiết bị.")
        return

    def on_notify(_, data: bytearray) -> None:
        print(f"\n[ESP32] {data.decode(errors='replace').rstrip()}\n> ", end="", flush=True)

    async with BleakClient(device) as client:
        print(f"Đã kết nối {device.address}")
        await client.start_notify(NUS_TX, on_notify)

        loop = asyncio.get_running_loop()
        while client.is_connected:
            line = await loop.run_in_executor(None, input, "> ")
            if line.strip().lower() == "exit":
                break
            await client.write_gatt_char(NUS_RX, line.encode(), response=False)

        await client.stop_notify(NUS_TX)
    print("Đã ngắt kết nối.")


if __name__ == "__main__":
    asyncio.run(main(sys.argv[1] if len(sys.argv) > 1 else "ESP32-S3-BLE"))
