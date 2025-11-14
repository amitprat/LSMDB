"""Simple Python GUI HTTP client for the LSM engine.

Talks to the HTTP server exposed by HttpServerApp (LSMHttpServer).
- Uses Tkinter for the GUI
- Uses requests for HTTP calls
- Displays list/get-style results in a tabular Treeview
- Shows time taken for each API call

This is intentionally self-contained and easy to extend.
"""

import json
import time
import threading
from dataclasses import dataclass
from typing import Any, Dict, List, Optional

import tkinter as tk
from tkinter import ttk, messagebox

import requests


@dataclass
class ApiCallResult:
    endpoint: str
    method: str
    status_code: int
    duration_ms: float
    ok: bool
    error: Optional[str]
    payload_preview: str


class LSMHttpClientGUI:
    def __init__(self, master: tk.Tk) -> None:
        self.master = master
        self.master.title("LSM Engine HTTP Client")
        self.master.geometry("900x600")

        # Default server config
        self.base_url_var = tk.StringVar(value="http://localhost:8080/v1/lsmdb")

        # Current table data
        self.current_rows: List[Dict[str, Any]] = []

        self._build_layout()

    # ---------- UI construction ----------

    def _build_layout(self) -> None:
        top_frame = ttk.Frame(self.master)
        top_frame.pack(side=tk.TOP, fill=tk.X, padx=8, pady=4)

        ttk.Label(top_frame, text="Base URL:").pack(side=tk.LEFT)
        ttk.Entry(top_frame, textvariable=self.base_url_var, width=50).pack(side=tk.LEFT, padx=4)

        ttk.Button(top_frame, text="Health", command=self.on_health).pack(side=tk.LEFT, padx=2)
        ttk.Button(top_frame, text="Put KV", command=self.on_put_kv).pack(side=tk.LEFT, padx=2)
        ttk.Button(top_frame, text="Get KV", command=self.on_get_kv).pack(side=tk.LEFT, padx=2)

        # Status bar for last call
        self.status_var = tk.StringVar(value="Ready")
        status_label = ttk.Label(self.master, textvariable=self.status_var, anchor="w")
        status_label.pack(side=tk.BOTTOM, fill=tk.X, padx=4, pady=2)

        # Middle: controls for KV
        kv_frame = ttk.LabelFrame(self.master, text="Key/Value")
        kv_frame.pack(side=tk.TOP, fill=tk.X, padx=8, pady=4)

        ttk.Label(kv_frame, text="Key:").grid(row=0, column=0, sticky="w", padx=4, pady=2)
        self.key_var = tk.StringVar(value="k1")
        ttk.Entry(kv_frame, textvariable=self.key_var, width=30).grid(row=0, column=1, padx=4, pady=2)

        ttk.Label(kv_frame, text="Value (for Put):").grid(row=1, column=0, sticky="w", padx=4, pady=2)
        self.value_var = tk.StringVar(value="v1")
        ttk.Entry(kv_frame, textvariable=self.value_var, width=50).grid(row=1, column=1, padx=4, pady=2)

        # Center: result table
        table_frame = ttk.Frame(self.master)
        table_frame.pack(side=tk.TOP, fill=tk.BOTH, expand=True, padx=8, pady=4)

        self.tree = ttk.Treeview(table_frame, columns=("key", "value"), show="headings")
        self.tree.heading("key", text="Key")
        self.tree.heading("value", text="Value")
        self.tree.column("key", width=200, anchor="w")
        self.tree.column("value", width=500, anchor="w")
        self.tree.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)

        scrollbar = ttk.Scrollbar(table_frame, orient="vertical", command=self.tree.yview)
        scrollbar.pack(side=tk.RIGHT, fill=tk.Y)
        self.tree.configure(yscroll=scrollbar.set)

    # ---------- Helper HTTP methods ----------

    def _call_api(self, method: str, path: str, *, params: Dict[str, Any] | None = None,
                  json_body: Any | None = None) -> ApiCallResult:
        url = self.base_url_var.get().rstrip("/") + path
        start = time.perf_counter()
        try:
            resp = requests.request(method, url, params=params, json=json_body, timeout=5.0)
            duration_ms = (time.perf_counter() - start) * 1000.0
            ok = 200 <= resp.status_code < 300
            try:
                data = resp.json()
                preview = json.dumps(data, indent=2)[:500]
            except Exception:
                preview = resp.text[:500]
            return ApiCallResult(
                endpoint=url,
                method=method,
                status_code=resp.status_code,
                duration_ms=duration_ms,
                ok=ok,
                error=None if ok else preview,
                payload_preview=preview,
            )
        except Exception as e:  # network / parse error
            duration_ms = (time.perf_counter() - start) * 1000.0
            return ApiCallResult(
                endpoint=url,
                method=method,
                status_code=0,
                duration_ms=duration_ms,
                ok=False,
                error=str(e),
                payload_preview="",
            )

    def _update_status_from_result(self, result: ApiCallResult) -> None:
        status_txt = f"{result.method} {result.endpoint} -> {result.status_code} in {result.duration_ms:.2f} ms"
        if not result.ok:
            status_txt += f" [ERROR: {result.error}]"
        self.status_var.set(status_txt)

    # ---------- Handlers ----------

    def on_health(self) -> None:
        def worker():
            result = self._call_api("GET", "/health")
            self.master.after(0, lambda: self._update_status_from_result(result))
            if not result.ok:
                self.master.after(0,
                                  lambda: messagebox.showerror("Health check failed", result.error or "Unknown error"))

        threading.Thread(target=worker, daemon=True).start()

    def on_put_kv(self) -> None:
        key = self.key_var.get().strip()
        value = self.value_var.get()
        if not key:
            messagebox.showwarning("Validation", "Key must not be empty")
            return

        def worker():
            payload = {"key": key, "value": value}
            result = self._call_api("POST", "/kv", json_body=payload)
            self.master.after(0, lambda: self._update_status_from_result(result))
            if not result.ok:
                self.master.after(0, lambda: messagebox.showerror("Put KV failed", result.error or "Unknown error"))

        threading.Thread(target=worker, daemon=True).start()

    def on_get_kv(self) -> None:
        key = self.key_var.get().strip()
        if not key:
            messagebox.showwarning("Validation", "Key must not be empty")
            return

        def worker():
            result = self._call_api("GET", "/kv", params={"key": key})

            def ui_update():
                self._update_status_from_result(result)
                # Clear table and populate if OK
                for item in self.tree.get_children():
                    self.tree.delete(item)
                if result.ok:
                    try:
                        data = json.loads(result.payload_preview)
                    except Exception:
                        data = None
                    if isinstance(data, dict) and "value" in data:
                        self.tree.insert("", tk.END, values=(key, str(data["value"])))

            self.master.after(0, ui_update)

        threading.Thread(target=worker, daemon=True).start()


def main() -> None:
    root = tk.Tk()
    app = LSMHttpClientGUI(root)
    root.mainloop()


if __name__ == "__main__":
    main()
