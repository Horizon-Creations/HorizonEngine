#include <MaterialGraph/UIEffectMaterials.h>

#include <UIWidget/UIElement.h>

#include <algorithm>
#include <cassert>
#include <functional>
#include <cstdio>

namespace HE
{
namespace
{
using T = MatNodeType;

// MaterialGraph with shorter names and a column per node, so the material opens
// tidy in the editor. A refused wire is a bug in THIS file, never bad input:
// asserted here, and caught in a release build by the test that compiles every
// one of these.
struct B
{
    MaterialGraph g;
    int col = 0;

    int node(T type, float row = 0.0f)
    {
        return g.addNode(type, static_cast<float>(col++) * 230.0f, row * 110.0f);
    }
    int k(float v, float row = 2.0f)
    {
        const int id = node(T::ConstFloat, row);
        g.findNode(id)->p[0] = v;
        return id;
    }
    int param(const char* name, float def, float row = 3.0f)
    {
        const int id = node(T::ParamFloat, row);
        g.findNode(id)->s    = name;
        g.findNode(id)->p[0] = def;
        return id;
    }
    void link(int src, int srcPin, int dst, int dstPin)
    {
        const bool ok = g.connect(src, srcPin, dst, dstPin);
        assert(ok && "UIEffectMaterials: a wire was refused");
        (void)ok;
    }
    int un(T type, int a, int aPin = 0)
    {
        const int id = node(type);
        link(a, aPin, id, 0);
        return id;
    }
    int op(T type, int a, int b, int aPin = 0, int bPin = 0)
    {
        const int id = node(type);
        link(a, aPin, id, 0);
        link(b, bPin, id, 1);
        return id;
    }
    // Divisors are knobs and a knob can be zero; 0/0 is a NaN that survives a
    // saturate, so every divisor goes through here (matfn_gen's rule).
    int nonZero(int v) { return op(T::Add, v, k(0.001f)); }

