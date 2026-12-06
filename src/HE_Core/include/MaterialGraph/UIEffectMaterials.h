#pragma once

// The engine's ready-made UI materials (Thema 342): a sheen that sweeps across
// an element, a pulse, an edge glow that comes up on hover, a dissolve. Finished
// MATERIALS, where Engine/MaterialFunctions holds the parts one builds a
// material from — these are what somebody picks in a widget's Material slot
// without opening the material editor at all.
//
// Built here and not inside mat_gen, for the reason WeatherMaterialFunctions.h
// gives: the generator, the tests and (later) the designer's effect list all
// have to compile against the SAME graph, and a graph that only exists inside a
// tool's main.cpp can be tested by nobody.
//
// Three rules each of them follows:
//  1. FLAT. No Function Call, no texture: the graph has to compile with no
//     ContentManager behind it, and an engine material must not depend on a file
//     a project may not have.
//  2. ONLY NODES THE SOFTWARE RENDERER RUNS (matCpuSupports). An application
//     without Advanced Shader Effects gets the same picture.
//  3. THE ELEMENT'S OWN COLOUR IS THE BASE (Vertex Color). Putting one of these
//     on a red button gives a red button with the effect, not a white one.

#include <MaterialGraph/MaterialGraph.h>
#include <Types/UUID.h>

#include <cstdint>
#include <string>
#include <vector>

namespace HE
{

// ORDER IS IDENTITY: mat_gen derives each file's UUID from its position after
// the four materials it already writes. Append, never reorder.
// Not here on purpose: gradient, border and drop shadow — those are properties
// every element already has (UIElement.h), and a material that repeats one is
// a second way to do the same thing.
enum class UIEffectMaterial : uint8_t
{
    Sheen = 0, Pulse, Glow, Dissolve,
    Glass,        // what is behind the element, blurred and tinted with its colour
    Stripes,      // diagonal stripes that run: a busy bar
    Scanlines,    // dark lines across, rolling: an old screen
    Ripple,       // rings that widen from the middle: a ping
    Spinner,      // an arc going round a ring: "loading"
    Wipe,         // the element uncovered from the left as Amount goes 0..1
    InnerShadow,  // darker towards its own outline: pressed in
    COUNT
};

// "UI_Sheen" … — the asset's name and its file stem.
HE_API const char* uiEffectMaterialName(UIEffectMaterial m);
// "Engine/Materials/UI_Sheen.hasset" — what a widget's Material slot stores.
HE_API std::string uiEffectMaterialPath(UIEffectMaterial m);
// The knobs it exposes, by name. mat_gen fails when the generated shader's
// parameter block is not exactly this list.
HE_API std::vector<std::string> uiEffectMaterialParams(UIEffectMaterial m);

HE_API MaterialGraph buildUIEffectMaterial(UIEffectMaterial m);

// ── The material behind an element's state effects ───────────────────────────
// UIStateEffect's glow, sheen and desaturate need a shader; this is the graph
// that does them, driven by Element State, for the four states in `fx`
// (UIElement::stateEffects). Never a file: WidgetManager::resolveElementAssets
// registers it under the path below when an element first needs it.
struct UIStateEffect;
HE_API MaterialGraph buildUIStateEffectMaterial(const UIStateEffect* fx);
// The virtual path that material lives under; empty when none of the four
// states needs a shader. Equal settings give equal paths, so they share it.
HE_API std::string uiStateEffectMaterialPath(const UIStateEffect* fx);
// The numbers of those states as the material's parameters. Which settings are
// on is the graph's SHAPE; how strong and what colour are parameters, so every
// element with the same effects on the same states has the same shader source
// (one pipeline) whatever its numbers are, and a dragged value compiles nothing.
// All settings of all states are listed; `used` is false for one that is off
// (not in the graph `fx` builds — write its 0 where an older shape still has it).
struct UIStateEffectParam { std::string name; float value[4]; bool used; };
HE_API std::vector<UIStateEffectParam> uiStateEffectMaterialParams(const UIStateEffect* fx);

// ── The material behind a ProgressBar's radial fill ──────────────────────────
// One for every bar: the amount and the start angle ride on the fill quad
// (UIRenderObject::uiState.x / .y), so a cooldown counting down compiles
// nothing. Registered like the one above, never a file.
HE_API MaterialGraph buildUIRadialFillMaterial();
HE_API std::string uiRadialFillMaterialPath();

} // namespace HE
