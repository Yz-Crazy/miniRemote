import argparse
import json
from pathlib import Path
import platform
import runpy
import secrets
import signal
import subprocess
import sys
import time


VERIFIER = runpy.run_path(str(Path(__file__).with_name("check-game-m0.py")))
CASES = {
    "dxgi-capture": "主屏动态画面采集（10 秒）",
    "dxgi-invalid-display": "拒绝不存在的显示器",
    "keyboard": "组合键 Shift + W",
    "wrong-title": "拒绝错误的窗口标题",
    "interrupted": "按住 Shift + W 时中断并释放",
    "mouse": "按住右键向右移动",
}


class Response:
    def __init__(self):
        self.events = []
        self.held = set()
        self.position = None
        self.distance = 0
        self.moves = 0
        self.interrupted = False

    def key(self, event, down):
        if event.keycode == 0x57:
            self.button("forward", down)
        elif event.keysym == "Shift_L" or event.keycode == 0xA0:
            self.button("shift", down)

    def button(self, name, down):
        if down and name in self.held:
            return
        if len(self.events) < 16:
            self.events.append(name + ("_down" if down else "_up"))
        if down:
            self.held.add(name)
        else:
            self.held.discard(name)

    def mouse(self, down, position):
        if down:
            self.position = position
        elif self.position is not None:
            self.distance = position - self.position
        self.button("right", down)

    def move(self, position):
        if "right" in self.held and position > self.position:
            self.moves += 1

    def validate(self, name, report):
        VERIFIER["check_input"](name, report)
        expected = {"keyboard": VERIFIER["KEYBOARD"], "interrupted": VERIFIER["KEYBOARD"],
                    "mouse": ["right_down", "right_up"], "wrong-title": []}
        if self.events != expected[name] or self.held:
            raise ValueError(f"{name}: unexpected window events {self.events}")
        if name != "mouse" and report["accepted_sequence"] != self.events:
            raise ValueError(f"{name}: window and probe disagree")
        if name == "mouse" and (self.moves == 0 or self.distance <= 0):
            raise ValueError("No rightward drag in the test window")
        if name == "interrupted" and not self.interrupted:
            raise ValueError("Did not interrupt while Shift+W was held")

    def report(self):
        return dict(events=self.events, held=sorted(self.held), drag_dx=self.distance,
                    right_motion_samples=self.moves, interrupted_while_held=self.interrupted)


