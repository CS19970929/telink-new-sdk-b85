"""编译并运行 Classic 固件真实业务源码，主机产物放用户临时区。"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from classic_reference import compare

ROOT = Path(__file__).resolve().parents[1]
PARAMETERS = ["classic", "parameters"]
SOC = ["soc_classic", "meter"]
FLASH = PARAMETERS + SOC + ["flash_store", "log_record", "classic_upgrade"]
SCI = PARAMETERS + SOC + ["fault", "log_record", "sci_upper"]
APP = FLASH + ["app", "data_deal", "fault", "sci_upper"]
CASES = (
    ("meter", ["meter"], [], ((),)),
    ("wide", ["sdk/wide"], [], ((),)),
    ("dvc_bus", ["dvc_bus"], ["-I", str(ROOT / "tests/dvc_sdk")], ((),)),
    ("classic_afe", PARAMETERS + ["dvc_afe", "data_deal", "fault"], [], ((),)),
    ("classic_soc", PARAMETERS + SOC, [], ((),)),
    ("classic_flash", FLASH, [], ((),)),
    ("classic_protocol", SCI, [], ((),)),
    ("classic_app", APP, ["-I", str(ROOT / "tests/lifecycle_sdk")],
     tuple((s,) for s in ("normal", "series", "rollback", "protection", "ota", "storage",
                          "sleep1", "sleep2", "sleep3", "no-afe", "upgrade"))),
    ("classic_app-23s", APP, ["-I", str(ROOT / "tests/lifecycle_sdk"), "-DD008_CELLS=23"],
     (("upgrade",),)),
    ("lishen", ["sif", *SOC], ["-DD008_LISHEN_EXTENDED=0"], ((),)),
    ("lishen-extended", ["sif", *SOC], ["-DD008_LISHEN_EXTENDED=1"], ((),)),
    ("wire", ["sif", *SOC], ["-DD008_LISHEN_EXTENDED=0"], ((),)),
    ("radio", [], ["-Wno-missing-field-initializers"], ((),)),
)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--a002", type=Path, help="指定提交的 A002 源码工作树")
    cli.add_argument("--packed", action="store_true", help="同时使用 TC32 的结构打包和短枚举选项")
    args = cli.parse_args()
    compiler = os.environ.get("HOST_CC") or shutil.which("cc") or shutil.which("gcc")
    if not compiler and os.name == "nt":
        compiler = "C:/qp/qtools/MinGW32/bin/cc.exe"
    if not compiler:
        cli.error("请设置 HOST_CC")
    env = dict(os.environ)
    env["PATH"] = str(Path(compiler).parent) + os.pathsep + env["PATH"]
    layout = ["-fpack-struct", "-fshort-enums"] if args.packed else []
    with tempfile.TemporaryDirectory(prefix="d008-classic-host-") as output:
        for name, units, options, scenarios in CASES:
            exe = Path(output) / (name + (".exe" if os.name == "nt" else ""))
            case = name.split("-")[0]
            subprocess.run([compiler, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
                            *layout, *options, "-I", str(ROOT), str(ROOT / "tests" / (case + "_test.c")),
                            *[str(ROOT / (unit + ".c")) for unit in units], "-o", str(exe)],
                           cwd=output, env=env, check=True)
            for scenario in scenarios:
                subprocess.run([str(exe), *scenario], cwd=output, env=env, check=True)
            if name=="classic_protocol" and args.a002:
                compare(args.a002.resolve(), exe, compiler, env)


if __name__ == "__main__":
    main()
