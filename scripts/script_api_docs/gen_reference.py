#!/usr/bin/env python3
"""Build the website's Engine API reference from the registry dump.

    scripts/script_api_docs/gen_reference.py [--registry R] [--docs D] [--check]

Writes, into the website checkout's HorizonEngineDocs/ (or the copy --docs names):

  scripting-reference.html   one page: calling conventions, every event a class
                             or script can handle, and one section per submodule
                             (Engine::<Module>::<Submodule>) with every row: its
                             C++ name, its Lua/Python call (and the handle member
                             it is), its HorizonCode node, pins, action/query and
                             the editor's own description (HcNodeDocs, carried in
                             registry.json)
  horizoncode-nodes.html     only the block between the GEN markers in
                             #engine-call: the submodule catalogue, counted from
                             the registry instead of by hand
  scripting-api.html         only the block between the GEN markers in #api:
                             the table of modules and submodules
  scripting.html             only the block between the GEN markers in #api:
                             the list of Engine.<Module>.<Submodule> paths
  every other page           a sidebar link to the reference, and the pager
                             chain Scripting API -> Engine API -> HorizonCode
                             Nodes (inserted once, then left alone)

Hand-written content lives next to this file in overlay/ and is merged, never
overwritten: sections/conventions.html, events.json (every event, who hears it,
the handler), notes/<Module>.json (per row id: note, perm, script_sig,
script_returns, examples) and groups/<Module.Submodule>.html (a submodule's
intro). Regenerate after every registry change (dump_engine_api.sh first), then
run the website's build_docs_index.py and scripts/build_docs_bundle.py.

Held to the dump on every run, so the page cannot quietly drift from the engine:
a note or intro for a row/submodule the registry does not have, and an engine
event events.json does not describe (or describes but the engine lacks), stop the
run. --check exits non-zero if a written file would change.
"""
from __future__ import annotations

import argparse
import html
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
OVERLAY = HERE / "overlay"
PAGE = "scripting-reference.html"


def find_docs_dir() -> Path:
    for base in [REPO, *REPO.parents]:
        cand = base.parent / "Website" / "HorizonEngineDocs"
        if cand.is_dir():
            return cand
    return REPO.parent / "Website" / "HorizonEngineDocs"


# Page order of the modules (the module tree, docs/engine-api-inventory/README.md).
# A module the list does not know is appended and reported.
MODULES = ["Core", "World", "Content", "Physics", "Animation", "Gameplay", "Rendering",
           "Audio", "Input", "UI", "Net", "Storage", "Platform", "Settings", "Localization", "Scripting"]

TYPE_NAME = {"Float": "float", "Double": "double", "Int": "int", "Bool": "bool",
             "String": "string", "Vec2": "Vec2", "Vec3": "Vec3", "Vec4": "Vec4",
             "Color": "Color", "Ref": "ref", "Enum": "enum", "Struct": "struct",
             "Transform": "transform"}


def esc(s: str) -> str:
    return html.escape(s, quote=False)


def slug(fid: str) -> str:
    """Anchor of a row or submodule: World.Transform.forward -> World-Transform-forward."""
    return fid.replace(".", "-")


def type_of(p: dict) -> str:
    """The pin's type as a reader knows it: the handle, enum, struct or asset kind
    its typeName names, else the plain pin type."""
    tn = p.get("typeName", "")
    if tn.startswith("handle:"):
        t = tn[len("handle:"):]
    elif tn.startswith("asset:"):
        t = tn[len("asset:"):] + "Asset"
    elif tn == "audiobus":
        t = "AudioBus"
    elif tn.startswith("engine:"):
        t = tn[len("engine:"):].rsplit(".", 1)[-1]
    elif tn:
        t = tn.rsplit("/", 1)[-1]
    else:
        t = TYPE_NAME.get(p["type"], p["type"].lower())
    return t + ("[]" if p["array"] else "")


def pin(p: dict) -> str:
    return f"{p['name']}: {type_of(p)}"


def fn_of(f: dict) -> str:
    return f["id"].rsplit(".", 1)[1]


def module_of(group: str) -> str:
    return group.split(".", 1)[0]


