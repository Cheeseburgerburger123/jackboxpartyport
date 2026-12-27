"""The patcher's window: pick the game and where to put the result, choose what to convert, press Start."""

import queue
import subprocess
import sys
import threading
import time
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, font, messagebox, ttk
from tkinter.scrolledtext import ScrolledText

import analytics
import doctor
import jackbox_patcher as jp
import prereqs

SOUND_NOTE = ("Turns the FMOD sound banks into MP3s. Turning this off makes patching much quicker, "
              "but most of the game's sound (music, effects, the host) won't play (Note: Drawful 2 uses pretty much none of this. Turning this setting off is reccomended for Drawful 2 to save time!)")
VIDEO_NOTE = ("Turns the CRIWARE .usm animations into .flv. Turning this off makes patching much quicker and can "
              "make the game run better in places, but a lot of it will be black or broken (especially in "
              "Quiplash 3), and some parts may not load at all.")
GRAY = {"foreground": "gray"}


class ScrolledFrame(ttk.Frame):
    """A frame that scrolls once what's in it (in `inner`) is taller than `most` pixels."""

    def __init__(self, parent, most=420):
        super().__init__(parent)
        self.most = most
        self.canvas = tk.Canvas(self, highlightthickness=0, borderwidth=0, yscrollincrement=12)
        try:
            self.canvas.configure(background=ttk.Style().lookup("TFrame", "background"))
        except tk.TclError:
            pass  # (a theme without one)
        self.bar = ttk.Scrollbar(self, command=self.canvas.yview)
        self.canvas.configure(yscrollcommand=self.bar.set)
        self.canvas.pack(side="left", fill="both", expand=True)
        self.inner = ttk.Frame(self.canvas)
        self.canvas.create_window(0, 0, anchor="nw", window=self.inner)
        self.inner.bind("<Configure>", self.fit)
        win = self.winfo_toplevel()
        # One step of a wheel is 120 on Windows; a Mac sends many small ones, and Linux presses button 4 or 5.
        win.bind("<MouseWheel>", lambda e: self.scroll(-e.delta // 40 if abs(e.delta) >= 120 else -e.delta))
        win.bind("<Button-4>", lambda e: self.scroll(-3))
        win.bind("<Button-5>", lambda e: self.scroll(3))

    def fit(self, _event):
        w, h = self.inner.winfo_reqwidth(), self.inner.winfo_reqheight()
        self.canvas.configure(width=w, height=min(h, self.most), scrollregion=(0, 0, w, h))
        if h > self.most:
            self.bar.pack(side="right", fill="y", before=self.canvas)

    def scroll(self, steps):
        if self.inner.winfo_reqheight() > self.canvas.winfo_height():
            self.canvas.yview_scroll(steps, "units")


class App:
    def __init__(self, root):
        self.root = root
        self.lines = queue.Queue()
        self.worker = None
        self.bold = font.nametofont("TkDefaultFont").copy()
        self.bold.configure(weight="bold")
        root.title(f"Jackbox patcher for Flashplayer Emu (version {jp.VERSION})")
        root.minsize(660, 640)

        f = ttk.Frame(root, padding=12)
        f.pack(fill="both", expand=True)
        f.columnconfigure(1, weight=1)
        r = 0

        ttk.Label(f, text="Game folder:").grid(row=r, column=0, sticky="w")
        self.game = tk.StringVar()
        ttk.Entry(f, textvariable=self.game).grid(row=r, column=1, sticky="ew", padx=6)
        picks = ttk.Frame(f)
        picks.grid(row=r, column=2)
        if sys.platform == "darwin":
            # Tk's folder picker treats an .app as a file, so the app gets its own button (macOS's own picker).
            ttk.Button(picks, text="Choose app…", command=self.pick_app).pack(fill="x")
            ttk.Button(picks, text="Choose folder…", command=self.pick_game).pack(fill="x")
        else:
            ttk.Button(picks, text="Choose…", command=self.pick_game).pack(fill="x")
        r += 1
        ttk.Label(f, text="Steam: right-click the game > Manage > Browse local files. "
                          "The folder that holds the game (or its .app) is enough.",
                  wraplength=560, **GRAY).grid(row=r, column=1, columnspan=2, sticky="w", padx=6, pady=(0, 10))
        r += 1

        # Where to: the SD card, or a folder to copy over later.
        self.dest = tk.StringVar(value="sd")
        ttk.Radiobutton(f, text="SD card:", variable=self.dest, value="sd", command=self.update_state).grid(
            row=r, column=0, sticky="w")
        self.card = tk.StringVar()
        self.cards = ttk.Combobox(f, textvariable=self.card, state="readonly")
        self.cards.grid(row=r, column=1, sticky="ew", padx=6)
        ttk.Button(f, text="Refresh", command=self.find_cards).grid(row=r, column=2)
        r += 1
        self.sd_opts = ttk.Frame(f)
        self.sd_opts.grid(row=r, column=1, columnspan=2, sticky="w", padx=6)
        self.emu = tk.BooleanVar(value=True)
        self.auto = tk.BooleanVar(value=True)
        ttk.Checkbutton(self.sd_opts, text="Install or update Flashplayer Emu on the card",
                        variable=self.emu).pack(anchor="w")
        ttk.Checkbutton(self.sd_opts, text="Start the game straight away when Flashplayer Emu opens (hold B for the menu)",
                        variable=self.auto).pack(anchor="w")
        r += 1
        ttk.Radiobutton(f, text="Folder:", variable=self.dest, value="folder", command=self.update_state).grid(
            row=r, column=0, sticky="w", pady=(8, 0))
        self.output = tk.StringVar(value=str(Path.home()))
        self.out_entry = ttk.Entry(f, textvariable=self.output)
        self.out_entry.grid(row=r, column=1, sticky="ew", padx=6, pady=(8, 0))
        self.out_button = ttk.Button(f, text="Choose…", command=self.pick_output)
        self.out_button.grid(row=r, column=2, pady=(8, 0))
        r += 1
        ttk.Label(f, text="The game's folder (e.g. TJSPLoader) is made in here. Copy it to the SD card yourself "
                          "into sd:/wiiu/apps/flashplayeremu/swf/. "
                          "(Not on the Desktop or in Documents if iCloud keeps those: it moves the files off the Mac.)",
                  wraplength=560, **GRAY).grid(row=r, column=1, columnspan=2, sticky="w", padx=6, pady=(0, 10))
        r += 1

        self.sound = tk.BooleanVar(value=True)
        self.video = tk.BooleanVar(value=True)
        ttk.Checkbutton(f, text="Patch FMOD", variable=self.sound).grid(
            row=r, column=0, columnspan=3, sticky="w")
        r += 1
        ttk.Label(f, text=SOUND_NOTE, wraplength=600, **GRAY).grid(
            row=r, column=0, columnspan=3, sticky="w", padx=24, pady=(0, 6))
        r += 1
        ttk.Checkbutton(f, text="Patch CRIWARE usm", variable=self.video).grid(
            row=r, column=0, columnspan=3, sticky="w")
        r += 1
        ttk.Label(f, text=VIDEO_NOTE, wraplength=600, **GRAY).grid(
            row=r, column=0, columnspan=3, sticky="w", padx=24, pady=(0, 8))
        r += 1

        self.start = ttk.Button(f, text="Start", command=self.go)
        self.start.grid(row=r, column=0, columnspan=3, pady=6)
        r += 1
        self.bar = ttk.Progressbar(f, mode="determinate", maximum=1000)
        self.bar.grid(row=r, column=0, columnspan=3, sticky="ew")
        r += 1
        self.status = tk.StringVar()
        ttk.Label(f, textvariable=self.status).grid(row=r, column=0, columnspan=3, sticky="w", pady=(2, 6))
        r += 1
        self.started = None
        self.step_text = ""
        self.text = ScrolledText(f, height=12, state="disabled", wrap="word")
        self.text.grid(row=r, column=0, columnspan=3, sticky="nsew")
        f.rowconfigure(r, weight=1)
        r += 1
        self.adv = ttk.Button(f, text="Advanced options…", command=self.advanced)
        self.adv.grid(row=r, column=2, sticky="e", pady=(8, 0))
        last = ttk.Frame(f)
        last.grid(row=r, column=0, columnspan=2, sticky="w", pady=(8, 0))
        self.doc = ttk.Button(last, text="Jackbox Doctor…", command=self.check_card)
        self.doc.pack(side="left")
        ttk.Label(last, text="Checks and updates what's already on the SD card.", **GRAY).pack(side="left", padx=6)

        self.find_cards()
        root.after(100, self.drain)
        root.after(600, self.first_check)

    # ---- choices

    def find_cards(self):
        found = [str(p) for p in jp.find_sd_cards()]
        self.cards["values"] = found
        if found:
            if self.card.get() not in found:
                self.card.set(found[0])
        else:
            self.card.set("")
            self.dest.set("folder")
        self.update_state()

    def update_state(self):
        sd = self.dest.get() == "sd"
        for w in self.sd_opts.winfo_children():
            w.configure(state="normal" if sd else "disabled")
        self.out_entry.configure(state="disabled" if sd else "normal")
        self.out_button.configure(state="disabled" if sd else "normal")

    def pick_game(self):
        d = filedialog.askdirectory(title="The game's folder")
        if d:
            self.game.set(d)

    def pick_app(self):
        path = self.choose_app()
        if path:
            self.game.set(path)

    def choose_app(self, prompt="The game's .app"):
        steam = Path.home() / "Library/Application Support/Steam/steamapps/common"
        where = f' default location (POSIX file "{steam}")' if steam.is_dir() else ""
        script = (f'POSIX path of (choose file with prompt "{prompt}" '
                  f'of type {{"com.apple.application-bundle"}}{where})')
        try:
            r = subprocess.run(["osascript", "-e", script], capture_output=True, text=True)
        except OSError as e:
            messagebox.showerror("Patcher", f"Couldn't open the picker: {e}. Type the path in instead.")
            return None
        path = r.stdout.strip().rstrip("/")
        return path if r.returncode == 0 and path else None

    def pick_output(self):
        d = filedialog.askdirectory(title="Where to make the game's folder")
        if d:
            self.output.set(d)

    # ---- log

    def say(self, msg):
        self.text.configure(state="normal")
        self.text.insert("end", msg + "\n")
        self.text.see("end")
        self.text.configure(state="disabled")

    def drain(self):
        try:
            while True:
                kind, msg = self.lines.get_nowait()
                if kind == "log":
                    self.say(msg)
                    if msg and not msg[0].isspace() and self.started is not None:
                        self.step_text = msg.strip().rstrip(" .")  # a new step: show its name until it reports
                        self.bar["value"] = 0
                elif kind == "progress":
                    frac, self.step_text = msg
                    self.bar["value"] = frac * 1000
                else:
                    self.started = None
                    self.step_text = ""
                    self.status.set("")
                    self.bar["value"] = 0
                    for b in (self.start, self.adv, self.doc):
                        b.configure(state="normal")
                    if kind == "error":
                        self.say("ERROR: " + msg)
                        messagebox.showerror("Patcher", msg)
                    elif kind == "then":
                        self.root.after_idle(msg)
                    else:
                        messagebox.showinfo("Patcher", msg)
        except queue.Empty:
            pass
        if self.started is not None:
            # The clock keeps going while a step works, so a long step doesn't look frozen.
            sec = int(time.monotonic() - self.started)
            clock = f"{sec // 3600}:{sec // 60 % 60:02d}:{sec % 60:02d}"
            self.status.set(f"Working for {clock}" + (f"  ·  {self.step_text}" if self.step_text else ""))
        self.root.after(100, self.drain)

    # ---- run

    def go(self):
        if not self.game.get().strip():
            messagebox.showwarning("Patcher", "Choose the game's folder first.")
            return
        kw = dict(game=self.game.get().strip(), skip_audio=not self.sound.get(), skip_video=not self.video.get())
        try:
            _, loader = jp.find_game_root(kw["game"])
        except jp.PatcherError as e:
            messagebox.showerror("Patcher", str(e))
            return
        if self.dest.get() == "sd":
            card = self.card.get().strip()
            if not card:
                messagebox.showwarning("Patcher", "No SD card found. Put the Wii U's SD card in and press "
                                                  "Refresh, or choose Folder.")
                return
            kw.update(sd=card, install_emulator=self.emu.get(), autostart=self.auto.get())
            there = jp.game_folder_name(kw["game"], loader)
            if (Path(card) / jp.APP_REL / "swf" / there).exists():
                if not messagebox.askyesno("Patcher", f"{there} is already on the SD card. Delete it and "
                                                      "write the new one?"):
                    return
                kw["replace"] = True
            old = jp.older_copy(card, loader, there)
            kw["remove_older"] = bool(old) and messagebox.askyesno(
                "Patcher", f"{old.name} on the SD card looks like an older copy of this game, from before each "
                           f"game got its own folder (it'll now be {there}). Delete {old.name} to free the space?"
                           "\n\nSay No if it's a different game that uses the same loader.") if old else False
        else:
            kw["output"] = str(Path(self.output.get().strip() or Path.home()) / jp.game_folder_name(kw["game"], loader))
        args = jp.default_args(**kw)

        def done(out):
            if args.sd:
                return f"Done. {out.name} is on the SD card. Eject the card before taking it out."
            return f"Done. Copy {out} to the SD card as sd:/wiiu/apps/flashplayeremu/swf/{out.name}/"
        self.run_job(jp.run_patcher, args, done, stat=("patch", dict(
            loader=self.loader_kind(loader), fmod=int(self.sound.get()), criware=int(self.video.get()),
            target="sd_card" if args.sd else "folder",
            install_emulator=int(bool(args.sd and self.emu.get())), autostart=int(bool(args.sd and self.auto.get())))))

    # ---- Jackbox Doctor: bring what's on the card up to date

    def check_card(self):
        card = self.card.get().strip() or filedialog.askdirectory(title="The Wii U SD card (its top folder)")
        if card:
            self.run_job(doctor.look, card, then=self.doctor_window)

    def doctor_window(self, report):
        """What was found on the card, with a tick for each thing that can be done about it."""
        win = tk.Toplevel(self.root)
        win.title("Jackbox Doctor")
        win.transient(self.root)
        fixes = [fix for _, fix in report.fixes()]
        f = ttk.Frame(win, padding=12)
        f.pack(fill="both", expand=True)
        ttk.Label(f, text=f"This can be done for {report.sd}. Untick anything you don't want." if fixes else
                  f"On {report.sd}:" if any(item.waiting for item in report.items) else
                  f"There's nothing to fix on {report.sd}.").pack(anchor="w")
        found = ScrolledFrame(f)
        found.pack(fill="both", expand=True)

        def ticked(fix, box):
            fix.on = box.instate(["selected"])
            start.configure(state="normal" if any(x.on for x in fixes) else "disabled")

        def choose(item):
            game = filedialog.askdirectory(title=f"The original {item.name} (the folder that holds it)", parent=win)
            if game:
                try:
                    item.use_original(game)
                except jp.PatcherError as e:
                    messagebox.showerror("Patcher", str(e), parent=win)
                else:
                    win.destroy()
                    self.doctor_window(report)  # again, with that game's fix in it

        for item in report.items:
            ttk.Label(found.inner, text=item.title(), font=self.bold).pack(anchor="w", pady=(10, 0))
            for fix in item.fixes:
                # (No BooleanVar: Python may tidy those up on the worker's thread later, which Tk doesn't allow.)
                box = ttk.Checkbutton(found.inner, text=fix.text)
                box.configure(command=lambda x=fix, b=box: ticked(x, b))
                box.state(["!alternate", "selected" if fix.on else "!selected"])
                box.pack(anchor="w", padx=(12, 0))
            if item.waiting:
                ttk.Label(found.inner, text=doctor.WAITING, wraplength=560).pack(anchor="w", padx=(12, 0))
                ttk.Button(found.inner, text="Choose the original game…", command=lambda x=item: choose(x)).pack(
                    anchor="w", padx=(12, 0), pady=(2, 0))
            if item.note or not (item.fixes or item.waiting):
                ttk.Label(found.inner, text=item.note or "Nothing to fix.", wraplength=560, **GRAY).pack(
                    anchor="w", padx=(12, 0))
        if any(fix.what == "ogg" for fix in fixes):
            ttk.Label(f, text="Each .ogg file is deleted from the card once its MP3 is there: Flashplayer Emu can't "
                              "play .ogg files. Your original game isn't touched.", wraplength=560, **GRAY).pack(
                anchor="w", pady=(12, 0))

        def go():
            win.destroy()
            self.run_job(doctor.fix, report, lambda said: said,
                         stat=("advanced", dict(action="doctor", loader="none")))

        buttons = ttk.Frame(f)
        buttons.pack(anchor="e", pady=(12, 0))
        ttk.Button(buttons, text="Close", command=win.destroy).pack(side="left")
        start = ttk.Button(buttons, text="Fix", command=go)
        if fixes:
            start.pack(side="left", padx=(6, 0))
            start.configure(state="normal" if any(x.on for x in fixes) else "disabled")

    # ---- advanced: redo one part of a game patched before

    def advanced(self):
        if self.worker is not None and self.worker.is_alive():
            return
        win = tk.Toplevel(self.root)
        win.title("Advanced options")
        win.transient(self.root)
        f = ttk.Frame(win, padding=12)
        f.pack(fill="both", expand=True)
        ttk.Label(f, text="The first three redo one part of a game you patched before. You'll be asked where the "
                          "patched game folder is (e.g. on the SD card: wiiu/apps/flashplayeremu/swf/TJPPLoader).",
                  wraplength=480).pack(anchor="w", pady=(0, 10))
        choices = [
            ("Regenerate FMOD banks", "regen",
             "Rebuilds the list that tells the game which MP3 to play for each sound, and the loader's sound "
             "code, from the sounds already converted. Takes seconds and writes very little."),
            ("Patch FMOD only", "audio",
             "Converts all the FMOD sound banks to MP3s again (the old ones are deleted), then rebuilds the "
             "list."),
            ("Patch CRIWare only", "video",
             "Converts the CRIWARE .usm videos again, from the original game chosen in the main window "
             "(Game folder)."),
        ]
        for label, what, note in choices:
            ttk.Button(f, text=label, command=lambda w=what: (win.destroy(), self.redo(w))).pack(
                anchor="w", pady=(6, 0))
            ttk.Label(f, text=note, wraplength=480, **GRAY).pack(anchor="w", padx=(12, 0))
        ttk.Button(f, text="Pick game to autoboot", command=lambda: (win.destroy(), self.autoboot_dialog())).pack(
            anchor="w", pady=(6, 0))
        ttk.Label(f, text="Chooses which game on the SD card Flashplayer Emu starts straight away, and gives it "
                          "that game's name and icon on the Wii U Menu.", wraplength=480, **GRAY).pack(
            anchor="w", padx=(12, 0))
        ttk.Button(f, text="Install prerequisites", command=lambda: (win.destroy(), self.install_dialog())).pack(
            anchor="w", pady=(6, 0))
        ttk.Label(f, text="Checks for vgmstream, ffmpeg, Java and WannaCRI, and helps install what's missing.",
                  wraplength=480, **GRAY).pack(anchor="w", padx=(12, 0))
        share = tk.BooleanVar(value=analytics.enabled())
        ttk.Checkbutton(f, text="Share anonymous usage stats", variable=share,
                        command=lambda: analytics.set_enabled(share.get())).pack(anchor="w", pady=(10, 0))
        ttk.Label(f, text="Which game was patched, the options used, how long it took and whether it worked. "
                          "Never file names, your name, or anything from the game or SD card.",
                  wraplength=480, **GRAY).pack(anchor="w", padx=(12, 0))
        ttk.Button(f, text="Close", command=win.destroy).pack(anchor="e", pady=(12, 0))

    # ---- autoboot

    def autoboot_dialog(self):
        import wuhb_brand
        card = self.card.get().strip()
        if not card or not (Path(card) / jp.APP_REL / "swf").is_dir():
            card = filedialog.askdirectory(title="The Wii U SD card (its top folder)")
            if not card:
                return
        swf = Path(card) / jp.APP_REL / "swf"
        games = jp.card_games(card)
        if not swf.is_dir() or not games:
            messagebox.showerror("Patcher", f"No games found in {jp.APP_REL.as_posix()}/swf on {card}.")
            return
        now = jp.autostart_game(card)
        win = tk.Toplevel(self.root)
        win.title("Pick game to autoboot")
        win.transient(self.root)
        f = ttk.Frame(win, padding=12)
        f.pack(fill="both", expand=True)
        ttk.Label(f, text=f"Games on {card}:").pack(anchor="w")
        names = [None] + games
        box = tk.Listbox(f, height=min(12, len(names)), width=60, exportselection=False)
        box.insert("end", "None (show Flashplayer Emu's menu of games)")
        for g in games:
            label, _ = wuhb_brand.saved_identity(swf / g)
            box.insert("end", g + (f"  ({label})" if label else "") + ("   - starts now" if g == now else ""))
        box.selection_set(names.index(now) if now in names else 0)
        box.pack(fill="both", expand=True, pady=(4, 0))
        ttk.Label(f, text="Flashplayer Emu takes the game's name and icon on the Wii U Menu (the banner stays "
                          "its own); restart the console to see them. Hold B while it opens for the menu.",
                  wraplength=480, **GRAY).pack(anchor="w", pady=(8, 0))

        def use():
            sel = box.curselection()
            game = names[sel[0]] if sel else None
            original = None
            if game:
                label, icon = wuhb_brand.saved_identity(swf / game)
                if not (label and icon) and messagebox.askyesno(
                        "Patcher", f"The name and icon of {game} weren't saved when it was patched. Choose the "
                                   "original game (the .app or the game's folder) to take them from?", parent=win):
                    original = (self.choose_app("The original game's .app") if sys.platform == "darwin"
                                else filedialog.askdirectory(title="The original game's folder", parent=win))
            win.destroy()
            self.run_job(lambda a: jp.set_autoboot(*a) or Path(card), (card, game, original),
                         lambda out: "Done. Eject the card before taking it out, and restart the console to "
                                     "see the new name and icon.",
                         stat=("advanced", dict(action="autoboot",
                                                loader=jp.folder_loader(swf / game) or "other" if game else "none",
                                                took_original=int(bool(original)))))

        buttons = ttk.Frame(f)
        buttons.pack(anchor="e", pady=(12, 0))
        ttk.Button(buttons, text="Cancel", command=win.destroy).pack(side="left")
        ttk.Button(buttons, text="Use this", command=use).pack(side="left", padx=(6, 0))

    # ---- prerequisites

    def first_check(self):
        if not analytics.asked():
            analytics.set_enabled(messagebox.askyesno(
                "Patcher", "Share anonymous usage stats to help improve the patcher?\n\n"
                           "Only things like which game was patched, how long it took, and whether it worked "
                           "(never file names, your name, or anything from the game or SD card). "
                           "You can change this any time in Advanced options.", parent=self.root))
        if not prereqs.offer_declined() and prereqs.missing():
            self.install_dialog(first=True)

    def install_dialog(self, first=False):
        miss = prereqs.missing()
        win = tk.Toplevel(self.root)
        win.title("Install prerequisites")
        win.transient(self.root)
        f = ttk.Frame(win, padding=12)
        f.pack(fill="both", expand=True)
        if not miss:
            ttk.Label(f, text="Everything the patcher needs is installed.").pack(anchor="w")
            ttk.Button(f, text="Close", command=win.destroy).pack(anchor="e", pady=(12, 0))
            return
        ttk.Label(f, text="The patcher needs these, and they aren't installed yet:").pack(anchor="w")
        for _, what in miss:
            ttk.Label(f, text="•  " + what).pack(anchor="w", padx=(12, 0))
        keys = [k for k, _ in miss]
        tools = [k for k in keys if k != "java"]
        notes = []
        if prereqs.is_mac():
            if any(k in tools for k in ("ffmpeg", "vgmstream")):
                notes.append("vgmstream and ffmpeg are installed with Homebrew"
                             + ("." if prereqs.brew() else ", which isn't on this Mac yet, so it's installed "
                                "first (it asks for your Mac password)."))
                if prereqs.is_intel_mac():
                    notes.append("This is an Intel Mac. Homebrew no longer has ready-made programs for Intel "
                                 "Macs, so it builds them from source: expect this to take much longer, often "
                                 "an hour or more.")
            if tools:
                notes.append("Install opens a Terminal window that does it; leave it open until it says it "
                             "has finished.")
            if "java" in keys:
                notes.append("Java: install Eclipse Temurin from the Adoptium website (the button opens the "
                             "right page for this Mac). Download the JDK .pkg, open it and follow the steps.")
        else:
            notes.append("Install these yourself:")
            notes += ["  " + step for step in prereqs.manual_steps(keys)]
        for n in notes:
            ttk.Label(f, text=n, wraplength=500, **GRAY).pack(anchor="w", pady=(8, 0))
        if first:
            ttk.Label(f, text="Not now? Advanced options > Install prerequisites brings this back.",
                      wraplength=500, **GRAY).pack(anchor="w", pady=(8, 0))

        buttons = ttk.Frame(f)
        buttons.pack(anchor="e", pady=(14, 0))

        def not_now():
            if first:
                prereqs.remember_declined()
            win.destroy()

        def check_again():
            win.destroy()
            self.install_dialog()

        def install():
            if tools and not prereqs.start_mac_install(tools):
                messagebox.showerror("Patcher", "Couldn't open Terminal to install them.", parent=win)
                return
            if "java" in keys:
                prereqs.open_java_page()
            prereqs.remember_declined(False)
            messagebox.showinfo("Patcher", ("A Terminal window is installing them. " if tools else "")
                                + ("The Adoptium page is open in your browser for Java. " if "java" in keys else "")
                                + "When that's done, press Check again.", parent=win)

        ttk.Button(buttons, text="Not now", command=not_now).pack(side="left")
        ttk.Button(buttons, text="Check again", command=check_again).pack(side="left", padx=6)
        if prereqs.is_mac():
            ttk.Button(buttons, text="Install", command=install).pack(side="left")
        elif "java" in keys:
            ttk.Button(buttons, text="Open the Java page", command=prereqs.open_java_page).pack(side="left")
        win.protocol("WM_DELETE_WINDOW", not_now)

    def redo(self, what):
        game = self.game.get().strip()
        if what == "video" and not game:
            messagebox.showwarning("Patcher", "Choose the original game in Game folder first: the videos are "
                                              "converted from it.")
            return
        start = self.card.get().strip()
        start = Path(start) / jp.APP_REL / "swf" if start else Path.home()
        folder = filedialog.askdirectory(title="The patched game folder (e.g. swf/TJPPLoader)",
                                         initialdir=str(start) if start.is_dir() else str(Path.home()))
        if not folder:
            return
        try:
            out, loader = jp.find_patched(folder)
            if what != "video" and jp.original_loader(out, loader) is None:
                # Patched by hand: its loader can only be patched again from the original game's.
                game = self.original_game(out, loader, game)
                if not game:
                    return
        except jp.PatcherError as e:
            messagebox.showerror("Patcher", str(e))
            return
        args = jp.default_args(patched=folder, game=game or None)
        fn = {"regen": jp.regenerate_index, "audio": jp.redo_audio, "video": jp.redo_video}[what]
        card = self.card.get().strip()  # (read here: the job runs on a thread of its own)
        self.run_job(fn, args, lambda out: f"Done. {out.name} is updated."
                     + (" Eject the card before taking it out." if card and str(out).startswith(card) else ""),
                     stat=("advanced", dict(action={"regen": "regenerate_fmod", "audio": "patch_fmod_only",
                                                    "video": "patch_criware_only"}[what],
                                            loader=jp.folder_loader(folder) or "other")))

    def original_game(self, out, loader, game):
        """The original of a game patched by hand: the one in the main window if it's the same game, or one the
        person chooses now. None if they'd rather not."""
        if game:
            try:
                if jp.original_loader(out, loader, game) is not None:
                    return game
            except jp.PatcherError:
                pass  # another game is chosen there
        if not messagebox.askokcancel(
                "Patcher", f"{out.name} was patched by hand (there's no {loader}.swf.orig in it), so its loader has "
                           "to be patched again from the original game.\n\nChoose the original game's folder next. "
                           "In Steam: right-click the game > Manage > Browse local files."):
            return None
        game = filedialog.askdirectory(title="The original game's folder")
        if not game:
            return None
        jp.original_loader(out, loader, game)  # the wrong game: the caller shows why
        return game

    @staticmethod
    def loader_kind(name):
        """The loader's name for the stats, only if it's a known Jackbox one (never a folder name of yours)."""
        return name if jp.JACKBOX_FOLDER.match(name or "") else "other"

    def run_job(self, fn, args, done_msg=None, stat=None, then=None):
        """fn(args) on a thread of its own; then done_msg(what it returned) in a pop-up, or then(what it returned)."""
        if self.worker is not None and self.worker.is_alive():
            messagebox.showwarning("Patcher", "It's still busy with something else. Try again when that's done.")
            return
        for b in (self.start, self.adv, self.doc):
            b.configure(state="disabled")
        self.text.configure(state="normal")
        self.text.delete("1.0", "end")
        self.text.configure(state="disabled")
        jp.LOG_SINK = lambda m: self.lines.put(("log", m))
        jp.PROGRESS_SINK = lambda frac, text: self.lines.put(("progress", (frac, text)))
        self.started = time.monotonic()
        self.step_text = ""
        self.bar["value"] = 0

        def work():
            t0 = time.monotonic()
            if stat:
                analytics.event(stat[0] + "_start", **stat[1])
            problem = None
            try:
                got = fn(args)
                last = ("then", lambda: then(got)) if then else ("done", done_msg(got))
            except jp.PatcherError as e:
                problem = str(e)
            except Exception as e:  # noqa: BLE001
                problem = f"Something went wrong: {e!r}"
            if stat:
                analytics.event(stat[0] + "_finish", **stat[1], seconds=int(time.monotonic() - t0),
                                result="ok" if problem is None else "error",
                                problem=None if problem is None else analytics.problem_kind(problem))
            self.lines.put(last if problem is None else ("error", problem))

        self.worker = threading.Thread(target=work, daemon=True)
        self.worker.start()


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()


if __name__ == "__main__":
    main()
