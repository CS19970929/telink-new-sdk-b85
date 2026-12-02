# D008 device-lite refactor

Baseline `cc6dd1ad00180bde63e99c1b76b5b1ef92038e6c`. CONFIG/SOC/LOG binary layout, NOR addresses, BLE OTA image guards, protection parameters and 200 ms schedule unchanged.

- Initialization and CONFIG commit no longer restart AFE configuration merely because flash was committed. Initial safe-off and SCD guard remain; changed RAM parameters after a rescan require reconfiguration.
- An invalid runtime sample closes MOS and balance immediately. A second error within one second, unsafe state or failed off verification enters five-second silence. Partial samples remain readable for diagnosis, not a separate software protection pipeline. Hardware alarm latches survive.
- CC2 qualification lives in AFE, with 600 ms age bound for reverse-current and recovery paths. Repeat valid CC2 is accepted for ordinary protection and SOC. Manual permission-on retains its short sample age guard. AFE owns output feedback and W0C. IWT is cleared only after verified off and configuration.
- SOC persists at checkpoints, manual SOC/cycle changes and explicit deployment updates. No automatic initial snapshot or periodic SOC persistence. Deployment OCV mode retains five seconds of qualified rest only while an explicit update is pending.
- Old reset command 0x2E10 values RESET_SOC (OCV recalculation), RESET_LOG and RESET_FACTORY are rejected (exception 03). Independent group defaults, manual SOC percentage and cycle count remain. Odd legacy factory receipt is normalized on next CONFIG commit without replaying destructive cross-domain reset. Binary receipt fields and low-level log compatibility remain.
- Idle preparation stays necessary because NOR erases are deferred during BLE connections. Storage owns five-second cadence. No business write while OTA active.
- Shutdown retries SOC before marking it saved. After exhausting SOC retries, independent log saving is attempted within existing deadline.
- Startup CAMZ policy, deadband, AFE thresholds and pin mapping, OTA slot checks are not changed.
- Before production: verify real power-up/wake, MOS and WDT waveforms, repeated CRC/NAK, ADC freeze, interrupted writes, 16S/23S deployment, OTA recovery and 100-event shutdown.