def script_call(f: dict) -> tuple[str, str]:
    """(Lua, Python) spelling of a row: the free function, or the handle member
    (method or view) it also is. The receiver is always the row's first pin."""
    args = [p["name"] for p in f["params"]]
    free = f"Engine.{f['id']}({', '.join(args)})"
    if not f["form"]:
        return free, free
    recv, rest = args[0], ", ".join(args[1:])
    if f["form"] == "method":
        return f"{recv}:{f['member']}({rest})", f"{recv}.{f['member']}({rest})"
    fn = fn_of(f)
    return (f"{recv}:{f['member']}():{fn}({rest})", f"{recv}.{f['member']}().{fn}({rest})")


# ── Doc text: HorizonCode display names become links to their rows ────────────
def build_linker(reg: list[dict]):
    counts: dict[str, int] = {}
    for f in reg:
        counts[f["display"]] = counts.get(f["display"], 0) + 1
    # Multi-word names only: "Log" or "Move" would hit ordinary prose. Longest
    # first, so "Play Animation Looped" wins over "Play Animation".
    names = sorted((f["display"] for f in reg
                    if " " in f["display"] and counts[f["display"]] == 1), key=len, reverse=True)
    target = {f["display"]: f["id"] for f in reg}
    pat = re.compile(r"(?<![\w-])(" + "|".join(re.escape(esc(n)) for n in names) + r")(?![\w-])")

    def link(text: str, own: str) -> str:
        def sub(m: re.Match) -> str:
            fid = target[html.unescape(m.group(1))]
            return m.group(1) if fid == own else f'<a href="#{slug(fid)}">{m.group(1)}</a>'
        return pat.sub(sub, esc(text))
    return link


# ── Page pieces ───────────────────────────────────────────────────────────────
def head(title: str, desc: str) -> str:
    return f"""<!doctype html>
<html lang="en">
  <head>
    <meta charset="UTF-8" />
    <meta name="viewport" content="width=device-width, initial-scale=1.0" />
    <title>{title} — Horizon Engine Documentation</title>
    <meta
      name="description"
      content="{desc}"
    />
    <meta property="og:title" content="{title} — Horizon Engine" />
    <meta
      property="og:description"
      content="{desc}"
    />
    <meta
      property="og:image"
      content="https://horizoncreations.dev/HorizonEngine/Engine_Day.png"
    />
    <meta
      property="og:url"
      content="https://horizonengine.horizoncreations.dev/{PAGE}"
    />
    <meta property="og:type" content="website" />
    <link rel="stylesheet" href="https://horizoncreations.dev/style.css" />
    <link rel="stylesheet" href="docs.css?v=8" />
    <noscript>
      <!-- Without JS the language bar cannot do anything, so it goes away and
           every panel is shown, one under the other. -->
      <style>
        .docs-langs-bar {{ display: none !important; }}
        .docs-langs > .docs-lang-panel {{ display: block !important; margin-bottom: 0.75rem; }}
      </style>
    </noscript>
  </head>
  <body>
    <nav>
      <a href="index.html">
        <img class="nav-logo" src="HE_Logo.png" alt="Horizon Engine" />
      </a>
      <ul class="nav-links">
        <li>
          <a href="index.html">Overview</a>
        </li>
        <li>
          <a href="getting-started.html">Getting Started</a>
        </li>
        <li>
          <a href="editor.html">Manual</a>
        </li>
        <li class="active">
          <a href="scripting-api.html">Reference</a>
        </li>
        <li>
          <a href="https://horizoncreations.dev/HorizonEngine/HE.html">Engine ↗</a>
        </li>
      </ul>
      <button class="nav-hamburger" aria-label="Toggle navigation">
        <span></span><span></span><span></span>
      </button>
    </nav>
"""


def foot() -> str:
    return """
        <div class="docs-pager" role="navigation" aria-label="Documentation pages">
          <a class="pager-prev" href="scripting-api.html">
            <span class="pager-label">← Previous</span>
            <span class="pager-title">Scripting API Reference</span>
          </a>
          <a class="pager-next" href="horizoncode-nodes.html">
            <span class="pager-label">Next →</span>
            <span class="pager-title">HorizonCode Node Reference</span>
          </a>
        </div>
      </main>
    </div>

    <footer>
      <div class="footer-inner">
        <span>© 2026 Horizon Creations</span>
        <div class="footer-links">
          <a href="https://horizoncreations.dev/Legal/Impressum.html">Impressum</a>
          <a href="https://horizoncreations.dev/Legal/Privacy.html">Privacy Policy</a>
        </div>
      </div>
    </footer>

    <script src="https://horizoncreations.dev/nav.js"></script>
    <script src="scroll.js"></script>
    <script src="docs-nav.js?v=8"></script>
  </body>
</html>
"""


