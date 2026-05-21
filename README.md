# Blinky Dual-Core IPC Demo

This demonstrates a dual-core nRF5340 setup on nRF7002DK(nrf5340 soc):

- App core blinks LED0.
- Network core controls LED1.
- LED state is synchronized from app core to network core over Zephyr IPC service (ICMsg backend).

The project uses sysbuild with a child image (`net_blinky`) and dedicated shared SRAM buffers for `ipc1` communication.
