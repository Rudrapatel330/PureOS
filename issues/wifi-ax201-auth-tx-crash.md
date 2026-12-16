# Help Wanted: Intel Wi-Fi [8086:7A70] (AX201) LMAC2 firmware crash (0x20000070) on AUTH_TX in custom x86_64 OS

**Repo:** https://github.com/Rudrapatel330/PureOS
**Driver file:** [`src/drivers/wifi.c`](../src/drivers/wifi.c)

## Hardware
- **Device:** Intel Wi-Fi `[8086:7A70]` (`HR (AX201)`) on x86_64 (bare-metal laptop)

## What Already Works
- PCIe / Gen2+ transport init & firmware load (`ALIVE INT=0x82000003`, `NVM=OK`)
- RX path & scanning (`UMAC` scan finds nearby WPA2 APs with RSSI/channel)

## Where It Fails
As soon as we send the 802.11 Authentication frame (`AUTH_TX` on `q=1`), the firmware triggers a fatal error and TX times out (`TXQ_ERR (-13)`):
bro what should i ans 

```text
FW ERR: ue=0x20000070 pc=0xc008194a d1=0x2 le=0x101f lpc=0x2f0 ld1=0x4cd37a ld2=0xdeadbeef
LMAC2: i1=0x4cd37a d2=0xdeadbeef d3=0xdeadbeef init=0x7f7
```

## Suspected Root Cause
A missing pre-TX setup command, SCD/TXQ ring/TFD configuration detail, MAC/PHY/Time-Event/Binding context parameter, or DMA/cache detail before transmitting on `q=1` that Linux `iwlwifi` performs before `AUTH`.

## How to Inspect
All driver code is in [`src/drivers/wifi.c`](../src/drivers/wifi.c). Any pointers from anyone who has implemented `iwlwifi` (Gen2/Gen3 / `iwlmvm`) or spotted what is missing in the TXQ / MAC / PHY / Binding sequence would be hugely appreciated!