def code_panel(uid: str, lang: str, label: str, fname: str, code: str, first: bool) -> tuple[str, str]:
    btn = (f'<button type="button" class="docs-lang-btn{" active" if first else ""}" role="tab"\n'
           f'                      data-lang="{lang}" id="tab-{uid}-{lang}"'
           f'{"" if first else " tabindex=\"-1\""}\n'
           f'                      aria-selected="{"true" if first else "false"}" '
           f'aria-controls="panel-{uid}-{lang}">{label}</button>')
    panel = f"""            <div class="docs-code docs-lang-panel" data-lang="{lang}" role="tabpanel"
                 id="panel-{uid}-{lang}" aria-labelledby="tab-{uid}-{lang}">
              <div class="docs-code-bar">
                <span class="dot red"></span><span class="dot yellow"></span
                ><span class="dot green"></span>
                <span class="docs-code-title">{esc(fname)}</span>
              </div>
              <pre><code>{esc(code.rstrip())}</code></pre>
            </div>"""
    return btn, panel


def examples_block(uid: str, ex: dict) -> str:
    langs = [("lua", "Lua", ".lua"), ("python", "Python", ".py"),
             ("cpp", "C++", ".cpp"), ("horizoncode", "HorizonCode", "")]
    present = [l for l in langs if l[0] in ex]
    if not present:
        return ""
    btns, panels = [], []
    for i, (lang, label, ext) in enumerate(present):
        b, p = code_panel(uid, lang, label, ex.get("file", uid) + ext, ex[lang], i == 0)
        btns.append("              " + b)
        panels.append(p)
    return (f'          <div class="docs-langs" data-lang="{present[0][0]}">\n'
            f'            <div class="docs-langs-bar" role="tablist" aria-label="Scripting language">\n'
            + "\n".join(btns) + "\n            </div>\n" + "\n".join(panels) + "\n          </div>\n")


def section_events(evs: dict) -> str:
    L = ["""        <section id="events" class="reveal">
          <p class="docs-eyebrow">What the engine calls on your objects</p>
          <h2>Events</h2>
          <div class="docs-divider"></div>
          <p>
            A HorizonCode class handles an event with its <em>Event</em> node, a C++
            class overrides the member of the same name, a Lua script defines the
            function in the table it returns and a Python script the method of its
            class. The handler is spelled the same in C++, Lua and Python
            (<code>onBeginPlay</code>, <code>onCollisionEnter</code>); every one is
            optional. <strong>Receives</strong> says who gets the call: <em>self</em>
            means only the object concerned, <em>every script</em> every Lua and
            Python instance in the session, so check the arguments before reacting.
          </p>"""]
    for g in evs["groups"]:
        L.append(f"          <h3>{esc(g['title'])}</h3>")
        if g.get("note"):
            L.append(f"          <p>{g['note']}</p>")
        L.append("""          <div class="docs-table-wrap">
            <table class="docs-table">
              <thead>
                <tr><th>Handler</th><th>HorizonCode</th><th>Receives</th><th>When</th></tr>
              </thead>
              <tbody>""")
        for it in g["items"]:
            hc = esc(it["event"]) if it.get("event") else "—"
            L.append(f'                <tr><td><code>{it["handler"]}</code></td><td>{hc}</td>'
                     f'<td>{it["to"]}</td><td>{it["when"]}</td></tr>')
        L.append("""              </tbody>
            </table>
          </div>""")
    L.append("        </section>\n")
    return "\n".join(L)


def modules_of(groups: list[str]) -> list[tuple[str, list[str]]]:
    mods = list(MODULES)
    for g in groups:
        if module_of(g) not in mods:
            print(f"note: module {module_of(g)} is not in MODULES, appended", file=sys.stderr)
            mods.append(module_of(g))
    return [(m, [g for g in groups if module_of(g) == m]) for m in mods
            if any(module_of(g) == m for g in groups)]


