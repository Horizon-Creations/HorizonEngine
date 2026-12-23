// What the tools write a material graph with: mat_gen and the vegetation generator.
#pragma once

#include <MaterialGraph/MaterialGraph.h>

#include <cstdio>
#include <initializer_list>
#include <vector>

namespace HE::MatBuild
{

constexpr float kColStep = 230.0f;
constexpr float kRowStep = 110.0f;

using T = MatNodeType;

// An output pin: node id + which of its outputs. Every node but Split RGBA has
// one, so a bare node id converts.
struct Pin
{
    int n = 0, p = 0;
    Pin() = default;
    Pin(int node, int pin = 0) : n(node), p(pin) {}
};

// ── The builder ──────────────────────────────────────────────────────────────
// MaterialGraph with shorter names and a canvas position per node — not a
// second graph model. A failed link is remembered rather than ignored: connect()
// refuses an out-of-range pin, and a graph that silently lost a wire still
// generates a shader, just the wrong one.
struct Mb
{
    MaterialGraph g;
    bool ok = true;

    int node(T type, float col, float row)
    {
        return g.addNode(type, col * kColStep, row * kRowStep);
    }

    void link(Pin src, int dst, int dstPin)
    {
        if (!g.connect(src.n, src.p, dst, dstPin))
        {
            std::fprintf(stderr, "  link %d.%d -> %d.%d refused\n", src.n, src.p, dst, dstPin);
            ok = false;
        }
    }

    // A baked literal: a constant of the MATERIAL (a tau, an epsilon, a shape
    // factor), never a knob — a knob is a Param node.
    int k(float v, float col, float row)
    {
        const int id = node(T::ConstFloat, col, row);
        g.findNode(id)->p[0] = v;
        return id;
    }

    int un(T type, Pin a, float col, float row)
    {
        const int id = node(type, col, row);
        link(a, id, 0);
        return id;
    }

    int op(T type, Pin a, Pin b, float col, float row)
    {
        const int id = node(type, col, row);
        link(a, id, 0);
        link(b, id, 1);
        return id;
    }

    int op3(T type, Pin a, Pin b, Pin c, float col, float row)
    {
        const int id = node(type, col, row);
        link(a, id, 0);
        link(b, id, 1);
        link(c, id, 2);
        return id;
    }

    // Fractal noise on the integer hash (heFbmI): the float hash of the plain Fbm
    // node loses its low bits at large world coordinates and rounds differently
    // per GPU, which a water surface made of nothing BUT noise slopes would show.
    // The integer hash gives the same field on all five backends.
    int fbm(Pin uv, Pin scale, float col, float row)
    {
        const int id = op(T::Fbm, uv, scale, col, row);
        g.findNode(id)->p[0] = 1.0f;
        return id;
    }

    // Balanced sum: a long left-leaning Add chain would make the codegen's
    // recursion (emitNode, one frame per level) as deep as the term count.
    Pin sum(std::vector<Pin> v, float col, float row)
    {
        while (v.size() > 1)
        {
            std::vector<Pin> next;
            for (size_t i = 0; i + 1 < v.size(); i += 2)
                next.push_back(Pin{ op(T::Add, v[i], v[i + 1], col, row + 0.5f * static_cast<float>(i)) });
            if (v.size() & 1) next.push_back(v.back());
            v = next;
            col += 1.0f;
        }
        return v.front();
    }

    // An exposed parameter. Group and tooltip travel with the slot into the
    // material (graphParamGroups / graphParamTooltips) — the Material Editor's
    // panel shows them today, so the meaning of a packed Vec4's components is
    // written down where a user can find it. A Float gets a slider range.
    int param(T type, const char* name, std::initializer_list<float> v,
              const char* group, const char* tip, float row,
              float sliderMin = 0.0f, float sliderMax = 0.0f)
    {
        const int id = node(type, 0, row);
        MatGraphNode& n = *g.findNode(id);
        n.s       = name;
        n.group   = group;
        n.tooltip = tip;
        int i = 0;
        for (float f : v) n.p[i++] = f;
        if (type == T::ParamFloat) { n.p[1] = sliderMin; n.p[2] = sliderMax; }
        return id;
    }

    void comment(const char* text, float col, float row, float cols, float rows)
    {
        MatGraphComment c;
        c.id   = g.nextId++;
        c.text = text;
        c.x = col * kColStep - 20.0f;  c.y = row * kRowStep - 40.0f;
        c.w = cols * kColStep;         c.h = rows * kRowStep;
        g.comments.push_back(c);
    }
};

} // namespace HE::MatBuild
