# SPDX-License-Identifier: GPL-3.0-or-later
"""Check Vulkan presentation after minimizing/restoring the SDK cube on Windows."""
import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import subprocess
import time


def wait_for(check, child, description, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        if child.poll() is not None:
            raise RuntimeError(f"cube exited ({child.returncode}) while waiting for {description}")
        time.sleep(0.04)
    raise TimeoutError(f"timed out waiting for {description}")


def user32_api():
    api = ctypes.WinDLL("user32", use_last_error=True)
    callback = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    api.EnumWindows.argtypes = [callback, wintypes.LPARAM]
    api.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    api.IsWindowVisible.argtypes = [wintypes.HWND]
    api.GetForegroundWindow.restype = wintypes.HWND
    api.IsIconic.argtypes = [wintypes.HWND]
    api.ShowWindowAsync.argtypes = [wintypes.HWND, ctypes.c_int]
    return api, callback


def find_window(api, callback, pid):
    windows = []

    @callback
    def visit(hwnd, _):
        owner = wintypes.DWORD()
        api.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and api.IsWindowVisible(hwnd):
            windows.append(hwnd)
        return True

    api.EnumWindows(visit, 0)
    return next(iter(windows), None)


class PresentCounter:
    """Consume newly flushed, complete API dump lines once per poll."""
    def __init__(self, stream):
        self.stream = stream
        self.tail = b""
        self.total = 0

    def read(self):
        lines = (self.tail + self.stream.read()).split(b"\n")
        self.tail = lines.pop()
        self.total += sum(b"vkQueuePresentKHR(" in line and b"VK_SUCCESS" in line
                          for line in lines)
        return self.total


def collect(cube, dest):
    if os.name != "nt":
        raise RuntimeError("this test needs a Windows desktop")
    if not cube.is_file():
        raise FileNotFoundError(cube)
    dest.mkdir(parents=True, exist_ok=False)
    api, callback = user32_api()
    dump = dest / "api.log"
    diagnostics = dest / "stderr.log"
    layers = os.environ.get("VK_INSTANCE_LAYERS", "").split(os.pathsep)
    layer = "VK_LAYER_LUNARG_api_dump"
    if layer not in layers:
        layers.append(layer)
    env = dict(os.environ, VK_INSTANCE_LAYERS=os.pathsep.join(filter(None, layers)),
               VK_APIDUMP_DETAILED="false", VK_APIDUMP_FLUSH="true", VK_APIDUMP_NO_ADDR="true")
    frames = 900
    records = []
    with dump.open("wb") as stdout, diagnostics.open("wb") as stderr, dump.open("rb") as reader:
        argv = [str(cube), "--c", str(frames), "--validate", "--suppress_popups", "--present_mode", "2"]
        child = subprocess.Popen(argv, stdout=stdout, stderr=stderr, env=env)
        try:
            counter = PresentCounter(reader)
            hwnd = wait_for(lambda: find_window(api, callback, child.pid), child, "cube window")
            wait_for(lambda: counter.read() >= 10, child, "initial presentation")
            for _ in range(3):
                had_focus = api.GetForegroundWindow() == hwnd
                api.ShowWindowAsync(hwnd, 6)  # SW_MINIMIZE
                wait_for(lambda: api.IsIconic(hwnd), child, "minimized state")
                time.sleep(0.25)
                focus_left = api.GetForegroundWindow() != hwnd
                api.ShowWindowAsync(hwnd, 9)  # SW_RESTORE
                wait_for(lambda: not api.IsIconic(hwnd), child, "restored state")
                start = counter.read()
                wait_for(lambda: counter.read() >= start + 10, child, "presentation after restore")
                records.append({"presents_after_restore": counter.total - start,
                                "foreground_before_minimize": had_focus,
                                "other_or_no_foreground_while_minimized": focus_left,
                                "foreground_after_restore": api.GetForegroundWindow() == hwnd})
            status = child.wait(timeout=45)
            total = counter.read()
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
    if status or total != frames:
        raise RuntimeError(f"exit {status}, successful presentations {total}/{frames}")
    return {"scope": "vulkan_sdk_cube_window_restore", "successful_presents": total,
            "cycles": records}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path, help="new directory for raw logs")
    args = parser.parse_args()
    print(json.dumps(collect(args.sdk.resolve() / "Bin" / "vkcube.exe", args.output_dir)))
