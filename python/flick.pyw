"""Flick 的 Python 启动器。

窗口、解码、渲染全部在 Flick.dll 里，和 Flick.exe 是同一份 C++ 代码，速度和界面完全一致。
这里只用标准库 ctypes 把 DLL 加载进 pythonw.exe：不运行陌生 exe，不需要管理员权限，不需要 pip 装任何包。

用法（Flick.dll 放在本脚本旁边）：
    pythonw flick.pyw [图片路径]
    python  flick.pyw --register [--quiet]     注册到"打开方式"/"默认应用"（只写当前用户注册表）
    python  flick.pyw --unregister [--quiet]   撤销
"""

import ctypes
import os
import sys

API_VERSION = 1
HERE = os.path.dirname(os.path.abspath(__file__))


def message(text: str) -> None:
    # pythonw 没有控制台，错误只能弹框
    ctypes.windll.user32.MessageBoxW(None, text, "Flick", 0x10)


def load_dll() -> ctypes.WinDLL:
    path = os.path.join(HERE, "Flick.dll")
    try:
        dll = ctypes.WinDLL(path)
    except OSError as e:
        message(f"加载失败：{path}\n\n{e}")
        sys.exit(1)
    dll.flick_api_version.restype = ctypes.c_int
    if dll.flick_api_version() != API_VERSION:
        message(f"Flick.dll 与 flick.pyw 版本不匹配（DLL {dll.flick_api_version()}，脚本 {API_VERSION}）。")
        sys.exit(1)
    dll.flick_run.argtypes = [ctypes.c_wchar_p]
    dll.flick_register.argtypes = [ctypes.c_wchar_p, ctypes.c_int]
    dll.flick_unregister.argtypes = [ctypes.c_int]
    return dll


def open_command() -> str:
    """双击图片时执行的命令：pythonw 无控制台；-I -S 跳过 site 和环境变量，启动更快也不受用户环境干扰。"""
    exe = sys.executable
    pythonw = os.path.join(os.path.dirname(exe), "pythonw.exe")
    if os.path.isfile(pythonw):
        exe = pythonw
    return f'"{exe}" -I -S "{os.path.abspath(__file__)}" "%1"'


def main() -> int:
    args = sys.argv[1:]
    dll = load_dll()
    if args and args[0].lower() in ("--register", "--unregister"):
        quiet = int(len(args) > 1 and args[1].lower() == "--quiet")
        if args[0].lower() == "--register":
            return dll.flick_register(open_command(), quiet)
        return dll.flick_unregister(quiet)
    return dll.flick_run(args[0] if args else None)


if __name__ == "__main__":
    # os._exit：窗口关了直接退，不等解释器慢慢收尾
    os._exit(main())
