"""链接 TLSR8251 ELF/MAP，可按需导出 BIN。链接产物位于用户临时目录。"""
import argparse
from dataclasses import dataclass, replace
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

APP = Path(__file__).resolve().parent
ROOT = APP.parent
PACKAGE = ROOT / "tc_ble_single_sdk-V3.4.2.8_Patch_0001"
SDK = PACKAGE / "tc_ble_single_sdk"
PATCH = PACKAGE / "tc_ble_single_sdk_v3.4.2.8_Patch" / "patch_0001_20250929"
CONFIG_FILE = APP / "build_config.json"
PROFILES = ("16s-lfp", "20s-nmc", "23s-lfp", "24s-lfp", "custom")
CHEMISTRIES = ("lfp", "nmc")
PROTOCOLS = ("lishen", "lishen-extended", "a133")


@dataclass(frozen=True)
class BuildConfig:
    cells: int
    chemistry: str
    capacity_dah: int
    sif: str
    refresh_defaults: bool

    def __post_init__(self):
        if self.chemistry not in CHEMISTRIES:
            raise ValueError("电池类型须为 lfp 或 nmc")
        max_cells = 23 if self.chemistry == "nmc" else 24
        if type(self.cells) is not int or not 4 <= self.cells <= max_cells:
            raise ValueError(f"串数应为 4～{max_cells} 的整数")
        if type(self.capacity_dah) is not int or not 1 <= self.capacity_dah <= 10000:
            raise ValueError("额定容量超限（0.1～1000.0 Ah）")
        if self.sif not in PROTOCOLS:
            raise ValueError("一线通协议无效")
        if type(self.refresh_defaults) is not bool:
            raise ValueError("refresh_defaults 须为 true 或 false")


def load_config():
    return BuildConfig(**json.loads(CONFIG_FILE.read_text(encoding="utf-8")))


def source_paths():
    return ["d008", SDK.relative_to(ROOT).as_posix(), PATCH.relative_to(ROOT).as_posix(),
            ":(exclude)d008/tests", ":(exclude,glob)d008/*.md"]


def source_revision():
    try:
        head = subprocess.run(["git", "rev-parse", "--verify", "HEAD"], cwd=ROOT,
                              text=True, capture_output=True)
    except FileNotFoundError:
        return "", True
    sha = head.stdout.strip()
    if head.returncode or not re.fullmatch(r"[0-9a-f]{40}|[0-9a-f]{64}", sha):
        return "", True
    status = subprocess.run(["git", "status", "--porcelain", "--untracked-files=all", "--", *source_paths()],
                            cwd=ROOT, text=True, capture_output=True)
    return sha, status.returncode != 0 or bool(status.stdout.strip())


def source_snapshot():
    # 只核对构建期间的工作树内容，不参与 Build ID 或固件参数刷新。
    # 包含已跟踪和未忽略的新文件，删除的文件也留下路径和缺失标记。
    listing = subprocess.run(
        ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", *source_paths()],
        cwd=ROOT, capture_output=True, check=True).stdout
    digest = sha256()
    for name in sorted(set(listing.split(b"\0")) - {b""}):
        digest.update(len(name).to_bytes(4, "little"))
        digest.update(name)
        path = ROOT / os.fsdecode(name)
        try:
            data = path.read_bytes()
        except FileNotFoundError:
            digest.update(b"\0")
        else:
            digest.update(b"\1")
            digest.update(sha256(data).digest())
    return digest.digest()


def verify_source(sha, source_dirty, snapshot, config):
    if (source_revision() != (sha, source_dirty) or source_snapshot() != snapshot
            or load_config() != config):
        raise SystemExit("构建期间 D008 源码或提交发生变动，请重新编译")


def resolve_config(args, saved):
    cells, chemistry = saved.cells, saved.chemistry
    if args.profile == "custom":
        if args.cells is None or args.chemistry is None:
            raise ValueError("定制装配需同时指定串数与化学体系")
        cells, chemistry = args.cells, args.chemistry
    elif args.cells is not None or args.chemistry is not None:
        raise ValueError("只有 custom 装配可以覆盖串数与化学体系")
    elif args.profile:
        count, chemistry = args.profile.split("s-")
        cells = int(count)
    overrides = {name: getattr(args, name) for name in ("capacity_dah", "sif")
                 if getattr(args, name) is not None}
    return replace(saved, cells=cells, chemistry=chemistry, **overrides)


