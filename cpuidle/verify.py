#!/usr/bin/env python3
"""Check a decompiled merged DTS: each CPU's cpu-idle-states phandle must
point at the expected idle-state node, the states must carry stock's values,
and (for the full variant) the MCT node must be there.

usage: verify.py MERGED.dts [--mct]
"""
import re
import sys

EXPECT_STATE = {  # cpu node -> idle-state node name
    "cpu@0": "cpu-hayes-sleep", "cpu@100": "cpu-hayes-sleep",
    "cpu@200": "cpu-hayes-sleep", "cpu@300": "cpu-hayes-sleep",
    "cpu@400": "cpu-hunter-sleep", "cpu@500": "cpu-hunter-sleep",
    "cpu@600": "cpu-hunter-sleep", "cpu@700": "cpu-hunterelp-sleep",
}
EXPECT_VALUES = {  # entry, exit, min residency (us), from stock's DTB
    "cpu-hayes-sleep": (70, 160, 2000),
    "cpu-hunter-sleep": (150, 190, 2500),
    "cpu-hunterelp-sleep": (235, 220, 3500),
}


def nodes(text):
    """Yield (name, body) for every node, innermost bodies included."""
    for m in re.finditer(r"(?:[\w,]+:\s*)?([\w@,.-]+)\s*\{", text):
        depth, i = 1, m.end()
        while depth:
            c = text[i]
            depth += c == "{"
            depth -= c == "}"
            i += 1
        yield m.group(1), text[m.end():i - 1]


def own_props(body):
    """Properties of a node, without those of its children."""
    flat, depth = [], 0
    for c in body:
        depth += c == "{"
        if depth == 0:
            flat.append(c)
        depth -= c == "}"
    return "".join(flat)


def cell(props, name):
    m = re.search(rf"\b{re.escape(name)} = <(0x[0-9a-f]+)>;", props)
    return int(m.group(1), 16) if m else None


def main():
    text = open(sys.argv[1]).read()
    want_mct = "--mct" in sys.argv
    ok = True
    by_phandle, states, cpus = {}, {}, {}
    for name, body in nodes(text):
        props = own_props(body)
        ph = cell(props, "phandle")
        if ph is not None:
            by_phandle[ph] = name
        if name in EXPECT_VALUES:
            states[name] = props
        if name in EXPECT_STATE and 'device_type = "cpu"' in props:
            cpus[name] = props
    for st, (en, ex, res) in EXPECT_VALUES.items():
        p = states.get(st)
        if p is None:
            print(f"FAIL {st}: missing"); ok = False; continue
        got = (cell(p, "entry-latency-us"), cell(p, "exit-latency-us"), cell(p, "min-residency-us"))
        param = cell(p, "arm,psci-suspend-param")
        lts = "local-timer-stop;" in p
        good = got == (en, ex, res) and param == 0x10000 and lts and 'compatible = "arm,idle-state"' in p
        print(f"{'ok  ' if good else 'FAIL'} {st}: entry/exit/residency {got}, psci param {param:#x}, local-timer-stop {lts}")
        ok &= good
    for cpu, st in EXPECT_STATE.items():
        p = cpus.get(cpu)
        ph = cell(p, "cpu-idle-states") if p else None
        target = by_phandle.get(ph)
        good = target == st
        print(f"{'ok  ' if good else 'FAIL'} {cpu}: cpu-idle-states <{ph:#x}> -> {target}" if ph is not None
              else f"FAIL {cpu}: no cpu-idle-states")
        ok &= good
    if re.search(r'entry-method = "psci";', text) is None:
        print("FAIL idle-states: no entry-method"); ok = False
    mct = re.search(r"timer@10050000 \{(.*?)\n\t\t\};", text, re.S)
    if want_mct:
        good = bool(mct) and '"samsung,exynos4210-mct"' in mct.group(1) and "0x2f2 0x04" in mct.group(1) \
            and "0x2fd 0x04" in mct.group(1)
        print(f"{'ok  ' if good else 'FAIL'} MCT node at 0x10050000, SPI 754 (0x2f2) .. 765 (0x2fd)")
        ok &= good
    else:
        print(f"{'ok  ' if not mct else 'FAIL'} no MCT node (c1 variant)")
        ok &= not mct
    print("RESULT:", "all checks passed" if ok else "FAILED")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