class Desktop:
    def __init__(self, tk):
        self.root = tk.Tk()
        self.title = "miniRemote M0 - " + secrets.token_hex(8)
        self.root.title(self.title)
        self.root.geometry("760x400+20+20")
        self.root.resizable(False, False)
        self.canvas = canvas = tk.Canvas(self.root, bg="#112339", highlightthickness=0)
        canvas.pack(fill="both", expand=True)
        canvas.create_text(36, 40, anchor="w", text="miniRemote   /   M0 桌面自测",
                           fill="#78dfcb", font=("Microsoft YaHei UI", 16, "bold"))
        self.message = canvas.create_text(36, 110, anchor="w", fill="white", font=("Microsoft YaHei UI", 13),
                                          text="测试 Shift + W、右键拖动和主屏 DXGI 更新。仅在本窗口接收动作。")
        self.detail = canvas.create_text(36, 162, anchor="w", fill="#b6cadd", font=("Microsoft YaHei UI", 11),
                                         text="请用英文键盘布局，点击后松开键鼠，保持窗口在主屏前台约 35 秒。")
        self.bar = canvas.create_rectangle(36, 220, 86, 242, fill="#78dfcb", outline="")
        canvas.create_rectangle(36, 282, 245, 342, fill="#78dfcb", outline="", tags="start")
        canvas.create_text(140, 312, text="同意并开始测试", fill="#112339",
                           font=("Microsoft YaHei UI", 13, "bold"), tags="start")
        canvas.create_text(280, 312, anchor="w", text="Esc 或切走窗口可停止", fill="#b6cadd")
        self.started = False
        self.cancelled = False
        self.response = Response()
        canvas.tag_bind("start", "<ButtonRelease-1>", self.start)
        self.root.protocol("WM_DELETE_WINDOW", self.cancel)
        self.root.bind("<Escape>", self.cancel)
        canvas.bind("<FocusOut>", self.lost_focus)
        canvas.bind("<KeyPress>", lambda event: self.response.key(event, True))
        canvas.bind("<KeyRelease>", lambda event: self.response.key(event, False))
        canvas.bind("<ButtonPress-3>", lambda event: self.response.mouse(True, event.x))
        canvas.bind("<B3-Motion>", lambda event: self.response.move(event.x))
        canvas.bind("<ButtonRelease-3>", lambda event: self.response.mouse(False, event.x))

    def start(self, event):
        self.canvas.focus_set()
        self.canvas.delete("start")
        self.canvas.create_rectangle(36, 282, 245, 342, outline="#78dfcb", width=2)
        self.canvas.create_text(140, 312, text="鼠标停留区", fill="#78dfcb")
        self.started = True

    def lost_focus(self, event):
        if self.started:
            self.cancel()

    def cancel(self, event=None):
        self.cancelled = True
        self.root.title("miniRemote M0 - stopped")

    def tick(self):
        self.root.update()
        if self.cancelled or (self.started and self.root.focus_get() != self.canvas):
            raise InterruptedError("Desktop test cancelled or focus lost")
        time.sleep(0.01)

    def pointer_ready(self):
        screen_x, screen_y = self.canvas.winfo_pointerxy()
        local_x = screen_x - self.canvas.winfo_rootx()
        local_y = screen_y - self.canvas.winfo_rooty()
        return (36 <= local_x <= 245 and 282 <= local_y <= 342
                and self.canvas.winfo_containing(screen_x, screen_y) == self.canvas)

    def prepare_mouse(self):
        self.canvas.itemconfigure(self.message, text="请将指针放进左下方的鼠标停留区，无需点击")
        self.canvas.itemconfigure(self.detail, text="保持 1 秒后自动开始。请松开键鼠，等待右键拖动结束。")
        deadline = time.monotonic() + 30
        ready_since = None
        while time.monotonic() < deadline:
            self.tick()
            if not self.pointer_ready():
                ready_since = None
            elif ready_since is None:
                ready_since = time.monotonic()
            elif time.monotonic() - ready_since >= 1:
                return
        raise InterruptedError("Mouse was not in the marked area; no drag started")

    def monitor(self, process, name):
        start = time.monotonic()
        self.canvas.itemconfigure(self.message, text=f"{list(CASES).index(name) + 1} / {len(CASES)}    {CASES[name]}")
        while process.poll() is None:
            self.tick()
            elapsed = time.monotonic() - start
            if elapsed > 20:
                raise TimeoutError(f"{name} timed out")
            offset = int(elapsed * 320) % 634
            self.canvas.coords(self.bar, 36 + offset, 220, 86 + offset, 242)
            response = self.response
            if name == "mouse" and not response.events and not self.pointer_ready():
                raise InterruptedError("Pointer left the marked area before right button down")
            if name == "interrupted" and response.held == {"shift", "forward"} and not response.interrupted:
                process.send_signal(signal.CTRL_BREAK_EVENT)
                response.interrupted = True
            detail = "  ".join(response.events) or "请保持窗口在前台，等待探针执行…"
            self.canvas.itemconfigure(self.detail, text=detail)
        for _ in range(10):
            self.tick()


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def run_case(window, bin_dir, directory, name):
    capture = name.startswith("dxgi-")
    if capture:
        options = ["--seconds", "10"] if name == "dxgi-capture" else ["--seconds", "1", "--display", r"\\.\DISPLAY9999"]
        command = [bin_dir / "remote-m0-dxgi-probe.exe", *options]
    else:
        target = window.title + ("-invalid" if name == "wrong-title" else "")
        command = [bin_dir / "remote-m0-sendinput-probe.exe", "--scenario",
                   "mouse" if name == "mouse" else "keyboard", "--window-title", target]
    window.response = Response()
    window.tick()
    if name == "mouse":
        window.prepare_mouse()
    with (directory / f"{name}.json").open("wb") as output, (directory / f"{name}.log").open("wb") as log:
        process = subprocess.Popen(command, stdout=output, stderr=log, creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
        try:
            window.monitor(process, name)
        finally:
            if process.poll() is None:
                window.cancel()
                if capture:
                    process.terminate()
                else:
                    try:
                        process.send_signal(signal.CTRL_BREAK_EVENT)
                    except OSError:
                        pass
                process.wait(timeout=8)
            stem = "dxgi" if name == "dxgi-capture" else name
            (directory / f"{stem}-exit-code.txt").write_text(str(process.returncode), encoding="ascii")
            if not capture:
                save(directory / f"{name}-window.json", window.response.report())
    if not capture:
        code = 2 if name in ("wrong-title", "interrupted") else 0
        report = VERIFIER["read_case"](directory, name, code)
        window.response.validate(name, report)


def run_suite(window, bin_dir, directory):
    while not window.started:
        window.tick()
    directory.mkdir(parents=True)
    stamp = bin_dir / "miniremote-revision.txt"
    manifest = dict(run_id=directory.name, scope="synthetic_desktop", system=platform.platform(),
                    revision=stamp.read_text(encoding="ascii").strip() if stamp.exists() else None,
                    game_response_status="NOT_RUN", display_fps_status="NOT_RUN",
                    status="NOT_RUN", cases={name: "NOT_RUN" for name in CASES})
    try:
        for name in CASES:
            print(f"Starting {name}", flush=True)
            run_case(window, bin_dir, directory, name)
            if name == "dxgi-capture":
                capture = VERIFIER["read_case"](directory, name, 0)
                manifest["capture"] = VERIFIER["capture_metrics"](capture)
            if name == "dxgi-invalid-display":
                VERIFIER["check_invalid_display"](directory)
            manifest["cases"][name] = "PASS"
        manifest["status"] = "PASS"
    except (InterruptedError, KeyboardInterrupt) as error:
        manifest["error"] = str(error) or "cancelled"
        manifest["stopped_at"] = name
        raise
    except Exception as error:
        manifest["status"] = manifest["cases"][name] = "FAIL"
        manifest["error"] = str(error)
        raise
    finally:
        save(directory / "manifest.json", manifest)


def main():
    parser = argparse.ArgumentParser(description="Run visible Windows desktop input and DXGI checks")
    parser.add_argument("run_dir", type=Path, help="New output directory")
    parser.add_argument("--bin-dir", type=Path, default=Path(__file__).resolve().parents[1] / "bin")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("Requires an interactive Windows desktop")
    if args.run_dir.exists():
        parser.error("Choose a new output directory")
    for probe in ("sendinput", "dxgi"):
        path = args.bin_dir / f"remote-m0-{probe}-probe.exe"
        if not path.is_file():
            parser.error(f"Missing {path}")
    try:
        import tkinter
    except ImportError:
        parser.error("Enable Tcl/Tk in the Windows Python installer")
    window = Desktop(tkinter)
    try:
        run_suite(window, args.bin_dir.resolve(), args.run_dir)
    except (KeyboardInterrupt, InterruptedError) as error:
        parser.exit(2, f"Desktop test cancelled: {error}\n")
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"Desktop test failed: {error}\n")
    finally:
        window.root.destroy()
    print(f"Desktop checks passed. See {args.run_dir / 'manifest.json'}")


if __name__ == "__main__":
    main()