def section_index(by: dict[str, list[dict]], mods) -> str:
    L = ["""        <section id="modules" class="reveal">
          <p class="docs-eyebrow">The whole API at a glance</p>
          <h2>All Modules</h2>
          <div class="docs-divider"></div>
          <div class="docs-table-wrap">
            <table class="docs-table">
              <thead>
                <tr><th>Submodule</th><th>Functions</th><th>C++ header</th></tr>
              </thead>
              <tbody>"""]
    for _, gs in mods:
        for g in gs:
            hdr = "/".join(g.split(".")[:2])
            L.append(f'                <tr><td><a href="#{slug(g)}"><code>{esc(g)}</code></a></td>'
                     f"<td>{len(by[g])}</td><td><code>&lt;Engine/{esc(hdr)}.h&gt;</code></td></tr>")
    L.append("""              </tbody>
            </table>
          </div>
        </section>
""")
    return "\n".join(L)


def row_html(f: dict, notes: dict, link) -> str:
    n = notes.get(f["id"], {})
    sig = n.get("script_sig") or f"{fn_of(f)}({', '.join(pin(p) for p in f['params'])})"
    ret = n.get("script_returns") or (", ".join(pin(p) for p in f["results"]) or "—")
    desc = link(f["doc"], f["id"])
    if n.get("note"):
        desc += " " + n["note"]
    lua, py = script_call(f)
    meta = [f"C++ <code>{esc(f['cpp'])}</code>"]
    if lua == py:
        meta.append(f"Lua/Python <code>{esc(lua)}</code>")
    else:
        meta.append(f"Lua <code>{esc(lua)}</code>, Python <code>{esc(py)}</code>")
    meta.append(f"HorizonCode <em>{esc(f['display'])}</em>")
    meta.append("action" if f["exec"] else "query")
    selfp = [p["name"] for p in f["params"] if p["self"]]
    if selfp:
        meta.append(f'<a href="#self">{esc(selfp[0])}</a> is Self in HorizonCode')
    if n.get("perm"):
        meta.append(f'needs permission <a href="#permissions">{esc(n["perm"])}</a>')
    return (f'                <tr id="{slug(f["id"])}"><td><code>{esc(sig)}</code></td><td>{esc(ret)}</td>'
            f'<td>{desc}<br>{" · ".join(meta)}</td></tr>')


def section_group(g: str, rows: list[dict], notes: dict, link) -> str:
    count = f"{len(rows)} function{'s' if len(rows) != 1 else ''}"
    L = [f'        <section id="{slug(g)}" class="reveal">',
         f'          <p class="docs-eyebrow">{esc(module_of(g))} · {count}</p>',
         f"          <h2>{esc(g)}</h2>",
         '          <div class="docs-divider"></div>',
         f"          <p>C++: <code>Engine::{esc(g.replace('.', '::'))}::&lt;function&gt;</code> · "
         f"Lua / Python: <code>Engine.{esc(g)}.&lt;function&gt;</code></p>"]
    intro = OVERLAY / "groups" / f"{g}.html"
    if intro.is_file():
        L.append(intro.read_text(encoding="utf-8").rstrip())
    for f in rows:
        ex = notes.get(f["id"], {}).get("examples")
        if ex:
            L.append(f'          <h3 id="ex-{slug(f["id"])}">Example: {esc(f["id"])}</h3>')
            L.append(examples_block(f"ex-{slug(f['id'])}", ex).rstrip())
    if g == "World.Environment":
        L.append(env_table(rows, link, notes))
    else:
        L.append("""          <div class="docs-table-wrap">
            <table class="docs-table">
              <thead>
                <tr><th>Function</th><th>Returns</th><th>Description</th></tr>
              </thead>
              <tbody>""")
        L += [row_html(f, notes, link) for f in rows]
        L.append("""              </tbody>
            </table>
          </div>""")
    L.append("        </section>\n")
    return "\n".join(L)


# The part of every environment row's description that is the same for all
# fields (HcNodeDocs composes it around the field's own sentence). The table
# states it once above itself instead of on every line.
ENV_DOC_SUFFIX = re.compile(r"\s*This is the Sky entity's Environment component — the same "
                            r"value its Details panel shows\.(?:\s*A Weather component.*)?$")
WEATHER_TEXT = {"driven": "steered toward the preset, released once changed",
                "forced": "rewritten every tick",
                None: "—"}


