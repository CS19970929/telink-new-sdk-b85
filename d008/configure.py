"""VS Code 的 D008 正式固件配置窗口。"""
import argparse
from dataclasses import asdict
from decimal import Decimal, InvalidOperation
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import tkinter as tk
from tkinter import messagebox, ttk

from build import APP, CONFIG_FILE, ROOT, BuildConfig, load_config


CHEMISTRIES = {"铁锂 (LFP)": "lfp", "三元 (NMC)": "nmc"}
PROTOCOLS = {"锂神扩展": "lishen-extended", "锂神标准": "lishen", "A1.3.3": "a133"}


def form_config(cells_text, chemistry, capacity_text, protocol, refresh, defaults_id):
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
    number = 0
    if refresh:
        try:
            number = int(defaults_id)
        except ValueError as exc:
            raise ValueError("请输入刷新编号，或点击保存时自动生成。") from exc
        if number == 0:
            raise ValueError("勾选刷新时，编号须大于 0。")
    return BuildConfig(cells, chemistry, int(capacity_dah), protocol, number)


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
    window.title("D008 正式固件配置")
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
    refresh = tk.BooleanVar(value=bool(saved.defaults_id))
    defaults_id = tk.StringVar(value=str(saved.defaults_id) if saved.defaults_id else "")

    def selected_config(number):
        return form_config(cells.get(), CHEMISTRIES[chemistry.get()], capacity.get(),
                           PROTOCOLS[protocol.get()], refresh.get(), number)

    def save():
        nonlocal saved
        number = defaults_id.get().strip()
        if refresh.get() and not number:
            number = str(int(time.time()))
        try:
            config = selected_config(number)
            save_config(config, saved)
        except (OSError, TypeError, ValueError) as exc:
            messagebox.showerror("保存源码配置失败", str(exc), parent=window)
            return
        if config.defaults_id:
            defaults_id.set(str(config.defaults_id))
        saved = config
        messagebox.showinfo("源码配置已保存", "请在 Git 查看 d008/build_config.json 的差异。"
                            "提交后即可编译 BIN 或 OTA。", parent=window)

    def start(image, android_ota=False):
        try:
            if selected_config(defaults_id.get()) != load_config():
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

    ttk.Label(panel, text="D008 / DVC1124-2 · 正式固件").grid(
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

    number_entry = ttk.Entry(panel, textvariable=defaults_id, state="normal" if refresh.get() else "disabled")
    ttk.Checkbutton(panel, text="启动后刷新镜像默认参数", variable=refresh,
                    command=lambda: number_entry.configure(state="normal" if refresh.get() else "disabled")).grid(
        row=5, column=0, columnspan=2, sticky="w", pady=(6, 0))
    ttk.Label(panel, text="刷新编号（留空时保存自动生成）").grid(row=6, column=0, sticky="w", padx=(0, 14), pady=4)
    number_entry.grid(row=6, column=1, sticky="ew")
    if editor:
        ttk.Button(panel, text="打开保护参数源码", command=open_protection_defaults).grid(
            row=7, column=1, sticky="e", pady=(6, 0))
    ttk.Label(panel, text="保存源码配置并提交 Git 后，可导出带提交号的 BIN。\n"
                          "普通 OTA 保参；串数/电芯类型变化自动重建产品参数。\n"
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
