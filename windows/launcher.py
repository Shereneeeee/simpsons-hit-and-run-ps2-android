import json
import os
import re
import struct
import subprocess
import sys
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox

APP_DIR = Path(sys.executable).resolve().parent if getattr(sys, "frozen", False) else Path(__file__).resolve().parent
CFG_PATH = APP_DIR / "launcher_config.json"
STATE_PATH = APP_DIR / "launcher_state.json"

def load_config():
    if CFG_PATH.exists():
        try:
            return json.loads(CFG_PATH.read_text(encoding="utf-8"))
        except Exception:
            pass
    return {
        "game_title": "The Simpsons: Hit & Run",
        "serial_id": "SLUS-20624",
        "region": "NTSC-U",
        "primary_color": "#FED41D",
        "secondary_color": "#1E293B",
        "accent_color": "#38BDF8",
        "bg_color": "#0F172A",
        "text_color": "#F8FAFC",
        "watermark_text": "Ported by ∅neShøt port",
    }

def read_serial_from_iso(path: Path) -> str:
    if path.suffix.lower() == ".chd":
        return "CHD-IMAGE"
    try:
        sector = 2048
        with open(path, "rb") as f:
            f.seek(16 * sector)
            pvd = f.read(sector)
            if len(pvd) < 200 or pvd[1:6] != b"CD001":
                return "UNKNOWN"
            root_rec = pvd[156:190]
            root_lba = struct.unpack_from("<I", root_rec, 2)[0]
            root_size = min(struct.unpack_from("<I", root_rec, 10)[0], 65536)
            f.seek(root_lba * sector)
            data = f.read(root_size)
            pos = 0
            while pos < len(data):
                rec_len = data[pos]
                if rec_len == 0:
                    pos = ((pos // sector) + 1) * sector
                    continue
                lba = struct.unpack_from("<I", data, pos + 2)[0]
                file_len = min(struct.unpack_from("<I", data, pos + 10)[0], 4096)
                name_len = data[pos + 32]
                name = data[pos + 33:pos + 33 + name_len].decode("ascii", errors="ignore").upper()
                if name.startswith("SYSTEM.CNF"):
                    f.seek(lba * sector)
                    cnf = f.read(file_len).decode("ascii", errors="ignore")
                    m = re.search(r"BOOT2\s*=\s*cdrom0:\s*\\?\s*([A-Z]{4})_(\d{3})\.(\d{2})", cnf, re.I)
                    if m:
                        return f"{m.group(1).upper()}-{m.group(2)}{m.group(3)}"
                    break
                pos += rec_len
    except Exception:
        pass
    return "UNKNOWN"

def find_play_exe() -> Path | None:
    candidates = [
        APP_DIR / "runtime" / "Play.exe",
        APP_DIR / "Play.exe",
    ]
    for c in candidates:
        if c.exists():
            return c
    return None

class SimpsonsWindowsLauncher(tk.Tk):
    def __init__(self):
        super().__init__()
        self.cfg = load_config()
        self.rom_path = self._load_saved_rom()
        self.title(f"{self.cfg.get('game_title', 'The Simpsons: Hit & Run')} — Windows Launcher")
        self.geometry("760x500")
        self.resizable(False, False)
        self.configure(bg=self.cfg.get("bg_color", "#0F172A"))
        self._build_ui()
        self._refresh_status()

    def _load_saved_rom(self) -> str:
        if STATE_PATH.exists():
            try:
                return json.loads(STATE_PATH.read_text(encoding="utf-8")).get("rom_path", "")
            except Exception:
                pass
        return ""

    def _save_rom(self, p: str):
        self.rom_path = p
        try:
            STATE_PATH.write_text(json.dumps({"rom_path": p}, indent=2), encoding="utf-8")
        except Exception:
            pass

    def _build_ui(self):
        bg = self.cfg.get("bg_color", "#0F172A")
        yel = self.cfg.get("primary_color", "#FED41D")
        card = self.cfg.get("secondary_color", "#1E293B")
        sky = self.cfg.get("accent_color", "#38BDF8")
        txt = self.cfg.get("text_color", "#F8FAFC")

        # Banner atas
        banner_box = tk.Frame(self, bg=bg, height=190)
        banner_box.pack(fill="x", padx=20, pady=(18, 8))
        banner_box.pack_propagate(False)

        splash_file = APP_DIR / "splash_bg.png"
        self.banner_img = None
        if splash_file.exists():
            try:
                from PIL import Image, ImageTk
                im = Image.open(splash_file).resize((720, 190))
                self.banner_img = ImageTk.PhotoImage(im)
                tk.Label(banner_box, image=self.banner_img, bg=bg, bd=0).pack()
            except Exception:
                pass
        if self.banner_img is None:
            tk.Label(
                banner_box, text=self.cfg.get("game_title", "The Simpsons: Hit & Run"),
                fg=yel, bg=card, font=("Segoe UI", 26, "bold")
            ).pack(expand=True, fill="both")

        # Info judul & serial
        header = tk.Frame(self, bg=bg)
        header.pack(fill="x", padx=22, pady=(4, 8))
        tk.Label(
            header, text=self.cfg.get("game_title", "The Simpsons: Hit & Run"),
            fg=yel, bg=bg, font=("Segoe UI", 18, "bold")
        ).pack(anchor="w")
        tk.Label(
            header,
            text=f"WINDOWS x64 NATIVE  •  {self.cfg.get('serial_id', 'SLUS-20624')}  •  {self.cfg.get('region', 'NTSC-U')}",
            fg=sky, bg=bg, font=("Segoe UI", 10, "bold")
        ).pack(anchor="w")

        # Status card
        status_frame = tk.Frame(self, bg=card, highlightbackground=yel, highlightthickness=2)
        status_frame.pack(fill="x", padx=22, pady=8)
        self.status_lbl = tk.Label(
            status_frame, text="", fg=txt, bg=card,
            font=("Segoe UI", 10), justify="left", anchor="w", wraplength=690
        )
        self.status_lbl.pack(fill="x", padx=14, pady=12)

        # Tombol aksi
        btn_row = tk.Frame(self, bg=bg)
        btn_row.pack(fill="x", padx=22, pady=12)

        tk.Button(
            btn_row, text="MAINKAN SEKARANG", command=self.launch_game,
            bg=yel, fg="#020617", activebackground="#EAB308",
            font=("Segoe UI", 12, "bold"), relief="flat", padx=20, pady=10, cursor="hand2"
        ).pack(side="left", expand=True, fill="x", padx=(0, 8))

        tk.Button(
            btn_row, text="PILIH FILE ISO / CHD", command=self.pick_iso,
            bg=card, fg=txt, activebackground="#334155",
            font=("Segoe UI", 11, "bold"), relief="flat", padx=18, pady=10, cursor="hand2",
            highlightbackground=sky, highlightthickness=1
        ).pack(side="left", expand=True, fill="x", padx=(8, 0))

        # Watermark
        wm = self.cfg.get("watermark_text", "")
        if wm:
            tk.Label(self, text=wm, fg="#94A3B8", bg=bg, font=("Segoe UI", 9)).pack(side="bottom", pady=8)

    def _refresh_status(self):
        exe = find_play_exe()
        exe_txt = f"Runtime Play! : Siap ({exe.name})" if exe else "Runtime Play! : Belum ditemukan di folder runtime/"
        if self.rom_path and Path(self.rom_path).exists():
            p = Path(self.rom_path)
            gb = p.stat().st_size / (1024 ** 3)
            serial = read_serial_from_iso(p)
            rom_txt = f"ISO/CHD       : {p.name} ({gb:.2f} GB)  |  Serial: {serial}"
        else:
            rom_txt = "ISO/CHD       : Belum dipilih. Klik 'PILIH FILE ISO / CHD'."
        self.status_lbl.config(text=f"{rom_txt}\n{exe_txt}")

    def pick_iso(self):
        f = filedialog.askopenfilename(
            title="Pilih ISO / CHD The Simpsons: Hit & Run",
            filetypes=[("PS2 Disc Image", "*.iso *.chd *.cso"), ("All Files", "*.*")]
        )
        if f:
            self._save_rom(f)
            self._refresh_status()

    def launch_game(self):
        if not self.rom_path or not Path(self.rom_path).exists():
            messagebox.showwarning("ISO Belum Dipilih", "Silakan pilih file ISO/CHD game terlebih dahulu.")
            return
        exe = find_play_exe()
        if not exe:
            messagebox.showerror(
                "Runtime Tidak Ditemukan",
                "Play.exe tidak ditemukan di folder aplikasi/runtime.\nPastikan semua file dari ZIP hasil build sudah diekstrak."
            )
            return
        try:
            subprocess.Popen([str(exe), "--disc", str(self.rom_path)], cwd=str(exe.parent))
        except Exception as exc:
            messagebox.showerror("Gagal Menjalankan", str(exc))

if __name__ == "__main__":
    SimpsonsWindowsLauncher().mainloop()