def env_pairs(rows: list[dict]) -> list[tuple[dict, dict]]:
    """World.Environment is get/set pairs over the sky fields (the X-lists in
    Engine/World/EnvironmentFields.h): `timeOfDay`/`setTimeOfDay`, a bool
    `isGodRaysEnabled`/`setGodRaysEnabled`. Every row must be in exactly one pair."""
    by_id = {fn_of(f): f for f in rows}
    pairs, used = [], set()
    for f in rows:
        fn = fn_of(f)
        if fn.startswith("set"):
            continue
        base = fn[2:] if fn.startswith("is") and fn[2:3].isupper() else fn[0].upper() + fn[1:]
        setter = by_id.get("set" + base)
        if not setter:
            raise SystemExit(f"World.Environment.{fn} has no setter set{base}")
        pairs.append((f, setter))
        used |= {fn, fn_of(setter)}
    if used != set(by_id):
        raise SystemExit(f"World.Environment rows without a pair: {sorted(set(by_id) - used)}")
    return pairs


def env_table(rows: list[dict], link, notes: dict) -> str:
    pairs = env_pairs(rows)
    L = [f"""          <p>
            All {len(pairs)} fields as one table, {len(rows)} functions: each field
            has a getter and a setter, <code>Engine.World.Environment.timeOfDay()</code>
            and <code>setTimeOfDay(value)</code>, a switch <code>isGodRaysEnabled()</code>
            and <code>setGodRaysEnabled(on)</code>. In HorizonCode they are
            <em>Get …</em> and <em>Set …</em> nodes, in C++
            <code>Engine::World::Environment::timeOfDay()</code>. Setters are actions,
            getters queries. Each field is the value of the same name on the Sky
            entity's Environment component, which its Details panel shows. The
            <strong>Weather</strong> column says what a Weather component in the level
            does to the field.
          </p>
          <div class="docs-table-wrap">
            <table class="docs-table">
              <thead>
                <tr><th>Field</th><th>Type</th><th>Weather</th><th>Description</th></tr>
              </thead>
              <tbody>"""]
    for get, set_ in pairs:
        # HcNodeDocs states the weather behaviour in the setter's own sentence.
        wx = ("steers this field" in set_["doc"]) and "driven" or \
             ("rewrites it every tick" in set_["doc"]) and "forced" or None
        ids = " / ".join(f'<code id="{slug(x["id"])}">{esc(fn_of(x))}</code>' for x in (get, set_))
        desc = ENV_DOC_SUFFIX.sub("", get["doc"])
        desc = re.sub(r"^Reads (.)", lambda m: m.group(1).upper(), desc)
        extra = " ".join(n for n in (notes.get(get["id"], {}).get("note"),
                                     notes.get(set_["id"], {}).get("note")) if n)
        disp = get["display"].removeprefix("Get ")
        L.append(f'                <tr><td>{esc(disp)}<br>{ids}</td>'
                 f'<td>{type_of(get["results"][0])}</td><td>{WEATHER_TEXT[wx]}</td>'
                 f'<td>{link(desc, get["id"])}{(" " + extra) if extra else ""}</td></tr>')
    L.append("""              </tbody>
            </table>
          </div>""")
    return "\n".join(L)


def sidebar(mods) -> str:
    L = ["""      <aside class="docs-sidebar">
        <div class="docs-sidebar-group">
          <p class="docs-sidebar-title">Start here</p>
          <a class="docs-sidebar-link active" href="#conventions">Calling Conventions</a>
          <a class="docs-sidebar-link" href="#events">Events</a>
          <a class="docs-sidebar-link" href="#modules">All Modules</a>
        </div>"""]
    for name, gs in mods:
        L.append(f'        <div class="docs-sidebar-group">\n          <p class="docs-sidebar-title">{esc(name)}</p>')
        for g in gs:
            label = g.split(".", 1)[1] if "." in g else g
            L.append(f'          <a class="docs-sidebar-link" href="#{slug(g)}">{esc(label)}</a>')
        L.append("        </div>")
    L.append("""        <div class="docs-sidebar-group">
          <p class="docs-sidebar-title">More</p>
          <a class="docs-sidebar-link" href="scripting-api.html">Scripting API Reference</a>
          <a class="docs-sidebar-link" href="scripting.html">Scripting Guide</a>
          <a class="docs-sidebar-link" href="horizoncode-nodes.html">HorizonCode Node Reference</a>
        </div>
      </aside>
""")
    return "\n".join(L)


