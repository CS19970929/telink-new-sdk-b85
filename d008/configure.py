"""VS Code 的 D008 固件配置窗口。"""
import argparse
from dataclasses import asdict
from decimal import Decimal, InvalidOperation
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import tkinter as tk
from tkinter import messagebox, ttk

from build import APP, CONFIG_FILE, ROOT, BuildConfig, load_config


CHEMISTRIES = {"铁锂 (LFP)": "lfp", "三元 (NMC)": "nmc"}
PROTOCOLS = {"锂神扩展": "lishen-extended", "锂神标准": "lishen", "A1.3.3": "a133"}


def form_config(cells_text, chemistry, capacity_text, protocol, refresh):
    try:
        cells = int(cells_text)
    except ValueError as exc:
        raise ValueError("串数应为整数。") from exc
    try:
        capacity = Decimal(capacity_text)
        if not capacity.is_finite() or not Decimal("0.1") <= capacity <= 1000:
            raise ValueError("容量应为 0.1～1000.0 Ah。")
        capacity_dah = capacity * 10
        if capacity_dah != capacity_dah.to_integral_value():
            raise ValueError("容量最多支持一位小数。")
    except InvalidOperation as exc:
        raise ValueError("请输入有效的额定容量。") from exc
    return BuildConfig(cells, chemistry, int(capacity_dah), protocol, bool(refresh))


def save_config(config, original):
    if load_config() != original:
        raise ValueError("源码配置已被其他操作修改，请重新打开面板。")
    if config == original:
        return
    with tempfile.TemporaryDirectory(prefix=".d008-config-", dir=APP) as directory:
        staged = Path(directory) / CONFIG_FILE.name
        staged.write_bytes((json.dumps(asdict(config), indent=2) + "\n").encode("utf-8"))
        if load_config() != original:
            raise ValueError("源码配置已被其他操作修改，请重新打开面板。")
        staged.replace(CONFIG_FILE)


def choose_build(editor=None):
    window = tk.Tk()
    window.title("D008 固件配置")
    window.resizable(False, False)
    panel = ttk.Frame(window, padding=16)
    panel.grid()
    choices = {}
    try:
        saved = load_config()
    except (OSError, TypeError, ValueError) as exc:
        window.withdraw()
        messagebox.showerror("读取源码配置失败", str(exc), parent=window)
        window.destroy()
        return None
    cells = tk.StringVar(value=str(saved.cells))
    chemistry = tk.StringVar(value=next(label for label, value in CHEMISTRIES.items() if value == saved.chemistry))
    capacity = tk.StringVar(value=f"{saved.capacity_dah / 10:.1f}")
    protocol = tk.StringVar(value=next(label for label, value in PROTOCOLS.items() if value == saved.sif))
    refresh = tk.BooleanVar(value=saved.refresh_defaults)

    def selected_config():
        return form_config(cells.get(), CHEMISTRIES[chemistry.get()], capacity.get(),
                           PROTOCOLS[protocol.get()], refresh.get())

    def save():
        nonlocal saved
        try:
            config = selected_config()
            save_config(config, saved)
        except (OSError, TypeError, ValueError) as exc:
            messagebox.showerror("保存源码配置失败", str(exc), parent=window)
            return
        saved = config
        messagebox.showinfo("源码配置已保存", "请在 Git 查看 d008/build_config.json 的差异。"
                            "现在即可编译 BIN 或 OTA，无需提交 Git。", parent=window)

    def start(image, android_ota=False):
        try:
            if selected_config() != load_config():
                raise ValueError("面板参数尚未保存，请先点击「保存源码配置」。")
        except (OSError, TypeError, ValueError) as exc:
            messagebox.showerror("配置无效", str(exc), parent=window)
            return
        args = []
        if image:
            args += ["--image-dir", str(ROOT / "bin")]
        if android_ota:
            args.append("--android-ota")
        choices["args"] = args
        window.destroy()

    ttk.Label(panel, text="D008 / DVC1124-2 · 固件配置").grid(
        row=0, column=0, columnspan=2, sticky="w", pady=(0, 8))
    for row, (label, entry) in enumerate((
        ("串数", ttk.Spinbox(panel, from_=4, to=24, textvariable=cells)),
        ("电池类型", ttk.Combobox(panel, textvariable=chemistry, values=tuple(CHEMISTRIES), state="readonly")),
        ("额定容量 (Ah)", ttk.Spinbox(panel, from_=0.1, to=1000, increment=0.1,
                                     format="%.1f", textvariable=capacity)),
        ("一线通协议", ttk.Combobox(panel, textvariable=protocol, values=tuple(PROTOCOLS), state="readonly")),
    ), start=1):
        ttk.Label(panel, text=label).grid(row=row, column=0, sticky="w", padx=(0, 14), pady=4)
        entry.grid(row=row, column=1, sticky="ew")

    def open_protection_defaults():
        try:
            subprocess.Popen([editor, "--reuse-window", str(APP / "product.c")], cwd=ROOT)
        except OSError as exc:
            messagebox.showerror("打开保护参数源码失败", str(exc), parent=window)

    ttk.Checkbutton(panel, text="启动后一次性刷新镜像默认参数", variable=refresh).grid(
        row=5, column=0, columnspan=2, sticky="w", pady=(6, 0))
    if editor:
        ttk.Button(panel, text="打开保护参数源码", command=open_protection_defaults).grid(
            row=7, column=1, sticky="e", pady=(6, 0))
    ttk.Label(panel, text="保存源码配置后即可编译 BIN 或 OTA，无需提交 Git。\n"
                          "未提交修改生成 -dev 固件，不执行默认参数刷新。\n"
                          "需通过 OTA 刷新已有参数时，勾选并提交 Git 后重新编译。\n"
                          "编译并 OTA 前，请在安卓 App 连接待升级的 D008。").grid(
        row=8, column=0, columnspan=2, sticky="w", pady=(10, 0))
    buttons = ttk.Frame(panel)
    buttons.grid(row=9, column=0, columnspan=2, sticky="e", pady=(12, 0))
    for label, action in (("保存源码配置", save), ("仅链接 ELF", lambda: start(False)),
                          ("编译 BIN", lambda: start(True)),
                          ("编译并 OTA", lambda: start(True, android_ota=True)), ("取消", window.destroy)):
        ttk.Button(buttons, text=label, command=action).pack(side="left", padx=3)
    window.bind("<Escape>", lambda _: window.destroy())
    window.mainloop()
    return choices.get("args")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", help="VS Code 可执行文件")
    args = choose_build(parser.parse_args().editor)
    if args is None:
        return 0
    return subprocess.run([sys.executable, "-X", "utf8", "-B", str(APP / "build.py"), *args],
                          cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
