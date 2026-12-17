#!/usr/bin/env python3
"""FIX 台账：把我们带进 vendor 代码里的每一处改动登记成稳定 ID，供增量拆分成独立提交。

用法：
  python3 tools/fix-ledger.py --write    # 重新生成 docs/fix-ledger.json 与 docs/FIX-LEDGER.md
  python3 tools/fix-ledger.py --check    # CI 用：源码里的标记与台账不一致就退出 1
  python3 tools/fix-ledger.py --stat     # 只看按模块/类别的统计

设计要点：
  * ID 由 (相对路径 + 标记正文归一化) 的 sha1 前 8 位生成，**行号漂移不影响 ID**。
  * 因此台账可以跨重构保持稳定，diff 只在真正新增/删除标记时变化。
"""
import argparse, hashlib, json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCAN_DIRS = ["src/mwv207-umd", "src/kernel-6.6", "src/xddx-mwv207", "tests", "tools"]
SUFFIX = (".c", ".h", ".py", ".sh", ".inc", ".cpp", ".build")
MARK = re.compile(r"FIX\(jm9100-oss\)")

# 类别启发式：命中靠前的规则
CATEGORIES = [
    ("hang",      ("hang", "timeout", "tdr", "stall", "deadlock", "死锁", "卡死", "自旋",
                   "reclaim", "reset", "复位", "超时", "挂死")),
    ("memory",    ("leak", "mem", "bo_", "alloc", "gtt", "vram", "ttm", "dma32", "unref",
                   "free", "泄漏", "显存", "映射", "释放", "回收", "页")),
    ("capability",("pipe_cap", "cap_", "_cap", "capacity", "max_", "上限", "能力", "支持")),
    ("format",    ("format", "swizzle", "tile", "stride", "对齐", "通道", "bgr", "rgba",
                   "p010", "10bit", "10-bit", "像素", "色彩", "平面", "格式")),
    ("sync",      ("fence", "sync", "reloc", "submit", "vblank", "flip", "seqno",
                   "序列号", "同步", "刷新", "命令流")),
    ("perf",      ("perf", "cache", "fast", "优化", "批量", "吞吐")),
    ("quirk",     ("quirk", "workaround", "vendor", "厂商", "bug", "wa_", "errata", "特殊")),
]
# 关键词都没命中时，退到模块默认类别（比 "other" 有信息量）
FALLBACK = {"umd/nir": "compiler", "umd/video-codec": "codec",
            "umd/winsys": "submit", "x11-ddx": "display"}

def categorize(text: str, module: str) -> str:
    low = text.lower()
    for name, keys in CATEGORIES:
        for k in keys:
            if k in low:
                return name
    return FALLBACK.get(module, "other")

def module_of(path: str) -> str:
    p = path.split("/")
    if path.startswith("src/mwv207-umd/drivers/mwv207/nir"):
        return "umd/nir"
    if path.startswith("src/mwv207-umd/drivers/mwv207/video-codec"):
        return "umd/video-codec"
    if path.startswith("src/mwv207-umd/drivers/mwv207"):
        return "umd/gallium"
    if path.startswith("src/mwv207-umd/winsys"):
        return "umd/winsys"
    if path.startswith("src/kernel-6.6"):
        return "kmd"
    if path.startswith("src/xddx-mwv207"):
        return "x11-ddx"
    return "/".join(p[:2])

def _clean(s: str) -> str:
    s = re.sub(r"^\s*(//|/\*|\*+)\s?", "", s)
    return s.replace("*/", "").strip()


def extract_text(lines, i: int) -> str:
    """取标记所在行(1-based i)之后的正文，并把紧邻的注释续行接上，最多 240 字符。"""
    after = MARK.split(lines[i - 1], 1)[1]
    parts = [_clean(after)]
    j = i
    while j < len(lines) and len(" ".join(p for p in parts if p)) < 240:
        nxt = lines[j]
        st = nxt.strip()
        if MARK.search(nxt):
            break
        if not st or not (st.startswith("//") or st.startswith("*")
                          or st.startswith("/*") or st.startswith("*/")):
            break
        parts.append(_clean(nxt))
        if "*/" in nxt:
            break
        j += 1
    return re.sub(r"\s+", " ", " ".join(p for p in parts if p)).strip()