def load_notes(ids: set[str]) -> dict:
    notes: dict = {}
    for path in sorted((OVERLAY / "notes").glob("*.json")):
        for k, v in json.loads(path.read_text(encoding="utf-8")).items():
            if k.startswith("_"):
                continue
            if k in notes:
                raise SystemExit(f"{path.name}: {k} is described twice")
            notes[k] = v
    unknown = sorted(k for k in notes if k not in ids)
    if unknown:
        raise SystemExit(f"overlay/notes names ids the registry does not have: {unknown}")
    return notes


def check_overlay(groups: set[str], evs: dict, events: list[dict]) -> None:
    stray = sorted(p.stem for p in (OVERLAY / "groups").glob("*.html") if p.stem not in groups)
    if stray:
        raise SystemExit(f"overlay/groups has intros for submodules the registry does not have: {stray}")
    # Every engine event must be described, and only those (script-only handlers
    # such as onInputPressed or onRep_<var> carry no "event").
    said = {it["event"] for g in evs["groups"] for it in g["items"] if it.get("event")}
    have = {e["name"] for e in events}
    if said != have:
        raise SystemExit("events.json disagrees with engineEvents():\n"
                         f"  missing {sorted(have - said)}, extra {sorted(said - have)}")


def build_page(dump: dict) -> str:
    reg, events = dump["rows"], dump["events"]
    ids = {f["id"] for f in reg}
    notes = load_notes(ids)
    evs = json.loads((OVERLAY / "events.json").read_text(encoding="utf-8"))
    by: dict[str, list[dict]] = {}
    for f in reg:
        by.setdefault(f["group"], []).append(f)
    check_overlay(set(by), evs, events)
    mods = modules_of(list(by))
    link = build_linker(reg)

    desc = (f"Every engine call Horizon Engine code can make: {len(reg)} functions in "
            f"{len(by)} submodules with their C++, Lua, Python and HorizonCode names, and "
            f"every event a class or script can handle.")
    P = [head("Engine API Reference", desc)]
    P.append(f"""    <section id="hero" class="he-hero docs-hero">
      <div class="he-hero-content">
        <p class="he-hero-eyebrow">Reference</p>
        <h1>Engine API</h1>
        <p class="he-hero-sub">
          All {len(reg)} engine functions in {len(by)} submodules of {len(mods)} modules,
          each with its C++, Lua, Python and HorizonCode name, plus the
          {len(events)} events a class or script can handle.
        </p>
      </div>
    </section>

    <div class="docs-layout">
""")
    P.append(sidebar(mods))
    P.append('      <main class="docs-content">\n')
    P.append("        <!-- Generated by scripts/script_api_docs/gen_reference.py in the engine\n"
             "             repository from its API registry dump. Do not edit by hand: change\n"
             "             the overlay/ files there and regenerate. -->\n")
    P.append((OVERLAY / "sections" / "conventions.html").read_text(encoding="utf-8").rstrip() + "\n")
    P.append(section_events(evs))
    P.append(section_index(by, mods))
    for _, gs in mods:
        for g in gs:
            P.append(section_group(g, by[g], notes, link))
    P.append(foot())
    page = "\n".join(P)
    # Numbers the hand-written overlay states in prose must match the registry.
    return (page.replace("{FUNCTIONS}", str(len(reg))).replace("{SUBMODULES}", str(len(by)))
            .replace("{MODULES}", str(len(mods))))


# ── horizoncode-nodes.html: the engine-call catalogue ────────────────────────
GEN_BEGIN = "<!-- GEN:engine-call-catalogue (scripts/script_api_docs/gen_reference.py) -->"
GEN_END = "<!-- /GEN:engine-call-catalogue -->"


