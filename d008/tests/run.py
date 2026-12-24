"""编译真实业务源码。主机可执行文件和日志均放临时目录。"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LIFECYCLE_UNITS = ["device", "store", "product", "history", "control", "soc", "meter", "sleep", "registers", "rtu", "afe"]
CASES = {
    # 先执行一线通专项，避免其他模块已有失败掩盖通信回归。
    "lishen": ["sif", "soc"], "lishen_extended": ["sif", "soc"], "wire": ["sif", "soc"],
    "a133": ["sif", "soc"],
    "meter": ["meter"], "soc": ["soc", "meter", "product"], "control": ["control", "product"],
    "sleep": ["sleep", "product"],
    "dvc_profile": ["afe", "product"], "dvc_profile_200": ["afe", "product"],
    "afe": ["afe", "product"], "afe_zero_enabled": ["afe", "product"], "dvc_bus": ["dvc_bus"],
    "commands": ["rtu", "registers", "product", "soc", "meter", "control"], "wide": ["sdk/wide"],
    "policy": ["product"], "lifecycle": LIFECYCLE_UNITS, "lifecycle_updates": LIFECYCLE_UNITS,
    "lifecycle_preserve": LIFECYCLE_UNITS, "lifecycle_refresh": LIFECYCLE_UNITS,
    "lifecycle_dirty_refresh": LIFECYCLE_UNITS,
    "lifecycle_idle": LIFECYCLE_UNITS,
    "storage": ["store", "product"], "history": ["history"],
    "radio": ["product"],
}
LIFECYCLE_SCENARIOS = (
    ("save-policy",),
    (), ("cold-init",), ("legacy-factory-restart",), ("retired-factory-command",), ("shutdown-io",), ("protection",), ("output-storage",),
    ("afe-reset",), ("sleep-24h",), ("sleep-1h",), ("sleep-rest",), ("sleep-pack",), ("sleep-uv",), ("sleep-zero",),
    ("sleep-read-error",), ("sleep-openwire",), ("sleep-openwire-lost",), ("sleep-stale-charge",),
    ("ota-priority",),
)

def main():
    subprocess.run([sys.executable, "-B", str(ROOT / "tests" / "build_test.py")], check=True)
    compiler = os.environ.get("HOST_CC") or shutil.which("cc") or shutil.which("gcc")
    if not compiler and os.name == "nt":
        compiler = "C:/qp/qtools/MinGW32/bin/cc.exe"
    env = os.environ.copy()
    env["PATH"] = str(Path(compiler).parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="d008-host-") as out:
        for name in sys.argv[1:] or CASES:
            units = CASES[name]
            case = "lifecycle" if name.startswith("lifecycle") else {"lishen_extended": "lishen", "afe_zero_enabled": "afe", "dvc_profile_200": "dvc_profile"}.get(name, name)
            exe = Path(out) / (name + (".exe" if os.name == "nt" else ""))
            sdk_mock = ["-I", str(ROOT / "tests" / "dvc_sdk")] if name == "dvc_bus" else []
            if case == "lifecycle":
                sdk_mock = ["-I", str(ROOT / "tests" / "lifecycle_sdk")]
            identity = ["-DD008_BUILD_ID=0x1234abcdu", "-DD008_BUILD_DIRTY=1"] if name == "commands" else []
            policy = ["-DD008_CONFIG_UPDATES=D008_UPDATE(UPDATE_CAPACITY,1,capacity_dah,uint16_t,300),"
                      "D008_UPDATE(UPDATE_HW_SC,2,hw_sc_a10,uint16_t,5200),"
                      "D008_UPDATE(UPDATE_SW_OV,1,sw[OV].trip,uint16_t,3650),"
                      "D008_UPDATE(UPDATE_SLEEP,3,sleep_low_minutes,uint16_t,90),"
                      "D008_UPDATE(UPDATE_ENDPOINTS,4,full_mv,uint16_t,3520,2630),"] if name == "policy" else []
            if name == "lifecycle_updates":
                policy = ["-DD008_SOC_UPDATE_ID=11", "-DD008_SOC_UPDATE_PERCENT=37",
                          "-DD008_CYCLE_UPDATE_ID=12", "-DD008_CYCLE_UPDATE_COUNT=42"]
            if name in ("lifecycle_refresh", "lifecycle_dirty_refresh"):
                policy = ["-DD008_REFRESH_DEFAULTS=1", "-DD008_BUILD_ID=17u",
                          f"-DD008_BUILD_DIRTY={int(name == 'lifecycle_dirty_refresh')}", "-DD008_CAPACITY_DAH=240"]
            if name == "lifecycle_idle":
                policy = ["-DD008_IDLE_ADV_OFF_MINUTES=1"]
            if case == "afe":
                policy = [f"-DD008_ENABLE_ZERO_CALIBRATION={int(name == 'afe_zero_enabled')}"]
            if case == "dvc_profile":
                policy = ["-DD008_ENABLE_ZERO_CALIBRATION=0", f"-DSHUNT_UOHM={200 if name == 'dvc_profile_200' else 250}u"]
            if name == "radio":
                sdk_mock=["-Wno-missing-field-initializers"]
            subprocess.run([compiler, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", *sdk_mock, *identity, *policy,
                            "-DD008_LISHEN_EXTENDED=" + str(int(name == "lishen_extended")),
                            "-DD008_CELLS=" + ("23" if name in ("lifecycle_preserve", "lifecycle_refresh", "lifecycle_dirty_refresh") else "16"),
                            "-DD008_NMC=0", "-I", str(ROOT),
                            str(ROOT / "tests" / (case + "_test.c")),
                            *[str(ROOT / (unit + ".c")) for unit in units], "-o", str(exe)],
                           cwd=out, env=env, check=True)
            scenarios = LIFECYCLE_SCENARIOS if name == "lifecycle" else ((),)
            if name == "lifecycle_idle":
                scenarios = (("idle-adv",),)
            if name == "lifecycle_updates":
                scenarios = (("updates",),)
            if name in ("lifecycle_preserve", "lifecycle_dirty_refresh"):
                scenarios = (("defaults-preserve",),)
            if name == "lifecycle_refresh":
                scenarios = (("defaults-refresh",), ("defaults-refresh-sleep",))
            for args in scenarios:
                subprocess.run([str(exe), *args], cwd=out, env=env, check=True)

if __name__ == "__main__":
    main()