    // The unlit, UI-domain Output every one of these ends in.
    int output(MatBlendMode blend)
    {
        const int out = node(T::Output, 0.0f);
        MatGraphNode& n = *g.findNode(out);
        n.p[0] = 0.0f;                                              // unlit
        n.p[1] = static_cast<float>(blend);
        n.p[3] = static_cast<float>(MatDomain::UserInterface);
        return out;
    }
};

// The order nodes are CREATED in follows the order a compiler evaluates function
// arguments in — b.op(T::Add, b.k(1), b.k(2)) makes the left constant first with
// clang and the right one first with MSVC — and ids and columns follow creation.
// The same builder therefore wrote a different file on Windows than on the Mac
// (found by the "file == builder" test, red on the Mac). So every graph leaves
// through here: parameters first, in the order they were declared (that is the
// order of the parameter block), then a walk from the Output along its inputs.
MaterialGraph canonical(MaterialGraph g)
{
    std::vector<int> order;   // old ids in their new order
    const auto has = [&](int id) { return std::find(order.begin(), order.end(), id) != order.end(); };
    for (const MatGraphNode& n : g.nodes)
        if (!n.s.empty()) order.push_back(n.id);
    std::sort(g.links.begin(), g.links.end(), [](const MatGraphLink& a, const MatGraphLink& b)
              { return a.dstNode != b.dstNode ? a.dstNode < b.dstNode : a.dstPin < b.dstPin; });
    const std::function<void(int)> visit = [&](int id)
    {
        if (has(id)) return;
        for (const MatGraphLink& l : g.links)   // sorted: this node's inputs come in pin order
            if (l.dstNode == id) visit(l.srcNode);
        order.push_back(id);
    };
    for (const MatGraphNode& n : g.nodes)
        if (n.type == T::Output) visit(n.id);
    for (const MatGraphNode& n : g.nodes) visit(n.id);   // anything not wired to the Output

    const auto newId = [&](int old)
    { return static_cast<int>(std::find(order.begin(), order.end(), old) - order.begin()) + 1; };
    MaterialGraph out;
    for (int old : order)
    {
        MatGraphNode n = *g.findNode(old);
        n.id = newId(old);
        n.x  = static_cast<float>(n.id - 1) * 230.0f;
        out.nodes.push_back(std::move(n));
    }
    for (MatGraphLink l : g.links)
    {
        l.srcNode = newId(l.srcNode); l.dstNode = newId(l.dstNode);
        out.links.push_back(l);
    }
    std::sort(out.links.begin(), out.links.end(), [](const MatGraphLink& a, const MatGraphLink& b)
              { return a.dstNode != b.dstNode ? a.dstNode < b.dstNode : a.dstPin < b.dstPin; });
    out.nextId = static_cast<int>(out.nodes.size()) + 1;
    return out;
}

constexpr int kOutBaseColor = 0;
constexpr int kOutOpacity   = 5;
constexpr float kTau        = 6.2831853f;

// 1 inside the element's own rounded outline, one pixel of antialiasing. A
// material draws its whole quad, corners included, without it.
int outline(B& b)
{
    return b.un(T::Saturate, b.op(T::Add, b.node(T::BorderDistance), b.k(0.5f)));
}
// The Output of a material that covers the element: `color`, cut to the
// outline. Translucent for that cut alone — a rounded button with one of these
// on it used to come out square.
void surface(B& b, int color)
{
    const int out = b.output(MatBlendMode::Translucent);
    b.link(color,      0, out, kOutBaseColor);
    b.link(outline(b), 0, out, kOutOpacity);
}

// A highlight that sweeps across the element, tilted so it reads as a
// reflection and not as a wipe. Element UV, so it runs from one side of THIS
// element to the other whatever its size.
MaterialGraph sheen()
{
    B b;
    const int speed    = b.param("Speed",    0.5f);
    const int width    = b.param("Width",    0.15f);
    const int strength = b.param("Strength", 0.4f);

    const int uv   = b.node(T::ElementUV);
    const int spl  = b.un(T::SplitRGBA, uv);
    const int tilt = b.op(T::Multiply, spl, b.k(0.4f), /*V*/1);
    const int x    = b.op(T::Add, spl, tilt, /*U*/0);

    // The bar starts fully off one side and ends fully off the other (x runs
    // 0..1.4 with the tilt), so there is no frame in which it pops in.
    const int time = b.node(T::Time);
    const int cyc  = b.un(T::Fract, b.op(T::Multiply, time, speed));
    const int pos  = b.op(T::Subtract, b.op(T::Multiply, cyc, b.k(1.8f)), b.k(0.2f));

    const int dist = b.un(T::Absolute, b.op(T::Subtract, x, pos));
    const int band = b.un(T::Saturate, b.un(T::OneMinus, b.op(T::Divide, dist, b.nonZero(width))));

    const int base = b.node(T::VertexColor);
    const int lit  = b.op(T::Add, base, b.op(T::Multiply, band, strength));
    surface(b, lit);
    return canonical(std::move(b.g));
}

// The element's colour, breathing between Min and full. Speed is in breaths per
// second, not radians: a design unit, not a physics one.
MaterialGraph pulse()
{
    B b;
    const int speed = b.param("Speed", 1.0f);
    const int lo    = b.param("Min",   0.6f);

    const int time  = b.node(T::Time);
    const int phase = b.op(T::Multiply, b.op(T::Multiply, time, speed), b.k(kTau));
    const int wave  = b.op(T::Add, b.op(T::Multiply, b.un(T::Sine, phase), b.k(0.5f)), b.k(0.5f));

    const int level = b.node(T::Lerp);
    b.link(lo,        0, level, 0);
    b.link(b.k(1.0f), 0, level, 1);
    b.link(wave,      0, level, 2);

    const int base = b.node(T::VertexColor);
    surface(b, b.op(T::Multiply, base, level));
    return canonical(std::move(b.g));
}

// Light along the inside of the element's own outline, faint at rest and full
// under the pointer. Border Distance and Element State do all of it: the glow
// follows the authored corner radius and eases in over the element's
// Transition, with nothing to wire in the widget.
MaterialGraph glow()
{
    B b;
    const int width    = b.param("Width",    12.0f);
    const int strength = b.param("Strength", 0.8f);
    const int idle     = b.param("Idle",     0.15f);
    const int color    = b.node(T::ParamColor, 3.0f);
    {
        MatGraphNode& n = *b.g.findNode(color);
        n.s = "Glow Color";
        n.p[0] = 0.4f; n.p[1] = 0.7f; n.p[2] = 1.0f;
    }

    const int edge  = b.node(T::BorderDistance);
    const int rim   = b.un(T::Saturate, b.un(T::OneMinus, b.op(T::Divide, edge, b.nonZero(width))));

    const int state = b.node(T::ElementState);
    const int how   = b.node(T::Lerp);
    b.link(idle,      0, how, 0);
    b.link(b.k(1.0f), 0, how, 1);
    b.link(state,     0, how, 2);                       // Hovered

    const int amount = b.op(T::Multiply, b.op(T::Multiply, rim, how), strength);
    const int base   = b.node(T::VertexColor);
    const int lit    = b.op(T::Add, base, b.op(T::Multiply, color, amount));
    surface(b, lit);
    return canonical(std::move(b.g));
}

// The element falls apart into cells as Amount goes from 0 to 1. Cells, not
// pixels: the hash is taken per cell of the element's UV, so the picture is the
// same at every resolution and a 4K monitor does not turn it into grey fog.
// Drive Amount from a widget animation or a script to play it.
MaterialGraph dissolve()
{
    B b;
    const int amount = b.param("Amount", 0.3f);
    const int scale  = b.param("Scale",  40.0f);

    const int uv  = b.node(T::ElementUV);
    const int spl = b.un(T::SplitRGBA, uv);
    const auto cell = [&](int pin) {
        const int scaled = b.op(T::Multiply, spl, scale, pin);
        return b.op(T::Subtract, scaled, b.un(T::Fract, scaled));     // floor
    };
    const int cu = cell(0), cv = cell(1);
    // The usual one-line hash, written out with scalars: a Dot against a colour
    // constant would send 12.9898 through whatever a colour constant goes through.
    const int seed = b.op(T::Add, b.op(T::Multiply, cu, b.k(12.9898f)),
                                  b.op(T::Multiply, cv, b.k(78.233f)));
    const int hash = b.un(T::Fract, b.op(T::Multiply, b.un(T::Sine, seed), b.k(43758.5453f)));

    const int keep = b.node(T::Step);
    b.link(amount, 0, keep, 0);                         // Edge
    b.link(hash,   0, keep, 1);                         // X

    const int out = b.output(MatBlendMode::Translucent);
    b.link(b.node(T::VertexColor), 0, out, kOutBaseColor);
    b.link(b.op(T::Multiply, keep, outline(b)), 0, out, kOutOpacity);
    return canonical(std::move(b.g));
}

// ── Shared by the ones below ─────────────────────────────────────────────────
// A pattern measured in the element's UV stretches with the element (a ring on
// a wide button is an ellipse), so these work in PIXELS: `fromCentre` false is
// the distance from the top-left corner, true from the middle.
struct Px { int x, y; };
Px pixels(B& b, bool fromCentre)
{
    const int uv   = b.un(T::SplitRGBA, b.node(T::ElementUV));
    const int size = b.node(T::ElementSize);
    const int off  = b.k(fromCentre ? 0.5f : 0.0f);
    const int u    = b.op(T::Subtract, uv, off, 0);
    const int v    = b.op(T::Subtract, uv, off, 1);
    Px p;
    p.x = b.op(T::Multiply, u, size, 0, /*Width*/1);
    p.y = b.op(T::Multiply, v, size, 0, /*Height*/2);
    return p;
}
// 0 at both ends of a repeat and 1 in its middle, for `value` repeating every
// `period`: the triangle every stripe, line and ring here is cut from.
int triangle(B& b, int value, int period)
{
    const int phase = b.un(T::Fract, b.op(T::Divide, value, b.nonZero(period)));
    const int away  = b.un(T::Absolute, b.op(T::Subtract, phase, b.k(0.5f)));
    return b.un(T::OneMinus, b.op(T::Multiply, away, b.k(2.0f)));
}

// Frosted glass: what was drawn behind the element, blurred, with the element's
// own colour mixed in by Tint. The colour is the glass's colour, so a dark
// panel gives smoked glass and a white one milk glass.
MaterialGraph glass()
{
    B b;
    const int blur = b.param("Blur", 8.0f);
    const int tint = b.param("Tint", 0.25f);

    const int behind = b.un(T::Backdrop, blur);
    const int mixed  = b.node(T::Lerp);
    b.link(behind,                 0, mixed, 0);
    b.link(b.node(T::VertexColor), 0, mixed, 1);
    b.link(tint,                   0, mixed, 2);

    surface(b, mixed);
    return canonical(std::move(b.g));
}

// Diagonal stripes that run along the element: the bar that says "working on
// it" without knowing how far it is. Size and Speed are pixels (per second).
MaterialGraph stripes()
{
    B b;
    const int speed    = b.param("Speed",    40.0f);
    const int size     = b.param("Size",     16.0f);
    const int strength = b.param("Strength", 0.25f);

    const Px  p     = pixels(b, false);
    const int along = b.op(T::Subtract, b.op(T::Add, p.x, p.y), b.op(T::Multiply, b.node(T::Time), speed));
    const int tri   = triangle(b, along, b.op(T::Multiply, size, b.k(2.0f)));
    // The triangle crosses 0.5 at a stripe's edge and climbs 1/Size per pixel:
    // scaled by Size that is a distance in pixels, so the edge is one pixel soft.
    const int stripe = b.un(T::Saturate,
        b.op(T::Add, b.op(T::Multiply, b.op(T::Subtract, tri, b.k(0.5f)), size), b.k(0.5f)));

    const int lit = b.op(T::Add, b.node(T::VertexColor), b.op(T::Multiply, stripe, strength));
    surface(b, lit);
    return canonical(std::move(b.g));
}

// Dark lines across the element, slowly rolling down: a terminal, a hologram,
// a security monitor. Spacing is pixels from line to line.
MaterialGraph scanlines()
{
    B b;
    const int spacing  = b.param("Spacing",  4.0f);
    const int strength = b.param("Strength", 0.3f);
    const int speed    = b.param("Speed",    12.0f);

    const Px  p    = pixels(b, false);
    const int y    = b.op(T::Add, p.y, b.op(T::Multiply, b.node(T::Time), speed));
    const int dark = b.un(T::OneMinus, triangle(b, y, spacing));          // 1 on the line
    const int keep = b.un(T::OneMinus, b.op(T::Multiply, dark, strength));
    surface(b, b.op(T::Multiply, b.node(T::VertexColor), keep));
    return canonical(std::move(b.g));
}

// Rings that widen from the middle of the element: a ping on a map marker, a
// button that wants to be pressed. Round on any element, whatever its shape.
MaterialGraph ripple()
{
    B b;
    const int speed    = b.param("Speed",    60.0f);
    const int spacing  = b.param("Spacing",  40.0f);
    const int strength = b.param("Strength", 0.3f);

    const Px  p   = pixels(b, true);
    const int r2  = b.op(T::Add, b.op(T::Multiply, p.x, p.x), b.op(T::Multiply, p.y, p.y));
    const int r   = b.op(T::Power, r2, b.k(0.5f));
    const int tri = triangle(b, b.op(T::Subtract, r, b.op(T::Multiply, b.node(T::Time), speed)), spacing);
    const int ring = b.op(T::Multiply, tri, tri);                          // a crest, not a ramp

    const int lit = b.op(T::Add, b.node(T::VertexColor), b.op(T::Multiply, ring, strength));
    surface(b, lit);
    return canonical(std::move(b.g));
}

// The "loading" ring: an arc in the element's colour that runs round the
// largest circle that fits, bright at its head and fading behind and ahead.
// Nothing else of the element is drawn. Speed is turns per second.
MaterialGraph spinner()
{
    B b;
    const int speed     = b.param("Speed",     1.0f);
    const int thickness = b.param("Thickness", 4.0f);

    const Px  p  = pixels(b, true);
    const int r2 = b.op(T::Add, b.op(T::Multiply, p.x, p.x), b.op(T::Multiply, p.y, p.y));
    const int r  = b.op(T::Power, r2, b.k(0.5f));

    // Half the shorter side, less half the line: the ring touches the edge.
    const int size  = b.node(T::ElementSize);
    const int side  = b.node(T::Lerp);
    b.link(size, /*Height*/2, side, 0);
    b.link(size, /*Width*/1,  side, 1);
    b.link(b.op(T::Less, size, size, 1, 2), 0, side, 2);
    const int half  = b.op(T::Multiply, thickness, b.k(0.5f));
    const int mid   = b.op(T::Subtract, b.op(T::Multiply, side, b.k(0.5f)), half);
    const int onRing = b.un(T::Saturate, b.op(T::Add,
        b.op(T::Subtract, half, b.un(T::Absolute, b.op(T::Subtract, r, mid))), b.k(0.5f)));

    // How much the pixel's direction agrees with the head's, -1..1. Divided by
    // the radius instead of normalised: the middle pixel has no direction, and
    // a normalised zero is a NaN that a mask does not hide.
    const int angle = b.op(T::Multiply, b.op(T::Multiply, b.node(T::Time), speed), b.k(kTau));
    const int hx    = b.un(T::Sine, b.op(T::Add, angle, b.k(kTau * 0.25f)));   // cosine
    const int hy    = b.un(T::Sine, angle);
    const int agree = b.op(T::Divide, b.op(T::Add, b.op(T::Multiply, p.x, hx), b.op(T::Multiply, p.y, hy)),
                           b.nonZero(r));
    // (not "near": windows.h defines that away)
    const int facing = b.un(T::Saturate, b.op(T::Add, b.op(T::Multiply, agree, b.k(0.5f)), b.k(0.5f)));
    const int arc    = b.op(T::Multiply, facing, b.op(T::Multiply, facing, facing));

    const int out = b.output(MatBlendMode::Translucent);
    b.link(b.node(T::VertexColor), 0, out, kOutBaseColor);
    b.link(b.op(T::Multiply, onRing, arc), 0, out, kOutOpacity);
    return canonical(std::move(b.g));
}

// The element uncovered from its left edge as Amount goes from 0 to 1, with a
// soft front. Dissolve's sibling for things that should appear in ORDER: a
// line of text, a banner. Drive Amount from a widget animation or a script.
MaterialGraph wipe()
{
    B b;
    const int amount = b.param("Amount",   0.5f);
    const int soft   = b.param("Softness", 0.05f);

    // The front runs from 0 to 1 + Softness, so 0 hides all of it and 1 shows
    // all of it, whatever Softness is.
    const int u     = b.un(T::SplitRGBA, b.node(T::ElementUV));
    const int front = b.op(T::Multiply, amount, b.op(T::Add, soft, b.k(1.0f)));
    const int shown = b.un(T::Saturate, b.op(T::Divide, b.op(T::Subtract, front, u), b.nonZero(soft)));

    const int out = b.output(MatBlendMode::Translucent);
    b.link(b.node(T::VertexColor), 0, out, kOutBaseColor);
    b.link(b.op(T::Multiply, shown, outline(b)), 0, out, kOutOpacity);
    return canonical(std::move(b.g));
}

// Darker towards its own outline: a field that is set INTO the panel, a slot,
// a pressed key. Glow's opposite, and it follows the corner radius the same way.
MaterialGraph innerShadow()
{
    B b;
    const int width    = b.param("Width",    10.0f);
    const int strength = b.param("Strength", 0.5f);

    const int rim  = b.un(T::Saturate, b.un(T::OneMinus,
                          b.op(T::Divide, b.node(T::BorderDistance), b.nonZero(width))));
    const int keep = b.un(T::OneMinus, b.op(T::Multiply, rim, strength));
    surface(b, b.op(T::Multiply, b.node(T::VertexColor), keep));
    return canonical(std::move(b.g));
}
} // namespace

// The values ARE the name: two elements with the same effects share one
// material and one compiled shader, and nothing has to be hashed or counted.
std::string uiStateEffectMaterialPath(const UIStateEffect* fx)
{
    std::string path = "mem://ui-state-fx";
    bool any = false;
    for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
    {
        const UIStateEffect& e = fx[s];
        any = any || e.needsShader();
        char buf[128];
        std::snprintf(buf, sizeof(buf), "/%g,%g,%g,%g,%g",
                      e.glow.r, e.glow.g, e.glow.b, e.glow.a, e.sheen);
        path += buf;
    }
    return any ? path : std::string();
}

std::vector<UIStateEffectParam> uiStateEffectMaterialParams(const UIStateEffect* fx)
{
    std::vector<UIStateEffectParam> out;
    for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
    {
        const UIStateEffect& e = fx[s];
        const std::string key = kUIEffectStateKeys[s];
        const bool glow = e.glow.a > 0.0f;
        out.push_back({ "Glow Color " + key, { e.glow.r, e.glow.g, e.glow.b, 0.0f }, glow });
        out.push_back({ "Glow " + key,       { glow ? e.glow.a : 0.0f, 0.0f, 0.0f, 0.0f }, glow });
        out.push_back({ "Sheen " + key,      { std::max(e.sheen, 0.0f), 0.0f, 0.0f, 0.0f }, e.sheen > 0.0f });
    }
    return out;
}

// Same three rules as the ready-made materials above. The numbers are
// PARAMETERS (uiStateEffectMaterialParams) with the element's values as their
// defaults: each distinct set of values is still its own material (its path),
// but the shader source depends only on which settings are on, so they share a
// pipeline and the designer changes a value without generating anything.
MaterialGraph buildUIStateEffectMaterial(const UIStateEffect* fx)
{
    constexpr int kStates = static_cast<int>(UIEffectState::COUNT);
    const std::vector<UIStateEffectParam> params = uiStateEffectMaterialParams(fx);
    B b;
    const int state = b.node(T::ElementState);
    // Only the LIGHT: this is drawn on a quad over the element (see
    // UIStateEffect), so colour·alpha is what it adds and alpha 0 is "nothing".
    int light = -1;   // Σ colour · strength
    int alpha = -1;   // Σ strength
    const auto add = [&](int& sum, int term) { sum = sum < 0 ? term : b.op(T::Add, sum, term); };

    // params[s*3 + 0/1/2] = that state's glow colour, glow strength, sheen.
    const auto knob = [&](int s, int which) -> const UIStateEffectParam& { return params[s * 3 + which]; };

    // Light along the inside of the outline (the ready-made Glow's rim), one
    // colour per state.
    int rim = -1;
    for (int s = 0; s < kStates; ++s)
    {
        if (!knob(s, 1).used) continue;
        if (rim < 0)
            rim = b.un(T::Saturate, b.un(T::OneMinus,
                       b.op(T::Divide, b.node(T::BorderDistance), b.k(12.0f))));
        const int color = b.node(T::ParamColor);
        { MatGraphNode& n = *b.g.findNode(color);
          n.s = knob(s, 0).name;
          n.p[0] = fx[s].glow.r; n.p[1] = fx[s].glow.g; n.p[2] = fx[s].glow.b; }
        const int strength = b.param(knob(s, 1).name.c_str(), fx[s].glow.a);
        const int amount = b.op(T::Multiply, b.op(T::Multiply, rim, strength), state, 0, s);
        add(light, b.op(T::Multiply, color, amount));
        add(alpha, amount);
    }

    // Σ sheen(s) · how far state s is in.
    int sheen = -1;
    for (int s = 0; s < kStates; ++s)
        if (knob(s, 2).used)
            add(sheen, b.op(T::Multiply, b.param(knob(s, 2).name.c_str(), fx[s].sheen), state, 0, s));

    // The ready-made Sheen's band, as bright as the states say.
    if (const int amount = sheen; amount >= 0)
    {
        const int spl  = b.un(T::SplitRGBA, b.node(T::ElementUV));
        const int x    = b.op(T::Add, spl, b.op(T::Multiply, spl, b.k(0.4f), /*V*/1), /*U*/0);
        const int cyc  = b.un(T::Fract, b.op(T::Multiply, b.node(T::Time), b.k(0.5f)));
        const int pos  = b.op(T::Subtract, b.op(T::Multiply, cyc, b.k(1.8f)), b.k(0.2f));
        const int dist = b.un(T::Absolute, b.op(T::Subtract, x, pos));
        const int band = b.un(T::Saturate, b.un(T::OneMinus, b.op(T::Divide, dist, b.k(0.15f))));
        const int white = b.node(T::ConstColor);
        { MatGraphNode& n = *b.g.findNode(white); n.p[0] = n.p[1] = n.p[2] = 1.0f; }
        const int lit = b.op(T::Multiply, band, amount);
        add(light, b.op(T::Multiply, white, lit));
        add(alpha, lit);
    }

    const int out = b.output(MatBlendMode::Translucent);
    if (alpha < 0) return canonical(std::move(b.g));   // nothing set: an Output alone (the caller asks the path first)
    // Colour = the mix of the lights by their strengths, alpha = how much light
    // there is, cut to the element's own rounded outline (one pixel of
    // antialiasing) and faded with the element (Vertex Color alpha).
    b.link(b.op(T::Divide, light, b.nonZero(alpha)), 0, out, kOutBaseColor);
    const int outline = b.un(T::Saturate, b.op(T::Add, b.node(T::BorderDistance), b.k(0.5f)));
    const int fade    = b.un(T::SplitRGBA, b.node(T::VertexColor));
    b.link(b.op(T::Multiply, b.op(T::Multiply, b.un(T::Saturate, alpha), outline), fade, 0, 3),
           0, out, kOutOpacity);
    return canonical(std::move(b.g));
}

// ── The radial fill of a ProgressBar ─────────────────────────────────────────
// A pie cut out of the bar's own rounded shape, as two half planes through the
// centre: "past the start line" and "before the end line", both needed up to
// half a turn and either one beyond it. Each line's signed distance is in
// pixels, so +0.5 and a saturate is one pixel of antialiasing.
// The graph has no knob for the amount: a parameter is shared by every bar that
// uses the material. It reads Element State instead, which the bar's fill quad
// carries as x = amount (0..1), y = start (turns, clockwise from the top) and
// z = alpha.
MaterialGraph buildUIRadialFillMaterial()
{
    constexpr float kTurn = 6.28318530718f;
    B b;
    const int state = b.node(T::ElementState);
    const int uv    = b.un(T::SplitRGBA, b.node(T::ElementUV));
    const int size  = b.node(T::ElementSize);
    const int x = b.op(T::Multiply, b.op(T::Subtract, uv, b.k(0.5f), 0), size, 0, /*Width*/1);
    const int y = b.op(T::Multiply, b.op(T::Subtract, uv, b.k(0.5f), 1), size, 0, /*Height*/2);
    const int start = b.op(T::Multiply, state, b.k(kTurn), /*y*/1);
    const int end   = b.op(T::Add, start, b.op(T::Multiply, state, b.k(kTurn), /*x*/0));
    // How far the pixel is on the clockwise side of the line at `angle`
    // (y points down): x·cos + y·sin, with cos as a sine a quarter turn on.
    const auto side = [&](int angle)
    {
        const int c = b.un(T::Sine, b.op(T::Add, angle, b.k(kTurn * 0.25f)));
        const int s = b.un(T::Sine, angle);
        return b.op(T::Add, b.op(T::Multiply, x, c), b.op(T::Multiply, y, s));
    };
    const int a   = b.un(T::Saturate, b.op(T::Add, side(start), b.k(0.5f)));
    const int e   = b.un(T::Saturate, b.op(T::Subtract, b.k(0.5f), side(end)));
    const int both   = b.op(T::Multiply, a, e);
    const int either = b.un(T::OneMinus, b.op(T::Multiply, b.un(T::OneMinus, a), b.un(T::OneMinus, e)));
    const int mask   = b.node(T::Lerp);
    b.link(both, 0, mask, 0);
    b.link(either, 0, mask, 1);
    b.link(b.op(T::Greater, state, b.k(0.5f), /*x*/0), 0, mask, 2);

    const int out     = b.output(MatBlendMode::Translucent);
    const int color   = b.node(T::VertexColor);
    const int outline = b.un(T::Saturate, b.op(T::Add, b.node(T::BorderDistance), b.k(0.5f)));
    b.link(color, 0, out, kOutBaseColor);
    // z = the fill colour's alpha: Vertex Color is rgb only.
    b.link(b.op(T::Multiply, b.op(T::Multiply, mask, outline), state, 0, /*z*/2),
           0, out, kOutOpacity);
    return canonical(std::move(b.g));
}

std::string uiRadialFillMaterialPath() { return "mem://ui-radial-fill"; }

const char* uiEffectMaterialName(UIEffectMaterial m)
{
    static constexpr const char* kNames[] = { "UI_Sheen", "UI_Pulse", "UI_Glow", "UI_Dissolve",
                                              "UI_Glass", "UI_Stripes", "UI_Scanlines", "UI_Ripple",
                                              "UI_Spinner", "UI_Wipe", "UI_InnerShadow" };
    static_assert(sizeof(kNames) / sizeof(*kNames) == static_cast<size_t>(UIEffectMaterial::COUNT),
                  "uiEffectMaterialName table out of step with UIEffectMaterial");
    const size_t i = static_cast<size_t>(m);
    return i < static_cast<size_t>(UIEffectMaterial::COUNT) ? kNames[i] : kNames[0];
}

std::string uiEffectMaterialPath(UIEffectMaterial m)
{
    return std::string("Engine/Materials/") + uiEffectMaterialName(m) + ".hasset";
}

std::vector<std::string> uiEffectMaterialParams(UIEffectMaterial m)
{
    switch (m)
    {
    case UIEffectMaterial::Sheen:    return { "Speed", "Width", "Strength" };
    case UIEffectMaterial::Pulse:    return { "Speed", "Min" };
    case UIEffectMaterial::Glow:     return { "Width", "Strength", "Idle", "Glow Color" };
    case UIEffectMaterial::Dissolve: return { "Amount", "Scale" };
    case UIEffectMaterial::Glass:       return { "Blur", "Tint" };
    case UIEffectMaterial::Stripes:     return { "Speed", "Size", "Strength" };
    case UIEffectMaterial::Scanlines:   return { "Spacing", "Strength", "Speed" };
    case UIEffectMaterial::Ripple:      return { "Speed", "Spacing", "Strength" };
    case UIEffectMaterial::Spinner:     return { "Speed", "Thickness" };
    case UIEffectMaterial::Wipe:        return { "Amount", "Softness" };
    case UIEffectMaterial::InnerShadow: return { "Width", "Strength" };
    default:                         return {};
    }
}

MaterialGraph buildUIEffectMaterial(UIEffectMaterial m)
{
    switch (m)
    {
    case UIEffectMaterial::Pulse:    return pulse();
    case UIEffectMaterial::Glow:     return glow();
    case UIEffectMaterial::Dissolve: return dissolve();
    case UIEffectMaterial::Glass:       return glass();
    case UIEffectMaterial::Stripes:     return stripes();
    case UIEffectMaterial::Scanlines:   return scanlines();
    case UIEffectMaterial::Ripple:      return ripple();
    case UIEffectMaterial::Spinner:     return spinner();
    case UIEffectMaterial::Wipe:        return wipe();
    case UIEffectMaterial::InnerShadow: return innerShadow();
    case UIEffectMaterial::Sheen:
    default:                         return sheen();
    }
}

} // namespace HE