def catalogue_block(reg: list[dict]) -> str:
    by: dict[str, list[dict]] = {}
    for f in reg:
        by.setdefault(f["group"], []).append(f)
    L = [GEN_BEGIN,
         "          <p>",
         "            One registry lights up the engine's HorizonCode nodes and the",
         "            <code>Engine.&lt;Module&gt;.&lt;Submodule&gt;</code> functions of Lua and",
         "            Python at the same time, and names the C++ function each one is, so a",
         "            graph, a script and C++ code reach the same engine surface:",
         f"            <strong>{len(by)} submodules, {len(reg)} functions</strong>. Every row is",
         f'            described, with its pins, in the <a href="{PAGE}">Engine API Reference</a>;',
         "            inside the editor, F1 on a node opens its entry.",
         "          </p>",
         '          <div class="docs-table-wrap">',
         '            <table class="docs-table">',
         "              <thead>",
         "                <tr><th>Submodule</th><th>#</th><th>Functions</th></tr>",
         "              </thead>",
         "              <tbody>"]
    for _, gs in modules_of(list(by)):
        for g in gs:
            rows = by[g]
            if g == "World.Environment":
                fns = (f"getter and setter for every sky field, {len(rows) // 2} fields "
                       f'(<a href="{PAGE}#{slug(g)}">list</a>)')
            else:
                fns = ", ".join(f'<code>{esc(fn_of(r))}</code>' for r in rows)
            L.append(f'                <tr><td><a href="{PAGE}#{slug(g)}">{esc(g)}</a></td>'
                     f"<td>{len(rows)}</td><td>{fns}</td></tr>")
    L += ["              </tbody>", "            </table>", "          </div>", "          " + GEN_END]
    return "\n".join(L)


def replace_block(text: str, begin: str, end: str, block: str, old: tuple[str, str] | None = None) -> str:
    """Swap the GEN block for `block`. `old` names markers an earlier generator
    wrote, replaced the first time the new one runs."""
    for b, e in [(begin, end)] + ([old] if old else []):
        if b in text:
            a = text.index(b)
            z = text.index(e, a) + len(e)
            return text[:a] + block + text[z:]
    raise SystemExit(f"GEN marker {begin} not found")


def patch_catalogue(text: str, reg: list[dict]) -> str:
    text = replace_block(text, GEN_BEGIN, GEN_END, catalogue_block(reg))
    # The hero and the meta description count the catalogue too; keep them on
    # the registry's numbers.
    groups = len({f["group"] for f in reg})
    text = re.sub(r"\b\d+ (?:groups|submodules), ~?\d+ functions",
                  f"{groups} submodules, {len(reg)} functions", text)
    return re.sub(r"\b\d+ (?:groups|submodules) and (?:roughly )?\d+ functions",
                  f"{groups} submodules and {len(reg)} functions", text)


# ── scripting-api.html: the module table in #api ─────────────────────────────
MODS_BEGIN = "<!-- GEN:engine-modules (scripts/script_api_docs/gen_reference.py) -->"
MODS_END = "<!-- /GEN:engine-modules -->"
OLD_FLAT = ("<!-- GEN:flat-functions (scripts/script_api_docs/gen_reference.py) -->",
            "<!-- /GEN:flat-functions -->")


def modules_block(reg: list[dict]) -> str:
    by: dict[str, list[dict]] = {}
    for f in reg:
        by.setdefault(f["group"], []).append(f)
    L = [MODS_BEGIN,
         '          <div class="docs-table-wrap">',
         '            <table class="docs-table">',
         "              <thead>",
         "                <tr><th>Module</th><th>Submodules</th><th>Functions</th></tr>",
         "              </thead>",
         "              <tbody>"]
    for m, gs in modules_of(list(by)):
        subs = ", ".join(f'<a href="{PAGE}#{slug(g)}"><code>{esc(g.split(".", 1)[1] if "." in g else g)}</code></a>'
                         for g in gs)
        L.append(f"                <tr><td><code>Engine.{esc(m)}</code></td><td>{subs}</td>"
                 f"<td>{sum(len(by[g]) for g in gs)}</td></tr>")
    L += ["              </tbody>", "            </table>", "          </div>", "          " + MODS_END]
    return "\n".join(L)


# ── scripting.html: the submodule paths paragraph in #api ────────────────────
GROUPS_BEGIN = "<!-- GEN:script-groups (scripts/script_api_docs/gen_reference.py) -->"
GROUPS_END = "<!-- /GEN:script-groups -->"


