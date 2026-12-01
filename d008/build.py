"""链接 TLSR8251 ELF/MAP，可按需导出 BIN。链接产物位于用户临时目录。"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

APP = Path(__file__).resolve().parent
PACKAGE = APP.parent / "tc_ble_single_sdk-V3.4.2.8_Patch_0001"
SDK = PACKAGE / "tc_ble_single_sdk"
PATCH = PACKAGE / "tc_ble_single_sdk_v3.4.2.8_Patch" / "patch_0001_20250929"

def resolve_android_sender():
    sys.path.insert(0, str(APP.parent))
    from bms_tools.android_ota import default_sender

    return default_sender()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("16s-lfp","20s-nmc","23s-lfp","24s-lfp","custom"), default="16s-lfp")
    parser.add_argument("--cells", type=int)
    parser.add_argument("--chemistry", choices=("lfp","nmc"))
    parser.add_argument("--capacity-dah", type=int, default=200, help="首次建档的默认容量（0.1 Ah）")
    parser.add_argument("--defaults-id", type=int, default=0, help="非零时请求按镜像刷新默认参数")
    parser.add_argument("--sif", choices=("lishen","lishen-extended","a133"), default="lishen")
    images = parser.add_mutually_exclusive_group()
    images.add_argument("--image", type=Path, help="按指定路径导出 BIN，已有文件时拒绝覆盖")
    images.add_argument("--image-dir", type=Path, help="在指定目录更新所选装配和协议的 BIN")
    parser.add_argument("--android-ota", action="store_true", help="导出后经既有 Android Sender 请求 OTA")
    args = parser.parse_args()
    if args.android_ota and not args.image_dir:
        parser.error("--android-ota 需同时指定 --image-dir")
    if args.image and args.image.exists():
        parser.error("目标镜像已存在，请使用新的文件名")
    if args.profile == "custom":
        if not args.cells or not args.chemistry:
            parser.error("定制装配需同时指定串数与化学体系")
        cells, chemistry = args.cells, args.chemistry
    else:
        if args.cells is not None or args.chemistry is not None:
            parser.error("只有 custom 装配可以覆盖串数和化学体系")
        count, chemistry = args.profile.split("s-")
        cells = int(count)
    if not 4 <= cells <= (23 if chemistry == "nmc" else 24):
        parser.error("装配超出芯片电压或串数范围")
    if not 1 <= args.capacity_dah <= 10000:
        parser.error("额定容量超限（0.1～1000.0 Ah）")
    if not 0 <= args.defaults_id <= 0xffffffff:
        parser.error("默认参数刷新编号须在 0～4294967295 内")
    out = Path(tempfile.mkdtemp(prefix="d008-clean-"))
    tool_dir = Path(os.environ.get("TC32_BIN", "C:/TelinkIoTStudio/opt/tc32/bin"))
    compiler = shutil.which("tc32-elf-gcc", path=str(tool_dir)) or shutil.which("tc32-elf-gcc")
    if not compiler:
        parser.error("请设置 TC32_BIN")
    tools = Path(compiler).parent
    env = dict(os.environ)
    env["PATH"] = str(tools) + os.pathsep + os.environ["PATH"]
    def run(command):
        return subprocess.run(command, cwd=out, env=env, check=True)
    def tool(name):
        return str(tools / ("tc32-elf-" + name + (".exe" if os.name == "nt" else "")))

    sources = [APP / "sdk/cstartup_825x.S", APP / "run.c", APP / "meter.c", APP / "sdk/wide.c",
               PATCH / "drivers/B85/clock.c"]
    for name in ("common/div_mod.S", "common/string.c", "common/utility.c",
                 "drivers/B85/analog.c", "drivers/B85/gpio.c", "drivers/B85/flash.c",
                 "drivers/B85/timer.c", "drivers/B85/adc.c", "drivers/B85/aes.c",
                 "drivers/B85/driver_ext/rf_pa.c", "vendor/common/tlkapi_debug.c",
                 "application/print/u_printf.c", "application/print/putchar.c", "drivers/B85/bsp.c", "drivers/B85/watchdog.c",
                 "drivers/B85/driver_ext/ext_misc.c", "drivers/B85/driver_ext/ext_calibration.c",
                 "drivers/B85/flash/flash_common.c", "vendor/common/ble_flash.c",
                 "vendor/common/user_config.c"):
        sources.append(SDK / name)
    sources.extend(APP / (name + ".c") for name in
                   ("product", "dvc_bus", "afe", "control", "soc", "store", "nor",
                    "history", "device", "registers", "rtu", "radio", "sif", "wired"))
    sources.extend(SDK / path for path in ("drivers/B85/i2c.c", "drivers/B85/uart.c",
                                           "vendor/common/flash_prot.c"))
    sources.extend(sorted((SDK / "drivers/B85/flash").glob("flash_mid*.c")))
    includes = [APP, SDK, SDK / "drivers/B85", SDK / "common", SDK / "vendor/common"]
    flags = ["-O2", "-std=gnu99", "-fshort-wchar", "-fpack-struct", "-fshort-enums",
             "-fno-jump-tables", "-ffunction-sections", "-fdata-sections",
             "-finline-small-functions", "-fms-extensions", "-DCHIP_TYPE=1",
             "-include", str(APP / "board.h")]
    flags.extend(["-DD008_CELLS=" + str(cells), "-DD008_NMC=" + str(int(chemistry == "nmc")),
                  "-DD008_CAPACITY_DAH=" + str(args.capacity_dah),
                  f"-DD008_DEFAULTS_ID={args.defaults_id}u",
                  "-DD008_LISHEN=" + str(int(args.sif != "a133")),
                  "-DD008_LISHEN_EXTENDED=" + str(int(args.sif == "lishen-extended")),
                  "-DAPP_FLASH_PROTECTION_ENABLE=1"])
    revision, build_id, dirty = "dev", 0, True
    if shutil.which("git"):
        head = subprocess.run(["git", "rev-parse", "--verify", "HEAD"], cwd=APP,
                              text=True, capture_output=True)
        sha = head.stdout.strip()
        if head.returncode == 0 and re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", sha):
            revision = sha[:8]
            build_id = int(revision, 16)
            status = subprocess.run(["git", "status", "--porcelain"], cwd=APP,
                                    text=True, capture_output=True)
            dirty = status.returncode != 0 or bool(status.stdout.strip())
            if dirty:
                revision += "-dev"
    flags.extend([f'-DD008_BUILD_TAG="{revision}"', f"-DD008_BUILD_ID=0x{build_id:08x}u",
                  f"-DD008_BUILD_DIRTY={int(dirty)}"])
    objects = []
    for index, source in enumerate(sources):
        obj = out / (str(index) + "-" + source.stem + ".o")
        options = ["-DMCU_STARTUP_8251=1"] if source.suffix == ".S" else flags
        run([compiler, *options, *["-I" + str(p) for p in includes],
             "-c", str(source), "-o", str(obj)])
        objects.append(str(obj))
    elf = out / "d008.elf"
    run([tool("ld"), "--gc-sections", "-T", str(PATCH / "project/tlsr_tc32/B85/boot.link"),
         "-L" + str(SDK / "proj_lib"), "-Map=" + str(out / "d008.map"), "-o", str(elf),
         *objects, "--start-group", "-llt_825x", "-llt_general_stack", "--end-group"])
    symbols = subprocess.check_output([tool("nm"), str(elf)], text=True, env=env)
    values = {p[2]: int(p[0], 16) for line in symbols.splitlines()
              if len(p := line.split()) == 3}
    reserve = values["__SRAM_SIZE"] - values["_ram_use_end_"]
    if values["__SRAM_SIZE"] != 0x848000 or reserve < 3072 or values["_sstored_"] > 0x1f000:
        raise SystemExit("目标超出 TLSR8251 的 RAM 或 APP 槽")
    if args.image or args.image_dir:
        import zlib
        image = out / "d008.bin"
        run([tool("objcopy"), "-O", "binary", str(elf), str(image)])
        checker = SDK / "script/tl_check_fw/tl_check_fw2.exe"
        result = subprocess.run([str(checker), str(image)], cwd=checker.parent, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
        data = image.read_bytes()
        if (b"done" not in result.stdout.lower() or data[8:12] != b"KNLT"
                or int.from_bytes(data[24:28], "little") != len(data)
                or len(data) > 0x1f000 or zlib.crc32(data) != 0xffffffff):
            raise SystemExit("原厂处理后的启动标志、长度或 CRC 不合格")
        if args.image_dir:
            refresh_suffix = f"-defaults-{args.defaults_id}" if args.defaults_id else ""
            destination = args.image_dir / f"d008-{cells}s-{chemistry}-{args.sif}{refresh_suffix}.bin"
            destination.parent.mkdir(parents=True, exist_ok=True)
            # 同目录替换，避免失败的构建留下半写入的正式 BIN。
            with tempfile.TemporaryDirectory(prefix=".d008-", dir=destination.parent) as staging:
                temporary = Path(staging) / destination.name
                temporary.write_bytes(data)
                temporary.replace(destination)
        else:
            destination = args.image
            with destination.open("xb") as target:
                target.write(data)
        print(f"{destination.resolve()}  {len(data)} B")
    print(f"{elf}  APP={values['_sstored_']} B  main stack={reserve} B", flush=True)
    if args.android_ota:
        sender = resolve_android_sender()
        if not sender.is_file():
            raise SystemExit(f"找不到 Android Sender：{sender}。可设置 BMS_ANDROID_SENDER 或手动升级。")
        # 每轮构建独占的已校验文件，避免另一个构建覆盖 bin/ 中的同名产物。
        print("正在发送本次构建。请在安卓 App 查看 OTA 状态和重连结果。", flush=True)
        result = subprocess.run([str(sender), "--firmware", str(image), "--auto-ota"], cwd=sender.parent)
        if result.returncode:
            raise SystemExit(f"Android Sender 失败（退出码 {result.returncode}），已导出的 BIN 可手动升级。")

if __name__ == "__main__":
    main()