def resolve_android_sender():
    sys.path.insert(0, str(APP.parent))
    from bms_tools.android_ota import default_sender

    return default_sender()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=PROFILES, help="仅链接 ELF 时可覆盖源码中的装配")
    parser.add_argument("--cells", type=int)
    parser.add_argument("--chemistry", choices=CHEMISTRIES)
    parser.add_argument("--capacity-dah", type=int, help="默认容量（0.1 Ah）")
    parser.add_argument("--sif", choices=PROTOCOLS)
    images = parser.add_mutually_exclusive_group()
    images.add_argument("--image", type=Path, help="按指定路径导出 BIN，已有文件时拒绝覆盖")
    images.add_argument("--image-dir", type=Path, help="在指定目录导出带提交号的 BIN")
    parser.add_argument("--android-ota", action="store_true", help="导出后经既有 Android Sender 请求 OTA")
    args = parser.parse_args()
    if args.android_ota and not args.image_dir:
        parser.error("--android-ota 需同时指定 --image-dir")
    if args.image and args.image.exists():
        parser.error("目标镜像已存在，请使用新的文件名")
    try:
        saved = load_config()
        config = resolve_config(args, saved)
    except (OSError, ValueError, TypeError) as exc:
        parser.error(str(exc))
    sha, source_dirty = source_revision()
    overridden = config != saved
    make_image = args.image is not None or args.image_dir is not None
    if make_image and overridden:
        parser.error("BIN 使用 d008/build_config.json，请先保存所选配置")
    if make_image and not sha:
        parser.error("无法获取 Git Build ID，请在有效 Git 工作树中构建")
    dirty = source_dirty or overridden
    if make_image and dirty:
        print("提示：存在未提交的 D008 修改，本次导出 -dev 开发固件；Build ID 仍为当前 Git 提交。", flush=True)
        if config.refresh_defaults:
            print("提示：开发固件不执行 OTA 默认参数一次性刷新；需要刷新时请提交源码及配置后重新编译。", flush=True)
    if make_image:
        try:
            snapshot = source_snapshot()
            verify_source(sha, source_dirty, snapshot, config)
        except (OSError, ValueError, TypeError, subprocess.CalledProcessError) as exc:
            parser.error(f"无法核对构建输入：{exc}")
    revision = (sha[:8] + ("-dev" if dirty else "")) if sha else "dev"
    build_id = int(sha[:8], 16) if sha else 0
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
                   ("product", "dvc_bus", "afe", "control", "soc", "sleep", "store", "nor",
                    "history", "device", "registers", "rtu", "radio", "sif", "wired"))
    sources.extend(SDK / path for path in ("drivers/B85/i2c.c", "drivers/B85/uart.c",
                                           "vendor/common/flash_prot.c"))
    sources.extend(sorted((SDK / "drivers/B85/flash").glob("flash_mid*.c")))
    includes = [APP, SDK, SDK / "drivers/B85", SDK / "common", SDK / "vendor/common"]
    flags = ["-O2", "-std=gnu99", "-fshort-wchar", "-fpack-struct", "-fshort-enums",
             "-fno-jump-tables", "-ffunction-sections", "-fdata-sections",
             "-finline-small-functions", "-fms-extensions", "-DCHIP_TYPE=1",
             "-include", str(APP / "board.h")]
    flags.extend([f"-DD008_CELLS={config.cells}", f"-DD008_NMC={int(config.chemistry == 'nmc')}",
                  f"-DD008_CAPACITY_DAH={config.capacity_dah}", f"-DD008_REFRESH_DEFAULTS={int(config.refresh_defaults)}",
                  f"-DD008_LISHEN={int(config.sif != 'a133')}",
                  f"-DD008_LISHEN_EXTENDED={int(config.sif == 'lishen-extended')}",
                  "-DAPP_FLASH_PROTECTION_ENABLE=1",
                  f'-DD008_BUILD_TAG="{revision}"', f"-DD008_BUILD_ID=0x{build_id:08x}u",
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
    if make_image:
        import zlib
        suffix = "-refresh-defaults" if config.refresh_defaults and not dirty else ""
        filename = f"d008-{config.cells}s-{config.chemistry}-{config.sif}-{revision}{suffix}.bin"
        image = out / filename
        run([tool("objcopy"), "-O", "binary", str(elf), str(image)])
        checker = SDK / "script/tl_check_fw/tl_check_fw2.exe"
        result = subprocess.run([str(checker), str(image)], cwd=checker.parent, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True)
        data = image.read_bytes()
        if (b"done" not in result.stdout.lower() or data[8:12] != b"KNLT"
                or int.from_bytes(data[24:28], "little") != len(data)
                or len(data) > 0x1f000 or zlib.crc32(data) != 0xffffffff):
            raise SystemExit("原厂处理后的启动标志、长度或 CRC 不合格")
        try:
            verify_source(sha, source_dirty, snapshot, config)
        except (OSError, ValueError, TypeError, subprocess.CalledProcessError) as exc:
            raise SystemExit(f"无法核对构建输入：{exc}") from exc
        if args.image_dir:
            destination = args.image_dir / filename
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
        print(f"Git {sha}  SHA256 {sha256(data).hexdigest()}")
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