def script_groups_block(reg: list[dict]) -> str:
    by: dict[str, list[dict]] = {}
    for f in reg:
        by.setdefault(f["group"], []).append(f)
    groups = [g for _, gs in modules_of(list(by)) for g in gs]
    names = ", ".join(f'<a href="{PAGE}#{slug(g)}"><code>{g}</code></a>' for g in groups)
    return (f"{GROUPS_BEGIN}\n          <p>\n"
            f"            {len(groups)} submodules with {len(reg)} functions, each as "
            f"<code>Engine.&lt;Module&gt;.&lt;Submodule&gt;.&lt;function&gt;</code>: {names}.\n"
            f"          </p>\n          {GROUPS_END}")


# ── Every other page: a way to reach the reference ────────────────────────────
# The sidebars and pagers are plain markup repeated on every page, so the new
# page is linked in by inserting after a known neighbour. Idempotent: a page
# that already links it is left alone.
NAV_LINK = f'<a class="docs-sidebar-link" href="{PAGE}">'
# (page or "*", neighbour line, label) — "*" is every page with that line.
NAV_AFTER = [
    ("*", '<a class="docs-sidebar-link" href="scripting-api.html">Scripting API</a>',
     "Engine API"),
    ("scripting-api.html", '<a class="docs-sidebar-link" href="scripting.html">Scripting Guide</a>',
     "Engine API Reference"),
    ("horizoncode-nodes.html",
     '<a class="docs-sidebar-link" href="scripting-api.html">Scripting API Reference</a>',
     "Engine API Reference"),
]
# The reading order: Scripting API -> Engine API -> HorizonCode Nodes.
PAGER = {
    "scripting-api.html": ("pager-next", "horizoncode-nodes.html", "HorizonCode Node Reference"),
    "horizoncode-nodes.html": ("pager-prev", "scripting-api.html", "Scripting API Reference"),
}


def patch_nav(name: str, text: str) -> str:
    if NAV_LINK not in text:
        for page, after, label in NAV_AFTER:
            if page in ("*", name) and after in text:
                indent = text[:text.index(after)].rsplit("\n", 1)[1]
                text = text.replace(after, f"{after}\n{indent}{NAV_LINK}{label}</a>", 1)
                break
    if name in PAGER:
        cls, old_href, old_title = PAGER[name]
        text = re.sub(
            rf'(<a class="{cls}" href=")({re.escape(old_href)})(">\s*<span class="pager-label">'
            rf'[^<]*</span>\s*<span class="pager-title">){re.escape(old_title)}(</span>)',
            rf"\g<1>{PAGE}\g<3>Engine API Reference\g<4>", text, count=1)
    return text


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--registry", type=Path, default=HERE / "registry.json")
    ap.add_argument("--docs", type=Path, default=find_docs_dir())
    ap.add_argument("--check", action="store_true", help="exit 1 if a file would change")
    a = ap.parse_args()

    dump = json.loads(a.registry.read_text(encoding="utf-8"))
    reg = dump["rows"]
    outputs = {a.docs / PAGE: build_page(dump)}
    nodes = a.docs / "horizoncode-nodes.html"
    outputs[nodes] = patch_catalogue(nodes.read_text(encoding="utf-8"), reg)
    api = a.docs / "scripting-api.html"
    outputs[api] = replace_block(api.read_text(encoding="utf-8"), MODS_BEGIN, MODS_END,
                                 modules_block(reg), OLD_FLAT)
    guide = a.docs / "scripting.html"
    outputs[guide] = replace_block(guide.read_text(encoding="utf-8"), GROUPS_BEGIN, GROUPS_END,
                                   script_groups_block(reg))
    for path in sorted(a.docs.glob("*.html")):
        if path.name == PAGE:
            continue
        text = outputs.get(path) or path.read_text(encoding="utf-8")
        outputs[path] = patch_nav(path.name, text)

    stale = []
    for path, text in outputs.items():
        old = path.read_text(encoding="utf-8") if path.exists() else None
        if old == text:
            continue
        stale.append(path.name)
        if not a.check:
            path.write_text(text, encoding="utf-8")
    if a.check:
        print("up to date" if not stale else f"stale: {', '.join(stale)}")
        return 1 if stale else 0
    print(f"{len(reg)} rows, {len(dump['events'])} events -> {a.docs / PAGE}"
          + (f"; wrote {', '.join(stale)}" if stale else "; unchanged"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
