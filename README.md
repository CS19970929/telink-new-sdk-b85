# D008 Classic BMS V1.0

目标为 TLSR8251F512ET32 与 DVC1124-2。固件以 A002 的上位机协议、校准、保护和业务组织为基准，沿用 D008 的 BLE OTA、有线硬件和一线通时序。

## 编译与测试

```powershell
python -B d008/build.py
python -B d008/tests/run.py
python -B d008/tests/run.py --a002 <A002参考工作树>
```

配置窗口由 VS Code 的 `D008 固件配置` 任务打开。默认装配为 16S LFP、20.0 Ah、锂神扩展。修改 `d008/build_config.json` 中的 `cells` 即可更改编译默认串数。目标允许 LFP 4～24S、NMC 4～23S，按实际线束及电芯装配选择。

`d008/build.py` 默认生成 ELF/MAP 到用户临时区。可以用 `--profile 20s-nmc` 等参数临时覆盖链接目标。正式 BIN 以提交中的配置为准。用 `--image-dir` 指定交付目录，脚本校验 SDK 镜像格式和固件边界。

[模块对应、协议、Flash 和实板验收](docs/D008_CLASSIC.md)
