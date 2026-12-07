#!/usr/bin/env python3
"""Ghi lại LOẠI ô nhập mỗi khi focus đổi, qua hệ thống trợ năng (AT-SPI).

Mục đích: tìm quy tắc phân loại "ô gõ không nháp an toàn" (input/textarea) và
"ô soạn thảo nâng cao" (contenteditable: ChatGPT, YouTube…) cho engine.

Chỉ ghi: ứng dụng, vai trò (role), thẻ HTML, thuộc tính trợ năng, trạng thái và tên
miền trang. KHÔNG ghi nội dung chữ trong ô.

Chạy:  python3 tools/a11y_focus_probe.py [số_giây]   (mặc định 180)
"""

import sys
import time
from urllib.parse import urlparse

import gi

gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib  # noqa: E402

SAFE_ATTRS = ("tag", "xml-roles", "display", "text-input-type", "autocomplete", "class", "id")


def domain_of(obj):
    """Tên miền của trang chứa ô (không ghi đường dẫn đầy đủ)."""
    try:
        o = obj
        for _ in range(60):
            if o is None:
                return ""
            if o.get_role() == Atspi.Role.DOCUMENT_WEB:
                url = o.get_document_attribute_value("DocURL") or ""
                return urlparse(url).netloc
            o = o.get_parent()
    except Exception:
        pass
    return ""


def describe(obj):
    st = obj.get_state_set()
    flags = [name for name, s in (("editable", Atspi.StateType.EDITABLE),
                                  ("multi_line", Atspi.StateType.MULTI_LINE),
                                  ("single_line", Atspi.StateType.SINGLE_LINE),
                                  ("focused", Atspi.StateType.FOCUSED)) if st.contains(s)]
    attrs = obj.get_attributes() or {}
    keep = {k: (v[:40] if k in ("class", "id") else v) for k, v in attrs.items() if k in SAFE_ATTRS}
    parent = obj.get_parent()
    ptag = (parent.get_attributes() or {}).get("tag", "") if parent else ""
    app = obj.get_application().get_name() if obj.get_application() else "?"
    return (f"{time.strftime('%H:%M:%S')} app={app} role={obj.get_role_name()} "
            f"flags={','.join(flags)} attrs={keep} parent_tag={ptag} site={domain_of(obj)}")


def on_event(ev):
    try:
        if ev.detail1 != 1:
            return
        obj = ev.source
        if not obj.get_state_set().contains(Atspi.StateType.EDITABLE):
            return
        print(describe(obj), flush=True)
    except Exception as e:  # đối tượng có thể biến mất giữa chừng
        print("lỗi:", e, flush=True)


def main():
    seconds = int(sys.argv[1]) if len(sys.argv) > 1 else 180
    listener = Atspi.EventListener.new(on_event)
    listener.register("object:state-changed:focused")
    print(f"Đang nghe {seconds}s. Click lần lượt vào các ô cần phân loại…", flush=True)
    GLib.timeout_add_seconds(seconds, lambda: Atspi.event_quit() or False)
    Atspi.event_main()


if __name__ == "__main__":
    main()