def scan():
    out = []
    for d in SCAN_DIRS:
        base = os.path.join(ROOT, d)
        for dp, _, fns in os.walk(base):
            if "/.git" in dp:
                continue
            for fn in fns:
                if not fn.endswith(SUFFIX):
                    continue
                p = os.path.join(dp, fn)
                try:
                    lines = open(p, encoding="utf-8", errors="replace").read().splitlines()
                except OSError:
                    continue
                for i, line in enumerate(lines, 1):
                    if MARK.search(line):
                        rel = os.path.relpath(p, ROOT)
                        text = extract_text(lines, i)
                        key = hashlib.sha1((rel + "\0" + re.sub(r"\s+", " ", text)).encode()).hexdigest()[:8]
                        out.append({
                            "id": "FIX-" + key,
                            "path": rel,
                            "line": i,
                            "module": module_of(rel),
                            "category": categorize(text, module_of(rel)),
                            "text": text[:240],
                        })
    out.sort(key=lambda x: (x["path"], x["line"]))
    return out

def render_md(items):
    by_mod, by_cat = {}, {}
    for it in items:
        by_mod.setdefault(it["module"], []).append(it)
        by_cat[it["category"]] = by_cat.get(it["category"], 0) + 1
    lines = ["# FIX 台账（我们带进 vendor 代码的改动登记）", "",
             f"共 **{len(items)}** 处 `FIX(jm9100-oss)` 标记。ID 由「相对路径+正文」哈希得出，行号漂移不改 ID。",
             "", "## 按模块", "", "| 模块 | 处数 |", "|---|---:|"]
    for m in sorted(by_mod, key=lambda k: -len(by_mod[k])):
        lines.append(f"| `{m}` | {len(by_mod[m])} |")
    lines += ["", "## 按类别", "", "| 类别 | 处数 |", "|---|---:|"]
    for c in sorted(by_cat, key=lambda k: -by_cat[k]):
        lines.append(f"| {c} | {by_cat[c]} |")
    lines += ["", "## 明细", "", "| ID | 模块 | 位置 | 类别 | 摘要 |", "|---|---|---|---|---|"]
    for it in items:
        t = it["text"].replace("|", "\\|")
        lines.append(f"| `{it['id']}` | {it['module']} | `{it['path']}:{it['line']}` | {it['category']} | {t} |")
    return "\n".join(lines) + "\n"

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--stat", action="store_true")
    a = ap.parse_args()
    items = scan()
    js = os.path.join(ROOT, "docs/fix-ledger.json")
    md = os.path.join(ROOT, "docs/FIX-LEDGER.md")
    if a.stat or not (a.write or a.check):
        by = {}
        for it in items:
            by[it["module"]] = by.get(it["module"], 0) + 1
        for m in sorted(by, key=lambda k: -by[k]):
            print(f"{by[m]:4d}  {m}")
        print(f"{len(items):4d}  合计")
        return 0
    if a.check:
        if not os.path.exists(js):
            print("[FAIL] 缺 docs/fix-ledger.json，先跑 --write", file=sys.stderr); return 1
        old = json.load(open(js))
        old_ids = {x["id"] for x in old}
        new_ids = {x["id"] for x in items}
        added, gone = sorted(new_ids - old_ids), sorted(old_ids - new_ids)
        if added or gone:
            print(f"[FAIL] 台账过期：新增 {len(added)} 处，消失 {len(gone)} 处", file=sys.stderr)
            for i in (added + gone)[:20]:
                print(f"   {i}", file=sys.stderr)
            print("   修复：python3 tools/fix-ledger.py --write", file=sys.stderr)
            return 1
        print(f"[ OK ] FIX 台账与源码一致（{len(items)} 处）")
        return 0
    os.makedirs(os.path.dirname(js), exist_ok=True)
    json.dump(items, open(js, "w"), ensure_ascii=False, indent=1)
    open(md, "w").write(render_md(items))
    print(f"[ OK ] 已写 {os.path.relpath(js, ROOT)} 与 docs/FIX-LEDGER.md（{len(items)} 处）")
    return 0

if __name__ == "__main__":
    sys.exit(main())
