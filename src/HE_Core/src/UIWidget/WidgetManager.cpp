#include <UIWidget/WidgetManager.h>
#include <HorizonCode/HcCompiledLoader.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <MaterialGraph/MaterialGraph.h>   // matGlslUsesTime
#include <MaterialGraph/UIEffectMaterials.h>   // the material behind an element's state effects
#include <Renderer/UIFont.h>
#include <UIWidget/UIShortcut.h>  // a menu entry's chord, parsed out of its text
#include <UIWidget/UILayoutScope.h>  // one layout pass per widget in extract and the hit test
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <cmath>      // std::abs — the border stamp compares rects
#include <functional> // std::function — the tab order walks the tree recursively
#include <limits>     // the sort key an un-indexed element gets in the tab order
#include <mutex>      // the element-handle table (elementHandle)

namespace
{
	// Sort key inside one widget: layer (major) + nesting depth (minor), the
	// same rule (and the same formula, HE::uiSortKey) the entity UI path
	// uses — children draw over their parents. Only the depth walk differs:
	// a widget tree nests by parentId, the entity path by HierarchyComponent.
	int elementSortKey(const HE::UIWidgetTree& tree, const HE::UIElement& e)
	{
		int depth = 0;
		for (const HE::UIElement* c = &e; c->parentId != 0 && depth < 255; ++depth)
		{
			const HE::UIElement* p = tree.find(c->parentId);
			if (!p) break;
			c = p;
		}
		return HE::uiSortKey(e.layer, depth);
	}

	// The first element on the way up from `elemId` (itself included) for which
	// `pred` holds, or nullptr. Bounded by the element count + 1 rather than a
	// fixed depth, so a parent cycle in a hand-edited file ends the walk and a
	// deep but honest chain is not cut short.
	template <class Pred>
	const HE::UIElement* firstAncestorWhere(const HE::UIWidgetTree& tree, int elemId, Pred pred)
	{
		int guard = 0;
		for (const HE::UIElement* e = tree.find(elemId);
		     e && guard++ < static_cast<int>(tree.elements.size()) + 1;
		     e = tree.find(e->parentId))
		{
			if (pred(*e)) return e;
			if (e->parentId == 0) break;
		}
		return nullptr;
	}

	// A rect in a canvas's units, in the pixels of the render target: the four
	// products the hit tests and the draw all need, written once so they cannot
	// drift apart.
	HE::UIWidgetRect toPixelRect(const HE::UIWidgetRect& r, const HE::UIWidgetCanvas& canvas)
	{
		return { r.x * canvas.scaleX, r.y * canvas.scaleY,
		         r.w * canvas.scaleX, r.h * canvas.scaleY };
	}

	struct AnyWidget
	{
		template <class T> bool operator()(const T&) const { return true; }
	};

	// The visible widgets of one window, ordered by zOrder, ties in creation
	// order (stable): topmost first for the pointer and the keyboard, bottom
	// first for the draw. `keep` narrows it further. A template because Instance
	// is private to WidgetManager.
	template <class Vec, class Keep = AnyWidget>
	auto widgetsByZ(Vec& all, uint32_t windowId, bool topFirst, Keep keep = Keep{})
	{
		using Ptr = decltype(&all.front());
		std::vector<Ptr> sorted;
		sorted.reserve(all.size());
		for (auto& w : all)
			if (w.visible && w.windowId == windowId && keep(w)) sorted.push_back(&w);
		std::stable_sort(sorted.begin(), sorted.end(),
			[topFirst](Ptr a, Ptr b)
			{ return topFirst ? a->zOrder > b->zOrder : a->zOrder < b->zOrder; });
		return sorted;
	}

	// How many parents `e` has: how far down the tree it sits.
	int ancestorDepth(const HE::UIWidgetTree& tree, const HE::UIElement& e)
	{
		int depth = 0;
		firstAncestorWhere(tree, e.parentId, [&depth](const HE::UIElement&) { ++depth; return false; });
		return depth;
	}
}

WidgetManager::Instance* WidgetManager::find(int id)
{
	for (auto& w : m_instances) if (w.id == id) return &w;
	return nullptr;
}
const WidgetManager::Instance* WidgetManager::find(int id) const
{
	for (const auto& w : m_instances) if (w.id == id) return &w;
	return nullptr;
}

WidgetManager::Instance* WidgetManager::findByScript(HorizonCode::InstanceId scriptId)
{
	for (auto& w : m_instances) if (w.scriptId == scriptId) return &w;
	return nullptr;
}

WidgetManager::ScriptTarget WidgetManager::scriptTargetFor(const Instance& w, int elemId) const
{
	// Innermost first: nested embeds have larger offsets, and the last one whose
	// range contains this id is the deepest widget that owns it.
	for (auto it = w.embeds.rbegin(); it != w.embeds.rend(); ++it)
		if (elemId > it->idOffset && elemId <= it->idMax)
			return { it->scriptId, elemId - it->idOffset };
	return { w.scriptId, elemId };
}

WidgetManager::Instance* WidgetManager::resolveScriptOwner(HorizonCode::InstanceId scriptId,
                                                           int& idOffset)
{
	idOffset = 0;
	for (auto& w : m_instances)
	{
		if (w.scriptId == scriptId) return &w;
		for (const Instance::Embed& em : w.embeds)
			if (em.scriptId == scriptId) { idOffset = em.idOffset; return &w; }
	}
	return nullptr;
}

// The element called `name` INSIDE what `scriptId` stands for — the widget
// itself, or just the part of the host tree an embedded component occupies.
//
// The scoping is the whole point. A grafted component's elements live in the
// host's tree with their ids shifted, but they keep their NAMES, and a page
// that embeds two cards both containing a "Title" is the normal case rather
// than a strange one. Searching the whole tree would hand the first "Title" to
// everyone who asked, which is the id-offset trap wearing a different hat.
const HE::UIElement* WidgetManager::elementOfScript(HorizonCode::InstanceId scriptId,
                                                    const std::string& name)
{
	if (name.empty()) return nullptr;
	int off = 0;
	const Instance* w = resolveScriptOwner(scriptId, off);
	if (!w) return nullptr;
	// The embed's slice of the host tree, or the whole thing for the widget's
	// own graph. idMax is inclusive; 0 means "no upper bound".
	int lo = 0, hi = 0;
	for (const Instance::Embed& em : w->embeds)
		if (em.scriptId == scriptId) { lo = em.idOffset; hi = em.idMax; break; }
	for (const auto& ep : w->tree.elements)
	{
		if (!ep || ep->name != name) continue;
		if (ep->id <= lo) continue;
		if (hi > 0 && ep->id > hi) continue;
		return ep.get();
	}
	return nullptr;
}

// Host bindings shared by every widget: the central runtime owns the graph +
// variable state and hands back the InstanceId, so one binding set serves all
// widgets. Property access + show/hide resolve the widget from the id and act on
// its live tree / visibility. Variables are handled by the runtime, not here.
HorizonCode::HostBindings WidgetManager::makeBindings()
{
	HorizonCode::HostBindings b;
	b.getProperty = [this](HorizonCode::InstanceId id, int elem, const std::string& prop) -> HorizonCode::Value
	{
		// An embedded widget's graph knows its elements by the ids they had in
		// its own asset; the offset turns those into ids in the host tree.
		int off = 0;
		Instance* w = resolveScriptOwner(id, off);
		const HE::UIElement* e = w ? w->tree.find(elem + off) : nullptr;
		// getPropAny/setPropAny: base properties (Visible, Hit Testable,
		// Position, Size, Layer, Hover Cursor, Material, Font) plus the
		// type-specific ones — every property is both gettable and settable.
		return e ? HE::uiPropToHcValue(e->getPropAny(prop)) : HorizonCode::Value{};
	};
	b.setProperty = [this](HorizonCode::InstanceId id, int elem, const std::string& prop, const HorizonCode::Value& v)
	{
		int off = 0;
		Instance* w = resolveScriptOwner(id, off);
		HE::UIElement* e = w ? w->tree.find(elem + off) : nullptr;
		if (!e) return;
		e->setPropAny(prop, HE::uiHcValueToProp(v, e->getPropAny(prop).type));
		// Every property here is something the element draws with — text, colour,
		// position, visibility. This is the single busiest route by which a
		// script changes the picture, so it is the one that matters most for the
		// event-driven loop (see consumeVisualDirty).
		m_visualDirty = true;
		afterScriptWrite(*w, *e, prop);
	};
	// The same two through a reference, addressing the element by NAME. Same
	// resolution as above — the target's own script owner and offset — so a page
	// reaching into a component it embeds gets that component's elements, and
	// its local numbering never leaks out. A name that is not there reads as
	// nothing and writes nothing: a graph pointed at the wrong widget must not
	// be able to invent an element in it.
	b.getPropertyOn = [this](HorizonCode::InstanceId target, const std::string& elemName,
	                         const std::string& prop) -> HorizonCode::Value
	{
		const HE::UIElement* e = elementOfScript(target, elemName);
		return e ? HE::uiPropToHcValue(e->getPropAny(prop)) : HorizonCode::Value{};
	};
	b.setPropertyOn = [this](HorizonCode::InstanceId target, const std::string& elemName,
	                         const std::string& prop, const HorizonCode::Value& v)
	{
		int off = 0;
		Instance* w = resolveScriptOwner(target, off);
		HE::UIElement* e = const_cast<HE::UIElement*>(elementOfScript(target, elemName));
		if (!e || !w) return;
		e->setPropAny(prop, HE::uiHcValueToProp(v, e->getPropAny(prop).type));
		m_visualDirty = true;
		afterScriptWrite(*w, *e, prop);
	};
	// "Self" for an EMBEDDED widget is that widget, not the whole page it sits
	// on: showing itself shows its WidgetRef element, and nothing around it.
	auto setSelfVisible = [this](HorizonCode::InstanceId id, bool vis)
	{
		int off = 0;
		Instance* w = resolveScriptOwner(id, off);
		if (!w) return;
		m_visualDirty = true;
		// Hiding a whole widget from its own graph is hiding it, so it lets go
		// of any layer it was holding — see hideWidget for what the alternative
		// costs. An EMBEDDED widget hides only its own slot and holds nothing.
		if (off == 0 && !vis) releaseGrabsOf(w->id);
		if (off == 0) { w->visible = vis; return; }
		for (const Instance::Embed& em : w->embeds)
			if (em.scriptId == id)
				if (HE::UIElement* ref = w->tree.find(em.rootElem)) ref->visible = vis;
	};
	b.showSelf = [setSelfVisible](HorizonCode::InstanceId id){ setSelfVisible(id, true); };
	// An Event node's Element pin: the handle of the element in the host tree,
	// so it equals what Get Widget Element answers for the same name.
	b.elementHandle = [this](HorizonCode::InstanceId id, int elem) -> int
	{
		const int widget = widgetIdForScript(id);
		return widget && elem ? static_cast<int>(elementHandle(widget, hostElementId(id, elem))) : 0;
	};
	b.onEvent = [this](HorizonCode::InstanceId id, const char* event, int elem, const HorizonCode::Value& arg)
	{
		if (!m_scriptEventSink) return;
		const int widget = widgetIdForScript(id);
		if (!widget) return;
		m_scriptEventSink(widget, elem ? elementHandle(widget, hostElementId(id, elem)) : 0u, event, arg);
	};
	b.hideSelf = [setSelfVisible](HorizonCode::InstanceId id){ setSelfVisible(id, false); };
	return b;
}

// The in-memory material instances that hold an element's own parameter values
// (resolveElementAssets) all live under this path.
static const std::string kUiParamInstancePrefix = "mem://ui-material-params/";
// …and the ones kept per element (resolveElementAssets' ownKey).
static const std::string kUiOwnMaterialPrefix = "mem://ui-own/";

// A parameter the element does NOT set stays the material's: a script that
// changes it on the material at runtime (setMaterialParam) must still reach an
// element that fixed some other parameter. Nothing tells an instance that its
// parent's values moved, so the widget tick copies them. True when one changed.
static bool followMaterialOfParamInstance(ContentManager& content, HE::UUID id)
{
	MaterialAsset* inst = content.getMaterialMutable(id);
	if (!inst || (inst->path.compare(0, kUiParamInstancePrefix.size(), kUiParamInstancePrefix) != 0 &&
	              inst->path.compare(0, kUiOwnMaterialPrefix.size(), kUiOwnMaterialPrefix) != 0)) return false;
	const MaterialAsset* parent = content.getMaterial(content.idForPath(inst->parentMaterialPath));
	if (!parent) return false;
	// The parent was regenerated (other parameters, other shader): the full sync.
	if (parent->graphParamNames != inst->graphParamNames
	    || parent->shaderParamData.size() != inst->shaderParamData.size())
	{
		content.syncMaterialInstance(id);
		return true;
	}
	bool changed = false;
	for (size_t i = 0; i < inst->graphParamNames.size() && i * 4 + 3 < inst->shaderParamData.size(); ++i)
	{
		const auto& own = inst->instanceOverriddenParams;
		if (std::find(own.begin(), own.end(), inst->graphParamNames[i]) != own.end()) continue;
		for (size_t k = i * 4; k < i * 4 + 4; ++k)
			if (inst->shaderParamData[k] != parent->shaderParamData[k])
			{
				inst->shaderParamData[k] = parent->shaderParamData[k];
				changed = true;
			}
	}
	return changed;
}

void WidgetManager::refreshElementAssets(Instance& w, HE::UIElement& e)
{
	if (!m_content) return;
	std::string ownKey;
	if (!m_ownMaterialKey.empty()) ownKey = m_ownMaterialKey + "#" + std::to_string(e.id);
	const HE::UUID mid = resolveElementAssets(*m_content, e, ownKey.empty() ? nullptr : &ownKey);
	if (mid == HE::UUID{}) w.materials.erase(e.id);
	else                   w.materials[e.id] = mid;
}

// The materials kept per element (resolveElementAssets' ownKey): their path,
// and the values last written into them, so an unchanged element costs a lookup.
static std::unordered_map<std::string, std::string>& ownMaterials()
{
	static std::unordered_map<std::string, std::string> m;
	return m;
}

void WidgetManager::releaseOwnMaterials(ContentManager& content, const std::string& ownKeyPrefix)
{
	const std::string prefix = kUiOwnMaterialPrefix + ownKeyPrefix;
	auto& own = ownMaterials();
	for (auto it = own.begin(); it != own.end(); )
	{
		if (it->first.compare(0, prefix.size(), prefix) != 0) { ++it; continue; }
		if (const HE::UUID id = content.idForPath(it->first); id != HE::UUID{}) content.unloadAsset(id);
		it = own.erase(it);
	}
}

HE::UUID WidgetManager::resolveElementAssets(ContentManager& content, HE::UIElement& e,
                                             const std::string* ownKey)
{
	// Texture path → UUID, straight on the element: unlike the material (which
	// the backends look up per draw) the picture is part of what the element
	// emits, so render() needs it without a signature that knows about assets.
	e.textureAssetId = e.texture.empty() ? HE::UUID{} : content.loadAsset(e.texture);
	// …and its source size, which is what turns 9-slice margins in pixels into
	// the UVs the quads need. Unknown (not loaded) leaves 0 and the image draws
	// stretched rather than sliced wrongly.
	e.textureW = e.textureH = 0;
	if (e.textureAssetId != HE::UUID{})
		if (const TextureAsset* ta = content.getTexture(e.textureAssetId))
		{ e.textureW = ta->width; e.textureH = ta->height; }

	// Font path → baked atlas key (0 = shared default font).
	e.fontAtlasKey = 0;
	if (!e.font.empty())
	{
		const HE::UUID fid = content.loadAsset(e.font);
		if (const FontAsset* fa = fid == HE::UUID{} ? nullptr : content.getFont(fid);
		    fa && !fa->fontData.empty())
		{
			const float bakePx = fa->size > 0 ? (float)fa->size : 48.0f;
			e.fontAtlasKey = HE::UIFontCache::keyFor(fid.hi ^ fid.lo, fa->fontData, bakePx);
		}
	}
	// A radial ProgressBar's fill: one generated material for all of them, kept
	// on the element because it is drawn beside whatever material it has.
	if (auto* bar = HE::uiCast<HE::UIProgressBar>(&e); bar && bar->radial)
	{
		const std::string path = HE::uiRadialFillMaterialPath();
		bar->radialMaterialId = content.idForPath(path);
		if (bar->radialMaterialId == HE::UUID{})
		{
			MaterialAsset a;
			a.type          = HE::AssetType::Material;
			a.name          = "UI Radial Fill";
			a.path          = path;
			a.nodeGraphJson = HE::materialGraphToJson(HE::buildUIRadialFillMaterial());
			bar->radialMaterialId = content.registerMaterial(std::move(a));
			content.regenerateMaterialFromGraph(bar->radialMaterialId);
		}
	}
	// The parts' materials, on the element like the texture: render() puts each
	// on its own quad.
	for (HE::UIElement::PartMaterial& p : e.partMaterials)
		p.id = p.material.empty() ? HE::UUID{} : content.loadAsset(p.material);
	// Material path → UUID, which the caller keeps beside the element.
	if (!e.material.empty())
	{
		const HE::UUID base = content.loadAsset(e.material);
		if (e.materialParams.empty() || base == HE::UUID{}) return base;
		// The element's own parameter values: an in-memory INSTANCE of the
		// material that holds them. An instance and not a copy, so it has the
		// parent's shader (one pipeline for all of them) and follows the parent
		// when that is edited. Found by its path, which is the material plus
		// the values — two elements that say the same share one.
		// One per distinct set of values, kept for as long as the content
		// manager lives: a running widget's values are the authored ones, so
		// there are as many as the widgets say. The designer, where a drag
		// walks through values, passes `ownKey` and gets one per element.
		std::vector<const HE::UIElement::MaterialParam*> ps;
		for (const auto& p : e.materialParams) ps.push_back(&p);
		std::sort(ps.begin(), ps.end(), [](const auto* a, const auto* b) { return a->name < b->name; });
		std::string key = e.material;
		for (const auto* p : ps)
		{
			key += '|'; key += p->name;
			key.append(reinterpret_cast<const char*>(p->value), sizeof(p->value));
		}
		const std::string path = ownKey
			? kUiOwnMaterialPrefix + *ownKey + "/params"
			: kUiParamInstancePrefix + std::to_string(std::hash<std::string>{}(key))
			  + "-" + std::to_string(key.size());
		if (const HE::UUID known = content.idForPath(path); known != HE::UUID{})
		{
			if (!ownKey) return known;
			std::string& applied = ownMaterials()[path];
			if (applied == key) return known;
			// The element's one instance, rewritten: another parent, another
			// set of overridden names, other values.
			if (MaterialAsset* inst = content.getMaterialMutable(known))
			{
				inst->parentMaterialPath = e.material;
				inst->instanceOverriddenParams.clear();
				for (const auto* p : ps) inst->instanceOverriddenParams.push_back(p->name);
			}
			content.syncMaterialInstance(known);
			for (const auto* p : ps) content.setMaterialParam(known, p->name, p->value, 4);
			applied = key;
			return known;
		}
		if (ownKey) ownMaterials()[path] = key;
		MaterialAsset a;
		a.type               = HE::AssetType::Material;
		a.name               = "UI Material Parameters";
		a.path               = path;
		a.parentMaterialPath = e.material;
		for (const auto* p : ps) a.instanceOverriddenParams.push_back(p->name);
		const HE::UUID id = content.registerMaterial(std::move(a));
		content.syncMaterialInstance(id);
		for (const auto* p : ps) content.setMaterialParam(id, p->name, p->value, 4);
		return id;
	}

	// No material of its own: the one its state effects need (glow, sheen —
	// light drawn over it, see uiEmitElement), built here the first time
	// anything asks for these values and found by its path ever after. Never written to disk — the values on the
	// element are the source, and the graph is a function of them.
	if (!e.hasMaterialSlot()) return {};
	const std::string fxPath = HE::uiStateEffectMaterialPath(e.stateEffects);
	if (fxPath.empty()) return {};
	// `fxPath` IS the values (uiStateEffectMaterialPath), so it is also what
	// says whether the element's own material still shows them.
	const std::string path = ownKey ? kUiOwnMaterialPrefix + *ownKey + "/effects" : fxPath;
	if (const HE::UUID known = content.idForPath(path); known != HE::UUID{})
	{
		if (!ownKey) return known;
		std::string& applied = ownMaterials()[path];
		if (applied != fxPath)
		{
			// Other numbers are other parameter values; only a setting that
			// was off and is on now is not in the shader yet and builds it anew.
			const auto params = HE::uiStateEffectMaterialParams(e.stateEffects);
			const auto write = [&]
			{
				bool all = true;
				for (const auto& p : params)
					if (!content.setMaterialParam(known, p.name, p.value, 4) && p.used) all = false;
				return all;
			};
			if (!write())
			{
				if (MaterialAsset* m = content.getMaterialMutable(known))
					m->nodeGraphJson = HE::materialGraphToJson(HE::buildUIStateEffectMaterial(e.stateEffects));
				content.regenerateMaterialFromGraph(known);
				write();   // regenerating keeps the old values by name
			}
			applied = fxPath;
		}
		return known;
	}
	if (ownKey) ownMaterials()[path] = fxPath;
	MaterialAsset a;
	a.type          = HE::AssetType::Material;
	a.name          = "UI State Effects";
	a.path          = path;
	a.nodeGraphJson = HE::materialGraphToJson(HE::buildUIStateEffectMaterial(e.stateEffects));
	const HE::UUID id = content.registerMaterial(std::move(a));
	content.regenerateMaterialFromGraph(id);
	return id;
}

void WidgetManager::embedWidgetRefs(Instance& w, ContentManager& content,
                                    const std::vector<std::string>& rootChain)
{
	// A widget that embeds itself, directly or around a circle, would expand
	// forever. Both guards are cheap and both are needed: the chain catches the
	// circle, the depth catches an honest but absurd nesting.
	constexpr size_t kMaxDepth = 8;

	// ── Every reference carries its OWN ancestry ─────────────────────────────
	// This used to be one shared chain, pushed before recursing and popped
	// after. It read like a depth-first walk and was not one: the recursive call
	// re-scanned the WHOLE tree, so it also met the siblings of the reference it
	// had just expanded — with that reference's path still on the chain.
	//
	// Two cards of the same component on one page was therefore enough: the
	// second one found the first's path in a chain it never descended through
	// and was refused as a circle, with its content silently dropped. A chain
	// that describes "what is currently open" answers a different question from
	// "what am I inside of", and only the second one is a circle.
	struct Pending { int refId; std::vector<std::string> chain; };
	std::vector<Pending> queue;
	for (const auto& ep : w.tree.elements)
		if (ep && ep->type() == HE::UIWidgetType::WidgetRef)
			queue.push_back({ ep->id, rootChain });

	for (size_t qi = 0; qi < queue.size(); ++qi)
	{
		const int refId = queue[qi].refId;
		// A COPY, not a reference into `queue`: the loop below pushes into it,
		// and a vector that grows moves what it holds — a reference taken here
		// would be read after the move.
		const std::vector<std::string> chain = queue[qi].chain;
		auto* ref = HE::uiCast<HE::UIWidgetRef>(w.tree.find(refId));
		if (!ref || ref->embedded || ref->widgetPath.empty()) continue;

		if (chain.size() > kMaxDepth)
		{
			HE_LOG_ERROR(Widget, "Widget '%s' is nested more than %zu deep — that "
			                     "reference is left empty", ref->widgetPath.c_str(), kMaxDepth);
			continue;
		}
		if (std::find(chain.begin(), chain.end(), ref->widgetPath) != chain.end())
		{
			HE_LOG_ERROR(Widget, "Widget '%s' embeds itself (directly or in a circle) — "
			                     "that reference is left empty", ref->widgetPath.c_str());
			continue;
		}

		const HE::UUID id = content.loadAsset(ref->widgetPath);
		const UIWidgetAsset* asset = id == HE::UUID{} ? nullptr : content.getWidget(id);
		if (!asset)
		{
			HE_LOG_WARN(Widget, "WidgetRef: no widget asset at '%s'", ref->widgetPath.c_str());
			continue;
		}
		HE::UIWidgetTree sub;
		if (!HE::uiWidgetTreeFromJson(asset->treeJson, sub))
		{
			HE_LOG_ERROR(Widget, "WidgetRef: unreadable tree in '%s'", ref->widgetPath.c_str());
			continue;
		}

		// What this copy was told, written in BEFORE the renumbering below: the
		// declarations address elements by the ids they carry in their own
		// asset, and one line further down those ids mean something else.
		if (!ref->paramValues.empty() &&
		    HE::uiApplyWidgetParams(sub, ref->paramValues) == 0)
			// Every value dropped means the component no longer declares any of
			// them — it was rebuilt, or this ref was pointed at a different
			// widget. Silence here looks exactly like a component that ignores
			// what it is told, which is the hardest kind of nothing to explain.
			HE_LOG_WARN(Widget, "WidgetRef '%s': none of its %d set parameters are "
			                    "declared by that widget any more — it will show its "
			                    "own defaults", ref->widgetPath.c_str(),
			            (int)ref->paramValues.size());

		// Renumber into this tree. The offset is the host's nextId - 1, so a
		// local id 1 becomes the host's next free id; two copies of the same
		// widget therefore never share an element id.
		const int offset = w.tree.nextId - 1;
		Instance::Embed em;
		em.rootElem = refId;
		em.idOffset = offset;
		em.idMax    = offset;
		for (auto& sp : sub.elements)
		{
			if (!sp) continue;
			sp->id += offset;
			// A root of the embedded asset hangs under the ref element; anything
			// else keeps its parent, shifted.
			sp->parentId = sp->parentId == 0 ? refId : sp->parentId + offset;
			em.idMax = std::max(em.idMax, sp->id);
			w.tree.elements.push_back(std::move(sp));
		}
		w.tree.nextId = em.idMax + 1;

		// Its logic runs as its own instance, exactly like a top-level widget's
		// — same compiled-first lookup, same class identity by asset path.
		HorizonCode::Graph graph;
		if (!asset->graphJson.empty() && !HorizonCode::fromJson(asset->graphJson, graph))
			HE_LOG_ERROR(Widget, "WidgetRef '%s' has an unparsable graph — it will render "
			                     "but have no logic", ref->widgetPath.c_str());
		const HorizonCode::ClassIdentity cls{ ref->widgetPath, "Object" };
		if (auto compiled = m_designTime ? nullptr
		                                 : HorizonCode::compiledClasses().create(ref->widgetPath))
			em.scriptId = rt().addCompiled(std::move(compiled), makeBindings(), cls);
		else
			em.scriptId = rt().add(std::move(graph), makeBindings(), cls);

		// Its animations come with it, unchanged. Their tracks name elements by
		// the LOCAL ids of the asset they were authored in, and em.idOffset is
		// what turns those into this tree's — the same translation its graph's
		// element references get, and for the same reason.
		em.animations = sub.animations;

		w.embeds.push_back(em);
		ref->embedded = true;
		// What its elements measure in, and by which rule that meets this slot.
		// Without it a widget authored for 1920x1080 dropped into a 400x300 slot
		// would keep its absolute offsets and hang out of its own frame.
		ref->contentW    = sub.canvasWidth;
		ref->contentH    = sub.canvasHeight;
		ref->contentMode = sub.scaleMode;

		// ── What the page put INTO the component (NamedSlot) ─────────────────
		// The children the page authored under this reference keep their host
		// ids (at or below `offset`) and are moved into the component's slots:
		// the slot whose name is the child's, or — when the component has only
		// one — that one whatever the child is called. A component with no slot
		// leaves them where they are, drawn over it, and says so once; a child
		// no slot is named after goes into the first slot, and says so too.
		{
			std::vector<HE::UINamedSlot*> slots;
			for (const auto& ep : w.tree.elements)
				if (ep && ep->id > offset && ep->id <= em.idMax)
					if (auto* ns = HE::uiCast<HE::UINamedSlot>(ep.get()))
						slots.push_back(ns);
			std::vector<HE::UIElement*> given;
			for (const auto& ep : w.tree.elements)
				if (ep && ep->parentId == refId && ep->id <= offset) given.push_back(ep.get());
			if (!given.empty() && slots.empty())
				HE_LOG_WARN(Widget, "WidgetRef '%s' has %d children of its own, but that "
				                    "widget has no NamedSlot to put them in — they are "
				                    "drawn over it", ref->widgetPath.c_str(),
				            static_cast<int>(given.size()));
			for (HE::UIElement* child : given)
			{
				if (slots.empty()) break;
				HE::UINamedSlot* target = nullptr;
				for (HE::UINamedSlot* s : slots) if (s->name == child->name) { target = s; break; }
				if (!target)
				{
					target = slots.front();
					if (slots.size() > 1)
						HE_LOG_WARN(Widget, "WidgetRef '%s': child '%s' names no slot of that "
						                    "widget (it has %d) — it goes into '%s'",
						            ref->widgetPath.c_str(), child->name.c_str(),
						            static_cast<int>(slots.size()), target->name.c_str());
				}
				child->parentId   = target->id;
				target->filled    = true;
				target->ownIdFloor = offset + 1;
			}
		}

		// …and the widget it just brought in may embed further widgets. ONLY the
		// elements this graft added are queued, each with THIS reference's
		// ancestry plus this reference — which is what makes the chain describe
		// where a reference sits rather than what happens to be in flight.
		{
			std::vector<std::string> childChain = chain;
			childChain.push_back(ref->widgetPath);
			for (const auto& ep : w.tree.elements)
				if (ep && ep->id > offset && ep->id <= em.idMax &&
				    ep->type() == HE::UIWidgetType::WidgetRef)
					queue.push_back({ ep->id, childChain });
		}
	}
}

int WidgetManager::createWidget(ContentManager& content, const std::string& assetPath,
                                const HorizonCode::SpawnValues* spawn)
{
	m_content = &content; // kept for runtime Material/Font re-resolution
	// What the row templates say their columns are is parsed once per path and
	// then kept — and the designer's preview creates its widgets on the SAME
	// manager it destroyed them on. Without this, renaming a cell in a row
	// template and running the preview again shows the old column title until
	// somebody restarts the editor, which is the hardest kind of stale to
	// explain. Cleared here and not per row: a graft goes through
	// graftChildRef, so this costs one re-read per widget that is created.
	m_columnInfo.clear();
	const HE::UUID assetId = content.loadAsset(assetPath);
	const UIWidgetAsset* asset = content.getWidget(assetId);
	if (!asset)
	{
		HE_LOG_WARN(Widget, "%s",
			("WidgetManager: widget asset not found: " + assetPath).c_str());
		return 0;
	}

	Instance w;
	w.assetPath = assetPath;
	if (!HE::uiWidgetTreeFromJson(asset->treeJson, w.tree))
	{
		HE_LOG_ERROR(Widget, "%s",
			("WidgetManager: invalid widget tree JSON in " + assetPath).c_str());
		return 0;
	}
	HorizonCode::Graph graph;
	if (!asset->graphJson.empty() && !HorizonCode::fromJson(asset->graphJson, graph))
		// Widget shows up but is completely inert — the exact symptom of a broken
		// graph, previously with nothing in the log to say so.
		HE_LOG_ERROR(Widget, "Widget '%s' has an unparsable HorizonCode graph — it will "
		                     "render but have no logic", assetPath.c_str());

	// Asked of registerInstance, not of the graph: the graph is moved into the
	// runtime there, and only there is it known whether the compiled class won.
	const char* logicKind = registerInstance(content, w, std::move(graph));
	m_instances.push_back(std::move(w));

	// Fire Construct AFTER the widget is in m_instances, so host callbacks can
	// resolve it by scriptId during construction.
	//
	// Everything still needed is COPIED OUT FIRST, because Construct runs user
	// graph code and that code may create or destroy widgets — and m_instances is
	// a plain vector, so a single Create Widget inside a Construct reallocates it
	// and any reference into it points at freed memory. A page widget that builds
	// its own sub-widget is the ordinary case here, not an exotic one, which is
	// why this was reachable without anything unusual happening.
	const int                     widgetId = m_instances.back().id;
	const HorizonCode::InstanceId scriptId = m_instances.back().scriptId;
	std::vector<HorizonCode::InstanceId> embedScripts;
	embedScripts.reserve(m_instances.back().embeds.size());
	for (const Instance::Embed& em : m_instances.back().embeds)
		embedScripts.push_back(em.scriptId);

	HE_LOG_INFO(Widget, "Created widget '%s' (id %d, %zu element(s), %s logic)",
	            assetPath.c_str(), widgetId, m_instances.back().tree.elements.size(),
	            logicKind);
	// Expose on Spawn: what the creator handed in, on the widget itself, before
	// any of its own code runs — so a PreConstruct that writes "Score: " + score
	// shows the creator's score in the first picture, as in UMG (§6.2). The
	// variables were seeded with their defaults in registerInstance, so these
	// land on top. Not in registerInstance: the designer's run has no creator.
	if (spawn)
		for (const HorizonCode::SpawnValue& sv : *spawn)
			if (!rt().setPublicVariable(scriptId, sv.name, sv.value))
				// The caller's pins are a mirror from when it was last opened;
				// the widget has since renamed or hidden this one.
				HE_LOG_WARN(Widget, "Create Widget '%s': '%s' is no public variable of the "
				                    "widget (renamed or made private?) — value skipped",
				            assetPath.c_str(), sv.name.c_str());
	// Two phases over the whole family. PreConstruct first, for the host and
	// every embed: each sets its own values and loads its own data. Only then
	// Construct, so a Construct that calls into an embed finds it initialized
	// (docs/widget-pre-construct-design.md). Both after theme/text/materials,
	// so what PreConstruct sets is not overwritten by them. A widget that
	// destroys itself in PreConstruct simply misses its Construct: the fire
	// finds no instance and does nothing.
	rt().firePreConstruct(scriptId);
	for (const HorizonCode::InstanceId embed : embedScripts)
		rt().firePreConstruct(embed);
	rt().fireConstruct(scriptId);
	// Embedded widgets construct too, innermost last — an embed may only be
	// spoken to once the widget holding it has run its own Construct.
	for (const HorizonCode::InstanceId embed : embedScripts)
		rt().fireConstruct(embed);
	// A new widget is a new picture, and in an app nothing else asks for one:
	// the frame is only drawn when something says it changed (A2).
	m_visualDirty = true;
	return widgetId;
}

// Everything createWidget does between "the tree and graph are read" and "the
// instance is in m_instances" — shared with the designer's design-time run, so
// the two can never build a widget differently (embeds, theme, text, assets,
// script registration). The caller moves `w` into m_instances afterwards.
const char* WidgetManager::registerInstance(ContentManager& content, Instance& w,
                                            HorizonCode::Graph graph)
{
	const std::string& assetPath = w.assetPath;
	// Graft in every embedded widget FIRST: what they bring is part of this
	// tree from here on, so material/font resolution below covers it too.
	{
		embedWidgetRefs(w, content, { assetPath });
	}

	// A widget asset may name its OWN theme, overriding the application's for
	// this instance and everything grafted into it. Loaded before the theme is
	// applied, obviously, and left null when the asset names none or the theme
	// cannot be read — an unreadable override falls back to the application's
	// rather than to nothing, which would be a widget drawn in white.
	if (!w.tree.themeAsset.empty())
	{
		const HE::UUID themeId = content.loadAsset(w.tree.themeAsset);
		const ThemeAsset* ta = themeId == HE::UUID{} ? nullptr : content.getTheme(themeId);
		if (ta)
		{
			auto t = std::make_shared<HE::UITheme>();
			// Parsed from a copy of the JSON, not from the asset's own string: the
			// getter points into the manager's dense vector and any load below
			// would move it.
			const std::string json = ta->json;
			if (HE::uiThemeFromJson(json, *t)) w.theme = std::move(t);
		}
		if (!w.theme)
			HE_LOG_WARN(UI, "Widget '%s' names theme '%s', which could not be read",
			            assetPath.c_str(), w.tree.themeAsset.c_str());
	}

	// Whatever this widget bound to a theme role takes the theme's colour now,
	// before anything looks at it. Assignment, not lookup-at-draw: from here on
	// the runtime, the designer and the thumbnails all read plain fields.
	HE::uiApplyTheme(w.tree, themeFor(w), themeMode());
	// …and its bound text takes the current language, in the same breath and for
	// the same reason: a widget created after the language was switched must not
	// come up in the one it was authored in.
	HE::uiApplyTextCatalog(w.tree, m_catalog, m_language);

	// Resolve per-element material references once (paths → UUIDs) and bake each
	// element's Font asset → a stable atlas key its text emits with (0 = the
	// shared default font). Exactly the resolution refreshElementAssets does for
	// one element when a script changes Material/Font at runtime, so it is done
	// there and only there.
	for (const auto& e : w.tree.elements)
		refreshElementAssets(w, *e);

	// Register the widget's logic with the central runtime, which takes the graph
	// and seeds the private variable store from its declared defaults. The
	// runtime instance id doubles as the widget's public handle (widget id ==
	// scriptId), so a widget is a first-class Ref object. Packaged builds may
	// carry this widget's script compiled to native C++ (keyed by the same asset
	// path); a table miss runs the graph interpreted, exactly as before.
	// A widget's class key is its asset path, like any other class; it derives
	// from nothing (a widget lives outside the entity world), so it stays Object.
	// At design time never compiled: the class in the game library is older
	// than the graph somebody is editing right now.
	const HorizonCode::ClassIdentity widgetCls{ assetPath, "Object" };
	// What kind of logic this widget got — decided HERE, before the graph is
	// moved into the runtime: a moved-from graph has no nodes left to ask about
	// (the log said "compiled/no" for every interpreted widget).
	const char* logicKind = "no";
	if (auto compiled = m_designTime ? nullptr : HorizonCode::compiledClasses().create(assetPath))
	{
		logicKind = "compiled";
		w.scriptId = rt().addCompiled(std::move(compiled), makeBindings(), widgetCls);
	}
	else
	{
		if (!graph.nodes.empty()) logicKind = "interpreted";
		w.scriptId = rt().add(std::move(graph), makeBindings(), widgetCls);
	}
	w.id = (int)w.scriptId;
	return logicKind;
}

// Same value, compared the way its type means it. UIPropValue carries every
// type's field at once, so comparing all of them would call two equal Colors
// different because of a stale `f` nobody reads.
bool WidgetManager::samePropValue(const HE::UIPropValue& a, const HE::UIPropValue& b)
{
	if (a.type != b.type) return false;
	switch (a.type)
	{
	case HE::UIPropType::Float:  return a.f == b.f;
	case HE::UIPropType::Int:    return a.i == b.i;
	case HE::UIPropType::Bool:   return a.b == b.b;
	case HE::UIPropType::Vec2:   return a.v2 == b.v2;
	case HE::UIPropType::Color:  return a.col == b.col;
	default:                     return a.s == b.s && a.list == b.list;
	}
}

WidgetManager::DesignTimeRun WidgetManager::runDesignTimePreConstruct(
	ContentManager& content, const std::string& assetPath,
	const HE::UIWidgetTree& tree, const HorizonCode::Graph& graph)
{
	DesignTimeRun out;
	m_content = &content;
	m_columnInfo.clear();
	// Built exactly like createWidget builds it, from the DOCUMENT handed in
	// rather than the saved asset: the designer shows what is being edited.
	m_designTime = true;
	Instance w;
	w.assetPath = assetPath;
	w.tree = tree;
	registerInstance(content, w, graph);
	m_designTime = false;
	m_instances.push_back(std::move(w));

	const int                     widgetId = m_instances.back().id;
	const HorizonCode::InstanceId scriptId = m_instances.back().scriptId;
	std::vector<HorizonCode::InstanceId> scripts{ scriptId };
	for (const Instance::Embed& em : m_instances.back().embeds)
	{
		scripts.push_back(em.scriptId);
		out.embeds.push_back({ em.rootElem, em.idOffset });
	}
	// What the tree is BEFORE any graph ran: theme and language are already in
	// it, so they cannot read as something PreConstruct did. A copy, because
	// PreConstruct may create widgets on this manager and move m_instances.
	const HE::UIWidgetTree before = m_instances.back().tree;

	// PreConstruct and nothing else — no Construct, no tick, no Destruct.
	for (const HorizonCode::InstanceId id : scripts) rt().firePreConstruct(id);

	if (const Instance* after = find(widgetId))
	{
		out.created = true;
		for (const auto& ep : after->tree.elements)
		{
			if (!ep) continue;
			const HE::UIElement* old = before.find(ep->id);
			if (!old || old->type() != ep->type()) continue;   // made by the graph
			for (const HE::UIPropDesc& d : ep->allProperties())
			{
				const HE::UIPropValue now = ep->getPropAny(d.name);
				if (!samePropValue(now, old->getPropAny(d.name)))
					out.writes.push_back({ ep->id, d.name, now });
			}
		}
	}
	// Gone without a word: remove, not destroy, so no Destruct runs either.
	// The scripts first (they act on the tree), then the instance.
	for (auto it = scripts.rbegin(); it != scripts.rend(); ++it) rt().remove(*it);
	m_instances.erase(std::remove_if(m_instances.begin(), m_instances.end(),
		[widgetId](const Instance& i){ return i.id == widgetId; }), m_instances.end());
	return out;
}

void WidgetManager::setTheme(const HE::UITheme& theme)
{
    m_theme = theme;
    // themeFor, not m_theme: an instance whose asset named its own theme keeps
    // it. The MODE is the application's either way — light and dark is a
    // decision about the machine, not about one widget.
    for (Instance& w : m_instances) HE::uiApplyTheme(w.tree, themeFor(w), themeMode());
    m_visualDirty = true;
}

void WidgetManager::setThemePreference(HE::UIThemePreference pref)
{
    if (pref >= HE::UIThemePreference::COUNT) return;
    const HE::UIThemeMode before = themeMode();
    m_themePref = pref;
    // Only redraw when the RESULT changed: asking for Dark on a dark desktop
    // that was already following the system changes nothing on screen, and an
    // event-driven application should not wake up for it.
    if (themeMode() == before) return;
    // themeFor, not m_theme: an instance whose asset named its own theme keeps
    // it. The MODE is the application's either way — light and dark is a
    // decision about the machine, not about one widget.
    for (Instance& w : m_instances) HE::uiApplyTheme(w.tree, themeFor(w), themeMode());
    m_visualDirty = true;
}

void WidgetManager::setSystemThemeMode(HE::UIThemeMode mode)
{
    if (mode >= HE::UIThemeMode::COUNT || mode == m_systemMode) return;
    const HE::UIThemeMode before = themeMode();
    m_systemMode = mode;
    if (themeMode() == before) return;   // the preference overrides it anyway
    // themeFor, not m_theme: an instance whose asset named its own theme keeps
    // it. The MODE is the application's either way — light and dark is a
    // decision about the machine, not about one widget.
    for (Instance& w : m_instances) HE::uiApplyTheme(w.tree, themeFor(w), themeMode());
    m_visualDirty = true;
}

void WidgetManager::setTextCatalog(const HE::UITextCatalog& catalog)
{
	m_catalog = catalog;
	int written = 0;
	for (Instance& w : m_instances)
		written += HE::uiApplyTextCatalog(w.tree, m_catalog, m_language);
	// Only when something really changed. A catalog handed in a second time, or
	// one that translates nothing this application shows, must not wake an
	// event-driven window up — the same rule setThemePreference follows.
	if (written > 0) m_visualDirty = true;
}

void WidgetManager::setLanguage(const std::string& lang)
{
	if (lang == m_language) return;
	m_language = lang;
	int written = 0;
	for (Instance& w : m_instances)
		written += HE::uiApplyTextCatalog(w.tree, m_catalog, m_language);
	if (written > 0) m_visualDirty = true;
}

HorizonCode::InstanceId WidgetManager::addChild(ContentManager& content, int widgetId,
                                                const std::string& parentName,
                                                const std::string& assetPath)
{
	m_content = &content;
	Instance* w = find(widgetId);
	if (!w)
	{
		HE_LOG_WARN(Widget, "addChild: no widget with id %d", widgetId);
		return 0;
	}
	// By NAME, not by element id: the name is what the designer shows and what
	// the author can type into a graph. An id is a number nobody can look up.
	const HE::UIElement* parent = nullptr;
	for (const auto& ep : w->tree.elements)
		if (ep && ep->name == parentName) { parent = ep.get(); break; }
	if (!parent)
	{
		HE_LOG_WARN(Widget, "addChild: widget %d has no element named '%s'",
		            widgetId, parentName.c_str());
		return 0;
	}
	const HorizonCode::InstanceId child =
		graftChildRef(*w, content, parent->id, assetPath, /*rowIndex=*/-1);
	if (child != 0)
		HE_LOG_DEBUG(Widget, "addChild: '%s' under '%s' of widget %d (instance %llu)",
		             assetPath.c_str(), parentName.c_str(), widgetId,
		             static_cast<unsigned long long>(child));
	return child;
}

// The graft itself, with the parent already found. Split out of addChild because
// a list realizes its rows with exactly this and nothing else — if the two had
// their own copies, a row grafted by a list and a row grafted by a script would
// eventually differ in how they are themed, sized or constructed.
HorizonCode::InstanceId WidgetManager::graftChildRef(Instance& w, ContentManager& content,
                                                     int parentElem,
                                                     const std::string& assetPath,
                                                     int rowIndex)
{
	if (assetPath.empty())
	{
		HE_LOG_WARN(Widget, "%s", "addChild: no widget asset given");
		return 0;
	}

	// The new child is a WidgetRef under that parent, and then the ordinary graft
	// path does the rest — the same code an authored WidgetRef goes through, so
	// a runtime row and an authored one are the same thing by construction.
	auto ref = std::make_unique<HE::UIWidgetRef>();
	const int refId = w.tree.nextId++;
	ref->id       = refId;
	ref->parentId = parentElem;
	ref->name     = rowIndex >= 0 ? "Row" : "Child";
	ref->widgetPath = assetPath;
	// A list row is placed by the ITEM it shows, not by stacking (listSlotRect).
	ref->rowIndex = rowIndex;
	ref->rowBound = -1;      // never bound yet, whatever index it starts on
	// Inside a layout box only the size along the axis is read, and it is the
	// row's own height that should decide it. Filled in from the embedded
	// asset's canvas below, once it is known; until then the type's default.
	w.tree.elements.push_back(std::move(ref));

	const std::size_t embedsBefore = w.embeds.size();
	{
		// Seeded with THIS widget's own asset, exactly as createWidget seeds it:
		// grafting a widget into itself is the circle the guard exists for, and
		// an empty chain would let it through and expand until the depth cap.
		embedWidgetRefs(w, content, { w.assetPath });
	}
	if (w.embeds.size() == embedsBefore)
	{
		// The graft refused (missing asset, unreadable tree, a circle). Leave no
		// empty slot behind: a row that is not there must not take up space.
		w.tree.elements.erase(
			std::remove_if(w.tree.elements.begin(), w.tree.elements.end(),
				[refId](const std::unique_ptr<HE::UIElement>& e){ return e && e->id == refId; }),
			w.tree.elements.end());
		return 0;
	}

	// The embed the graft just made for THIS ref (a row may itself embed more,
	// which appended further entries — the one with rootElem == refId is ours).
	HorizonCode::InstanceId child = 0;
	for (std::size_t i = embedsBefore; i < w.embeds.size(); ++i)
		if (w.embeds[i].rootElem == refId) { child = w.embeds[i].scriptId; break; }
	if (child == 0) child = w.embeds[embedsBefore].scriptId;

	if (auto* placed = HE::uiCast<HE::UIWidgetRef>(w.tree.find(refId));
	    placed && placed->contentW > 0.0f && placed->contentH > 0.0f)
	{
		// The slot is as big as the row was authored — a row drawn for 400x48
		// takes 48 units in a vertical box rather than the ref type's 200. A LIST
		// row's height is the list's Row Height instead (listSlotRect), so only
		// its width is taken from the asset there.
		placed->sizeX = placed->contentW;
		if (rowIndex < 0) placed->sizeY = placed->contentH;
	}

	// The theme, then materials and fonts, for what just arrived — a row grafted
	// in at run time is themed like one that was there from the start, and by
	// the HOST widget's theme: what is grafted in becomes part of this instance,
	// so it wears what the instance wears. Only what arrived: the ref and the ids
	// the graft renumbered into this tree (see embedWidgetRefs). The rest of the
	// page was dressed already, and dressing it again per row would be quadratic
	// in rows and would undo what a script has set since.
	int lo = w.embeds[embedsBefore].idOffset, hi = w.embeds[embedsBefore].idMax;
	for (std::size_t i = embedsBefore + 1; i < w.embeds.size(); ++i)
	{
		lo = std::min(lo, w.embeds[i].idOffset);
		hi = std::max(hi, w.embeds[i].idMax);
	}
	const auto arrived = [&](const HE::UIElement& e)
	{ return e.id == refId || (e.id > lo && e.id <= hi); };
	const HE::UITheme& theme = themeFor(w);
	for (const auto& e : w.tree.elements)
		if (e && arrived(*e)) HE::uiApplyTheme(*e, theme, themeMode());
	// …and it speaks the language the instance speaks, for the same reason: a
	// row grafted in after a language switch must not come up in the one it was
	// authored in.
	for (const auto& e : w.tree.elements)
		if (e && arrived(*e)) HE::uiApplyTextCatalog(*e, m_catalog, m_language);
	for (const auto& e : w.tree.elements)
		if (e && e->id > 0 && arrived(*e)) refreshElementAssets(w, *e);

	// PreConstruct, then Construct, last, like createWidget does: the row is
	// fully in the tree before its own logic can look at it. The ids are copied
	// out first — both phases run user code that may create widgets, and that
	// reallocates m_instances under `w`.
	std::vector<HorizonCode::InstanceId> fresh;
	fresh.reserve(w.embeds.size() - embedsBefore);
	for (std::size_t i = embedsBefore; i < w.embeds.size(); ++i)
		fresh.push_back(w.embeds[i].scriptId);
	for (const HorizonCode::InstanceId id : fresh) rt().firePreConstruct(id);
	for (const HorizonCode::InstanceId id : fresh) rt().fireConstruct(id);
	m_visualDirty = true;
	return child;
}

HorizonCode::InstanceId WidgetManager::instanceOfChild(const Instance& w, int refElemId) const
{
	for (const Instance::Embed& em : w.embeds)
		if (em.rootElem == refElemId) return em.scriptId;
	return 0;
}

HorizonCode::InstanceId WidgetManager::childInstance(int widgetId,
                                                     const std::string& elementName) const
{
	const Instance* w = find(widgetId);
	if (!w || elementName.empty()) return 0;
	// The WidgetRef element that carries the name — the slot, not what is in it.
	// Its instance is the component's own script, which is what a reference to a
	// component MEANS: the same thing a list row hands out (listRow), and the
	// same thing Call Function and Get (Ref) expect on their Target.
	for (const auto& ep : w->tree.elements)
		if (ep && ep->name == elementName && ep->type() == HE::UIWidgetType::WidgetRef)
			return instanceOfChild(*w, ep->id);
	return 0;
}

namespace
{
	// The scripts of a widget in the order they must be destroyed: the embeds
	// that pass `keep`, innermost first (nested embeds have larger offsets), then
	// the host. An embedded script acts on the host's tree, so it must not
	// outlive the script that owns that tree. A template because Instance is
	// private to WidgetManager.
	template <class Inst, class Keep>
	void appendTeardownOrder(std::vector<HorizonCode::InstanceId>& out, const Inst& w,
	                         HorizonCode::InstanceId host, Keep keep)
	{
		for (auto it = w.embeds.rbegin(); it != w.embeds.rend(); ++it)
			if (keep(*it)) out.push_back(it->scriptId);
		out.push_back(host);
	}
}

bool WidgetManager::removeChild(int widgetId, HorizonCode::InstanceId child)
{
	Instance* w = find(widgetId);
	if (!w || child == 0) return false;
	const auto it = std::find_if(w->embeds.begin(), w->embeds.end(),
		[child](const Instance::Embed& em){ return em.scriptId == child; });
	if (it == w->embeds.end())
	{
		HE_LOG_WARN(Widget, "removeChild: widget %d has no child instance %llu",
		            widgetId, static_cast<unsigned long long>(child));
		return false;
	}

	// Everything that came in with it: the ref element it hangs under, and the
	// id RANGE the graft renumbered into this tree. Nested embeds live inside
	// that range too, so they are caught by the same test.
	const int rootElem = it->rootElem;
	const int lo = it->idOffset, hi = it->idMax;
	std::vector<HorizonCode::InstanceId> dying;
	appendTeardownOrder(dying, *w, child, [&](const Instance::Embed& em)
		{ return em.scriptId != child && em.idOffset >= lo && em.idMax <= hi; });

	w->tree.elements.erase(
		std::remove_if(w->tree.elements.begin(), w->tree.elements.end(),
			[&](const std::unique_ptr<HE::UIElement>& e)
			{
				if (!e) return true;
				return e->id == rootElem || (e->id > lo && e->id <= hi);
			}),
		w->tree.elements.end());
	w->embeds.erase(std::remove_if(w->embeds.begin(), w->embeds.end(),
		[&](const Instance::Embed& em)
		{
			return std::find(dying.begin(), dying.end(), em.scriptId) != dying.end();
		}), w->embeds.end());

	for (const HorizonCode::InstanceId d : dying) rt().destroy(d);

	// A destroyed row must not keep the hover, the press or the focus. Nothing
	// says which element they were on any more, and a stale id would light up
	// whatever gets that number next.
	auto forget = [&](int& elem){ if (elem == rootElem || (elem > lo && elem <= hi)) elem = 0; };
	forget(w->hoveredElem); forget(w->pressedElem); forget(w->focusedElem);
	forget(w->draggingSlider); forget(w->draggingText); forget(w->draggingSplit);
	forget(w->draggingColor); forget(w->draggingColumn);
	if (w->focusedElem == 0 && m_focusWidget == w->id) m_focusWidget = 0;

	m_visualDirty = true;
	return true;
}

int WidgetManager::clearChildren(int widgetId, const std::string& parentName)
{
	Instance* w = find(widgetId);
	if (!w) return 0;
	int parentId = 0;
	for (const auto& ep : w->tree.elements)
		if (ep && ep->name == parentName) { parentId = ep->id; break; }
	if (parentId == 0) return 0;

	// Collected first, removed after: removeChild rewrites both vectors, so
	// walking them while erasing would skip half the rows.
	std::vector<HorizonCode::InstanceId> mine;
	for (const Instance::Embed& em : w->embeds)
		if (const HE::UIElement* root = w->tree.find(em.rootElem);
		    root && root->parentId == parentId)
			mine.push_back(em.scriptId);
	int removed = 0;
	for (const HorizonCode::InstanceId id : mine)
		if (removeChild(widgetId, id)) ++removed;
	return removed;
}

// ── Layers: dialogs, popups, menus (docs/he-apps-plan.md B4) ─────────────────

// The layer that holds the input IN ONE WINDOW, or null when that window has
// none. Grabs are WINDOW-modal (docs/he-apps-plan.md §13.3): a dialog seals the
// window it stands in, and the window next to it carries on. App-modal — every
// other window deaf as well — is a later decision and one line here, not a
// second mechanism.
//
// The menu bar's grab holds no widget (id 0) and belongs to the main window,
// which is also the only window that draws a bar.
const WidgetManager::Grab* WidgetManager::topGrabOf(uint32_t windowId) const
{
	for (auto it = m_grabs.rbegin(); it != m_grabs.rend(); ++it)
	{
		const Instance* gw = it->widget != 0
			? find(it->widget) : nullptr;
		const uint32_t gwin = gw ? gw->windowId : 0u;
		if (gwin == windowId) return &*it;
	}
	return nullptr;
}

bool WidgetManager::takesInput(int widgetId) const
{
	const Instance* w = find(widgetId);
	const Grab* top = topGrabOf(w ? w->windowId : 0u);
	// Nothing is up in this widget's window: everybody there hears everything,
	// which is how it was before layers existed and is still the overwhelmingly
	// common case.
	if (!top) return true;
	// Otherwise exactly one widget does. Not "the modal and everything above
	// it": a popup opened from a dialog pushes its own grab, so the top of the
	// stack is always the right answer, and a widget that is merely drawn on top
	// without having asked for the input does not get it.
	return widgetId == top->widget;
}

// Is this widget in the window the pointer is currently reported in? Asked
// beside takesInput by every scan the POINTER drives — one mouse cannot be in
// two windows at once, and a scan that forgets it would let a click in a tool
// window land on the main window's button of the same name.
bool WidgetManager::inPointerWindow(int widgetId) const
{
	const Instance* w = find(widgetId);
	return (w ? w->windowId : 0u) == m_pointerWindow;
}

void WidgetManager::setDisplayScale(uint32_t windowId, float s)
{
	const float v = s > 0.0f ? s : 1.0f;
	if (windowId == 0) m_displayScale = v;
	else               m_windowScale[windowId] = v;
}

float WidgetManager::displayScale(uint32_t windowId) const
{
	if (windowId == 0) return m_displayScale;
	const auto it = m_windowScale.find(windowId);
	return it != m_windowScale.end() ? it->second : 1.0f;
}

uint32_t WidgetManager::keyboardWindow() const
{
	if (m_focusWidget != 0)
		if (const Instance* w = find(m_focusWidget))
			return w->windowId;
	return m_pointerWindow;
}

bool WidgetManager::hasModal() const
{
	for (const Grab& g : m_grabs) if (g.kind == Grab::Kind::Modal) return true;
	return false;
}

bool WidgetManager::hasModalIn(uint32_t windowId) const
{
	for (const Grab& g : m_grabs)
	{
		if (g.kind != Grab::Kind::Modal) continue;
		const Instance* gw = g.widget != 0
			? find(g.widget) : nullptr;
		if ((gw ? gw->windowId : 0u) == windowId) return true;
	}
	return false;
}

void WidgetManager::popGrab(bool notify)
{
	if (m_grabs.empty()) return;
	popGrabAt(m_grabs.size() - 1, notify);
}

// The same thing, at a stated place in the stack. It is not the back any more
// as soon as there are two windows: Escape in the main window closes the main
// window's dialog, even though the tool window opened its own afterwards and
// therefore sits on top of the shared stack.
void WidgetManager::popGrabAt(std::size_t index, bool notify)
{
	if (index >= m_grabs.size()) return;
	const Grab g = m_grabs[index];
	m_grabs.erase(m_grabs.begin() + static_cast<std::ptrdiff_t>(index));
	m_visualDirty = true;

	if (g.kind == Grab::Kind::Dropdown)
	{
		if (Instance* w = find(g.widget))
			if (auto* cb = HE::uiCast<HE::UIComboBox>(w->tree.find(g.elem)))
			{ cb->open = false; cb->hoverIndex = -1; }
		return;
	}
	if (g.kind == Grab::Kind::MenuBar)
	{
		// The grab is already off the stack, so this only clears the strip's own
		// state — and it is why Escape closes an open menu without any extra
		// wiring.
		m_menuOpen  = -1;
		m_menuHover = -1;
		return;
	}

	Instance* w = find(g.widget);
	if (w)
	{
		w->visible = false;
		if (g.kind == Grab::Kind::Modal) w->zOrder = g.prevZOrder;
	}
	// The focus goes back where it was. A dialog that leaves it wherever it
	// happened to end up is the classic dialog bug: the page behind reappears
	// with nothing selected, and the next arrow key starts from scratch.
	m_focusWidget = g.prevFocusWidget;
	if (Instance* prev = find(g.prevFocusWidget)) prev->focusedElem = g.prevFocusElem;
	// Last, because a graph that reacts to it may open the next dialog — and it
	// must land on a stack this one has already left.
	if (notify && w) rt().fireOnDismissed(w->scriptId);
}

namespace
{
	// Templates on the instance and grab types because both are private to
	// WidgetManager; the callers name them, these only deduce them.
	template <class G, class K, class Inst>
	void fillGrab(G& g, K kind, int widgetId, int focusWidget, const Inst* focused, int zOrder)
	{
		g.kind = kind;
		g.widget = widgetId;
		g.prevFocusWidget = focusWidget;
		if (focused) g.prevFocusElem = focused->focusedElem;
		g.prevZOrder = zOrder;
	}

	template <class Inst>
	void raiseAboveAll(const std::vector<Inst>& all, Inst& w)
	{
		int top = w.zOrder;
		for (const Inst& other : all) top = std::max(top, other.zOrder);
		w.zOrder = top + 1;
	}
}

void WidgetManager::showModal(int widgetId)
{
	Instance* w = find(widgetId);
	if (!w) { HE_LOG_WARN(Widget, "showModal: no widget with id %d", widgetId); return; }

	Grab g;
	fillGrab(g, Grab::Kind::Modal, widgetId, m_focusWidget, find(m_focusWidget), w->zOrder);

	// On TOP, always. A dialog that blocks the input while drawing behind
	// something is the worst of both, and it is exactly what happens when an
	// author sets a z-order once and forgets about it.
	raiseAboveAll(m_instances, *w);
	w->visible = true;
	// The focus belongs to the dialog from here on — the trap is that
	// takesInput() refuses everything else, and this is the other half: the
	// keyboard has to START inside it, not wherever it was.
	m_focusWidget = widgetId;
	w->focusedElem = 0;
	m_grabs.push_back(g);
	m_visualDirty = true;
}

void WidgetManager::openPopupAt(int widgetId, float x, float y)
{
	Instance* w = find(widgetId);
	if (!w) { HE_LOG_WARN(Widget, "openPopup: no widget with id %d", widgetId); return; }

	Grab g;
	fillGrab(g, Grab::Kind::Popup, widgetId, m_focusWidget, find(m_focusWidget), w->zOrder);

	// Where it goes is decided HERE, not by how the asset was authored. A
	// convention ("anchor your root top-left") is a convention the first user
	// breaks; re-anchoring the roots makes the placement the same for every
	// popup that was ever drawn.
	const HE::UIWidgetCanvas canvas =
		resolveCanvas(w->tree, w->windowId,m_lastViewportW, m_lastViewportH);
	const float sx = canvas.scaleX > 0.0f ? canvas.scaleX : 1.0f;
	const float sy = canvas.scaleY > 0.0f ? canvas.scaleY : 1.0f;
	for (auto& ep : w->tree.elements)
	{
		if (!ep || ep->parentId != 0) continue;
		HE::UIElement& e = *ep;
		// MEASURED first, then re-anchored. On a stretched axis sizeX/sizeY are
		// not a size at all — they are the difference to the anchored span, and
		// for the commonest root of all (a panel filling its widget) that is
		// zero or negative. Reading them here would place a popup 0x0 wide.
		const HE::UIWidgetRect had = HE::uiElementRect(w->tree, e, &canvas);
		e.anchorMinX = e.anchorMaxX = 0.0f;
		e.anchorMinY = e.anchorMaxY = 0.0f;
		e.pivotX = e.pivotY = 0.0f;
		e.sizeX = had.w; e.sizeY = had.h;
		// Clamped so the whole thing stays on screen: a context menu opened near
		// the bottom right must come UP from the pointer, not off the edge.
		const float maxX = std::max(0.0f, canvas.width  - had.w);
		const float maxY = std::max(0.0f, canvas.height - had.h);
		e.posX = std::clamp(x / sx, 0.0f, maxX);
		e.posY = std::clamp(y / sy, 0.0f, maxY);
	}

	raiseAboveAll(m_instances, *w);
	w->visible = true;
	m_focusWidget = widgetId;
	w->focusedElem = 0;
	m_grabs.push_back(g);
	m_visualDirty = true;
}

void WidgetManager::openPopupAtPointer(int widgetId)
{
	openPopupAt(widgetId, m_pointerX, m_pointerY);
}

// ── The application's menu bar (docs/he-apps-plan.md A6) ─────────────────────
// Fixed metrics in render-target pixels, like the tooltip's: this is chrome, not
// content. Everything below measures with them, so moving one number moves the
// picture and the hit test together.
namespace
{
	// One bundle rather than seven constants, and the sizes derived from the
	// reader's text size. The bar does not scale with the CANVAS — the comment
	// above still holds, it is not part of any page — but readability is not a
	// layout question: an application whose text somebody enlarged, with a menu
	// that stayed tiny, has not understood what was asked of it. Bundling them
	// is what keeps the promise the old comment made: one number moves the
	// picture and the hit test together, and both read this.
	struct MenuMetrics
	{
		float fontPx;    // the strip's own type size
		float barH;      // …and the strip, which has to hold it
		float titlePad;  // left and right of a title
		float itemH;
		float sepH;
		float itemPad;
		float minW;
		float chordGap;  // between the longest label and the chords beside them
	};

	MenuMetrics menuMetricsFor(float fontScale)
	{
		// The HEIGHTS follow the text, because a 26 px strip cannot hold a 30 px
		// word. The paddings do not: they are the space around the words, and it
		// is the words that grew. The `max` keeps 100 % byte for byte the bar it
		// has always been.
		const float f = 15.0f * fontScale;
		return { f,
		         std::max(26.0f, f + 11.0f),
		         12.0f,
		         std::max(24.0f, f + 9.0f),
		         7.0f,
		         14.0f,
		         120.0f,
		         24.0f };
	}

	// What a row's chord is DRAWN as, or empty. Parsed rather than echoed: a
	// menu written "cmd+shift+s" is shown "Ctrl+Shift+S", and a chord that does
	// not parse shows nothing at all — the row would not fire on it either, and
	// a shortcut printed beside an entry that ignores it is worse than none.
	std::string menuChordText(const HE::AppMenuItem& it)
	{
		if (it.separator || it.shortcut.empty()) return {};
		HE::UIShortcut sc;
		if (!HE::uiParseShortcut(it.shortcut, sc)) return {};
		return HE::uiFormatShortcut(sc);
	}

	float menuTextWidth(const std::string& s, float fontPx)
	{
		return HE::measureUIText(HE::sharedUIFont(), s, fontPx, 0.0f,
		                         HE::UITextLayout{}).x;
	}
}

void WidgetManager::setMenuBar(std::vector<HE::AppMenu> menus)
{
	m_menuBar = std::move(menus);
	// A bar that is replaced while one of its menus is open would leave the open
	// index pointing at something else — the classic "the menu I clicked is not
	// the menu that opened".
	closeMenu();
	m_visualDirty = true;
}

bool WidgetManager::setMenuItemEnabled(const std::string& id, bool enabled)
{
	if (id.empty()) return false;
	bool found = false;
	for (HE::AppMenu& m : m_menuBar)
		for (HE::AppMenuItem& it : m.items)
			if (!it.separator && it.id == id)
			{
				found = true;
				if (it.enabled == enabled) continue;
				it.enabled = enabled;
				m_visualDirty = true;
			}
	// No closeMenu() here, unlike setMenuBar: this is the call a graph makes
	// WHILE a menu is open — greying out Paste as the clipboard empties — and
	// shutting the menu under the reader's pointer would be the cure being worse
	// than the disease.
	return found;
}

bool WidgetManager::setMenuItemChecked(const std::string& id, bool checked)
{
	if (id.empty()) return false;
	bool found = false;
	for (HE::AppMenu& m : m_menuBar)
		for (HE::AppMenuItem& it : m.items)
			if (!it.separator && it.id == id)
			{
				found = true;
				if (it.checked == checked) continue;
				it.checked = checked;
				m_visualDirty = true;
			}
	return found;
}

bool WidgetManager::menuItemEnabled(const std::string& id) const
{
	if (id.empty()) return false;
	for (const HE::AppMenu& m : m_menuBar)
		for (const HE::AppMenuItem& it : m.items)
			if (!it.separator && it.id == id) return it.enabled;
	return false;
}

bool WidgetManager::menuItemChecked(const std::string& id) const
{
	if (id.empty()) return false;
	for (const HE::AppMenu& m : m_menuBar)
		for (const HE::AppMenuItem& it : m.items)
			if (!it.separator && it.id == id) return it.checked;
	return false;
}

// ── The reader's text size (docs/he-apps-plan.md B10) ───────────────────────
void WidgetManager::setFontScale(float s)
{
	// Out of range does not mean "as far as it goes", it means somebody handed
	// over a number they had not looked at — 0 would be text that has stopped
	// existing. Clamped rather than rejected, like setDisplayScale.
	const float v = std::clamp(s > 0.0f ? s : 1.0f, 0.5f, 3.0f);
	if (v == m_fontScale) return;
	m_fontScale = v;
	// Every label is a different size now, and auto-sized ones a different BOX.
	// Nothing about the tree changed, so only the drawing has to be redone.
	m_visualDirty = true;
}

void WidgetManager::setMenuBarNative(bool on)
{
	if (m_menuNative == on) return;
	m_menuNative = on;
	// A menu that was open in the strip cannot stay open in a strip that has
	// stopped existing — and its grab would outlive the thing that owns it.
	closeMenu();
	m_visualDirty = true;
}

// The row a chord belongs to, or null. One walk for both public answers: "whose
// chord is this" and "what happens when it is pressed" have to name the same
// entry, and two loops with the same condition are two chances to drift.
const HE::AppMenuItem* WidgetManager::menuItemForShortcut(const std::string& keyName, bool ctrl,
                                                          bool shift, bool alt) const
{
	if (keyName.empty()) return nullptr;
	for (const HE::AppMenu& m : m_menuBar)
		for (const HE::AppMenuItem& it : m.items)
		{
			// A separator has no id to fire and a row without one could not be
			// heard even if it matched, so neither is asked. A DISABLED row is
			// asked: it still owns its chord (see AppMenuItem::enabled), it just
			// does nothing with it.
			if (it.separator || it.id.empty() || it.shortcut.empty()) continue;
			if (HE::uiShortcutMatchesText(it.shortcut, keyName, ctrl, shift, alt))
				return &it;
		}
	return nullptr;
}

std::string WidgetManager::menuShortcutTarget(const std::string& keyName, bool ctrl,
                                              bool shift, bool alt) const
{
	const HE::AppMenuItem* it = menuItemForShortcut(keyName, ctrl, shift, alt);
	return it ? it->id : std::string();
}

bool WidgetManager::fireMenuShortcut(const std::string& keyName, bool ctrl,
                                     bool shift, bool alt)
{
	const HE::AppMenuItem* item = menuItemForShortcut(keyName, ctrl, shift, alt);
	if (!item) return false;
	// A greyed-out entry swallows its key and does nothing with it. True, not
	// false: the chord belongs to a menu that has just said it cannot act, and
	// letting it fall through would fire whatever the game binds to the same
	// keys at exactly that moment.
	if (!item->enabled) return true;
	const std::string id = item->id;
	// ── The macOS half, and the whole of it ─────────────────────────────────
	// One owner per CHORD, not per platform. While the system draws the bar,
	// AppKit carries the chords that have Command in them: it has already fired
	// this entry off its own key equivalent, and SDL reports the press anyway
	// (Cocoa_DispatchEvent runs before [super sendEvent:]). So the answer is
	// TRUE and nothing else — the key belonged to a menu, nothing behind it may
	// see it, and firing would choose the entry twice on one keystroke.
	//
	// Everything WITHOUT Command stays here even on macOS, because a key
	// equivalent is a key grab across the whole application: a bare F5 would go
	// off while somebody fills in a form, and Shift+S on every capital S they
	// type. AppMacMenu gives those no equivalent, so the host's own rule about
	// text fields is the one that decides, exactly as it does everywhere else.
	//
	// `ctrl` is the CHORD's Command flag, not just the press's: the match above
	// only returns an id when every modifier agrees.
	if (m_menuNative && ctrl) return true;
	// A shortcut is the menu answered without opening it, so one that is open
	// has been answered too and must not stay hanging over the page.
	closeMenu();
	if (m_menuItemSink) m_menuItemSink(id);
	else if (const HorizonCode::InstanceId gi = rt().gameInstance())
		rt().fireOnMenuItem(gi, 0, id);
	// True even with no graph listening: the key was spoken for either way, and
	// letting it fall through to the camera because nothing was bound yet is the
	// kind of difference that only shows up in a shipped build.
	return true;
}

float WidgetManager::menuBarHeight() const
{
	// Native means the bar is not in this window at all, so there is no band to
	// leave clear: a page told to keep 24 pixels free on macOS would keep them
	// free of nothing.
	return (m_menuNative || m_menuBar.empty()) ? 0.0f
	                                           : menuMetricsFor(m_fontScale).barH;
}

bool WidgetManager::menuTitleRect(std::size_t i, float& x, float& w) const
{
	if (i >= m_menuBar.size()) return false;
	const MenuMetrics mm = menuMetricsFor(m_fontScale);
	float pen = 0.0f;
	for (std::size_t k = 0; k < i; ++k)
		pen += menuTextWidth(m_menuBar[k].label, mm.fontPx) + 2.0f * mm.titlePad;
	x = pen;
	w = menuTextWidth(m_menuBar[i].label, mm.fontPx) + 2.0f * mm.titlePad;
	return true;
}

bool WidgetManager::menuPopupRect(float& x, float& y, float& w, float& h) const
{
	if (m_menuOpen < 0 || m_menuOpen >= static_cast<int>(m_menuBar.size())) return false;
	const HE::AppMenu& m = m_menuBar[static_cast<std::size_t>(m_menuOpen)];
	if (m.items.empty()) return false;
	float tx = 0.0f, tw = 0.0f;
	if (!menuTitleRect(static_cast<std::size_t>(m_menuOpen), tx, tw)) return false;

	const MenuMetrics mm = menuMetricsFor(m_fontScale);
	float widest = mm.minW;
	float height = 0.0f;
	for (const HE::AppMenuItem& it : m.items)
	{
		height += it.separator ? mm.sepH : mm.itemH;
		if (!it.separator)
		{
			// The chord is part of how wide the row is, not something painted
			// over its end: this rect is also what the hit test reads, so
			// measuring it here is what keeps the picture and the click agreed.
			const std::string chord = menuChordText(it);
			float w = menuTextWidth(it.label, mm.fontPx) + 2.0f * mm.itemPad;
			if (!chord.empty())
				w += mm.chordGap + menuTextWidth(chord, mm.fontPx);
			widest = std::max(widest, w);
		}
	}
	x = tx;
	y = mm.barH;
	w = widest;
	h = height;
	return true;
}

int WidgetManager::menuTitleAt(float x, float y) const
{
	if (m_menuBar.empty() || y < 0.0f || y >= menuMetricsFor(m_fontScale).barH) return -1;
	for (std::size_t i = 0; i < m_menuBar.size(); ++i)
	{
		float tx = 0.0f, tw = 0.0f;
		if (!menuTitleRect(i, tx, tw)) continue;
		if (x >= tx && x < tx + tw) return static_cast<int>(i);
	}
	return -1;
}

int WidgetManager::menuItemAt(float x, float y) const
{
	float px = 0.0f, py = 0.0f, pw = 0.0f, ph = 0.0f;
	if (!menuPopupRect(px, py, pw, ph)) return -1;
	if (x < px || x >= px + pw || y < py || y >= py + ph) return -1;
	const HE::AppMenu& m = m_menuBar[static_cast<std::size_t>(m_menuOpen)];
	const MenuMetrics mm = menuMetricsFor(m_fontScale);
	float row = py;
	for (std::size_t i = 0; i < m.items.size(); ++i)
	{
		const float hgt = m.items[i].separator ? mm.sepH : mm.itemH;
		if (y >= row && y < row + hgt)
			// A disabled row answers like a separator: not choosable, and not
			// hovered either, since the hover highlight is what promises a click
			// will do something.
			return (m.items[i].separator || !m.items[i].enabled)
			           ? -1 : static_cast<int>(i);
		row += hgt;
	}
	return -1;
}

void WidgetManager::openMenuAt(int index)
{
	// Nothing to open when the system draws the bar: the grab would make every
	// widget inert for a menu nobody can see.
	if (m_menuNative) return;
	if (index < 0 || index >= static_cast<int>(m_menuBar.size())) return;
	if (m_menuOpen == index) return;
	// One grab for the whole strip, pushed on the first open and kept while the
	// pointer walks from title to title: switching menus is not closing one and
	// opening another as far as the input is concerned.
	if (m_menuOpen < 0)
	{
		Grab g;
		g.kind = Grab::Kind::MenuBar;
		g.widget = 0;
		g.prevFocusWidget = m_focusWidget;
		if (const Instance* pf = find(m_focusWidget)) g.prevFocusElem = pf->focusedElem;
		m_grabs.push_back(g);
	}
	m_menuOpen  = index;
	m_menuHover = -1;
	m_visualDirty = true;
}

void WidgetManager::closeMenu()
{
	if (m_menuOpen < 0) return;
	m_menuOpen  = -1;
	m_menuHover = -1;
	// The grab goes with it. popGrab knows this kind and comes straight back
	// here, so this checks first that there is one of ours to pop.
	if (!m_grabs.empty() && m_grabs.back().kind == Grab::Kind::MenuBar)
		m_grabs.pop_back();
	m_visualDirty = true;
}

bool WidgetManager::closeTopLayer()
{
	// A carry in flight is the topmost thing there is, above any dialog: it was
	// started last and Escape means "undo the gesture I am in the middle of".
	// Putting it back is also cheaper to be wrong about than closing a dialog
	// somebody was filling in.
	if (m_dragActive) { cancelDrag(); return true; }
	// The top layer OF THE WINDOW THE KEYBOARD IS IN. Escape belongs to the
	// window it was pressed in, and the tool window that opened a popup after
	// this one must not be the thing that closes.
	const uint32_t kwin = keyboardWindow();
	for (std::size_t i = m_grabs.size(); i-- > 0; )
	{
		const Instance* gw = m_grabs[i].widget != 0 ? find(m_grabs[i].widget) : nullptr;
		if ((gw ? gw->windowId : 0u) != kwin) continue;
		popGrabAt(i, /*notify=*/true);
		return true;
	}
	return false;
}

// ── Lists (docs/he-apps-plan.md B2) ──────────────────────────────────────────

HE::UIListView* WidgetManager::findList(int widgetId, const std::string& listName)
{
	Instance* w = find(widgetId);
	if (!w) return nullptr;
	for (const auto& ep : w->tree.elements)
		if (ep && ep->name == listName)
			return HE::uiCast<HE::UIListView>(ep.get());
	return nullptr;
}
const HE::UIListView* WidgetManager::findList(int widgetId, const std::string& listName) const
{
	const Instance* w = find(widgetId);
	if (!w) return nullptr;
	for (const auto& ep : w->tree.elements)
		if (ep && ep->name == listName)
			return HE::uiCast<HE::UIListView>(ep.get());
	return nullptr;
}

std::vector<HE::UIWidgetRef*> WidgetManager::listRowsOf(Instance& w, int listId)
{
	std::vector<HE::UIWidgetRef*> rows;
	for (auto& ep : w.tree.elements)
		if (auto* r = HE::uiCast<HE::UIWidgetRef>(ep.get());
		    r && r->parentId == listId && r->rowIndex >= 0)
			rows.push_back(r);
	return rows;
}

bool WidgetManager::setListCount(int widgetId, const std::string& listName, int count)
{
	HE::UIListView* lv = findList(widgetId, listName);
	if (!lv) return false;
	const int n = count > 0 ? count : 0;
	if (lv->itemCount == n) return true;
	// The count and everything that follows from it live on the element, so a
	// Set Property node does exactly this much housekeeping too.
	lv->setItemCount(n);
	m_visualDirty = true;
	if (m_content && !m_syncingLists)
		if (Instance* w = find(widgetId)) syncLists(*w);
	return true;
}

int WidgetManager::listCount(int widgetId, const std::string& listName) const
{
	const HE::UIListView* lv = findList(widgetId, listName);
	return lv ? lv->itemCount : 0;
}

HorizonCode::InstanceId WidgetManager::listRow(int widgetId, const std::string& listName,
                                               int index) const
{
	const Instance* w = find(widgetId);
	const HE::UIListView* lv = findList(widgetId, listName);
	if (!w || !lv || index < 0) return 0;
	for (const auto& ep : w->tree.elements)
		if (const auto* r = HE::uiCast<HE::UIWidgetRef>(ep.get());
		    r && r->parentId == lv->id && r->rowIndex == index)
			return instanceOfChild(*w, r->id);
	return 0;
}

bool WidgetManager::refreshList(int widgetId, const std::string& listName)
{
	Instance* w = find(widgetId);
	HE::UIListView* lv = findList(widgetId, listName);
	if (!w || !lv) return false;
	// "Bound to nothing" is how a rebind is asked for: syncLists fills in every
	// row whose bound item differs from the one it stands on, and -1 differs
	// from all of them.
	for (HE::UIWidgetRef* r : listRowsOf(*w, lv->id)) r->rowBound = -1;
	m_visualDirty = true;
	if (m_content && !m_syncingLists) syncLists(*w);
	return true;
}

bool WidgetManager::setListSelected(int widgetId, const std::string& listName,
                                    int index, bool on)
{
	Instance* w = find(widgetId);
	HE::UIListView* lv = findList(widgetId, listName);
	if (!w || !lv) return false;
	const bool changed = index < 0 ? lv->clearSelection() : lv->setSelected(index, on);
	if (!changed) return true;
	m_visualDirty = true;
	const ScriptTarget t = scriptTargetFor(*w, lv->id);
	rt().fireOnSelectionChanged(t.scriptId, t.elem, lv->firstSelected());
	return true;
}

int WidgetManager::listSelected(int widgetId, const std::string& listName) const
{
	const HE::UIListView* lv = findList(widgetId, listName);
	return lv ? lv->firstSelected() : -1;
}

bool WidgetManager::scrollListToItem(int widgetId, const std::string& listName, int index)
{
	Instance* w = find(widgetId);
	HE::UIListView* lv = findList(widgetId, listName);
	if (!w || !lv) return false;
	if (!lv->scrollToItem(index)) return true;   // already in view: nothing to do
	m_visualDirty = true;
	if (m_content && !m_syncingLists) syncLists(*w);
	return true;
}

void WidgetManager::selectListRow(Instance& w, HE::UIListView& lv, int item)
{
	if (lv.selectionMode == 0 || item < 0 || item >= lv.itemCount) return;
	// Multiple mode TOGGLES on a plain press, rather than needing a held Ctrl or
	// Shift. Two reasons, and the second is the real one: this call is not given
	// the modifier keys at all, and a list where a second row can only be picked
	// with a chord is worse than one where it cannot — the mode was chosen by the
	// author precisely because more than one row is meant to be picked.
	const bool changed = lv.selectionMode == 2
		? lv.setSelected(item, !lv.isSelected(item))
		: lv.setSelected(item, true);
	if (!changed) return;
	m_visualDirty = true;
	const ScriptTarget t = scriptTargetFor(w, lv.id);
	rt().fireOnSelectionChanged(t.scriptId, t.elem, lv.firstSelected());
}

void WidgetManager::selectTreeNode(Instance& w, HE::UITreeView& tv, int node)
{
	if (node < 0 || node >= tv.nodeCount()) node = -1;
	if (node == tv.selected) return;
	tv.selected = node;
	m_visualDirty = true;
	const ScriptTarget t = scriptTargetFor(w, tv.id);
	rt().fireOnSelectionChanged(t.scriptId, t.elem, node);
}

void WidgetManager::toggleTreeNode(Instance& w, HE::UITreeView& tv, int node)
{
	if (!tv.setCollapsed(node, !tv.isCollapsed(node))) return;
	m_visualDirty = true;
	// Folding shut what the selection sits under would leave a highlight on a
	// row nobody can see; the selection moves up to the node that hid it, which
	// is where every file browser puts it.
	if (tv.isCollapsed(node) && tv.selected >= 0)
	{
		const auto& ns = tv.nodes();
		for (int p = tv.selected; p >= 0; p = ns[static_cast<std::size_t>(p)].parent)
			if (p == node && tv.selected != node) { selectTreeNode(w, tv, node); break; }
	}
	tv.scrollOffset = std::clamp(tv.scrollOffset, 0.0f, tv.maxScroll());
	const ScriptTarget t = scriptTargetFor(w, tv.id);
	rt().fireOnNodeToggled(t.scriptId, t.elem, node);
}

void WidgetManager::afterScriptWrite(Instance& w, HE::UIElement& e, const std::string& prop)
{
	// Asset-path properties change what the element draws with — re-resolve
	// immediately so the set is visible this frame, not on the next reload.
	if (HE::uiPropChangesAssets(prop)) refreshElementAssets(w, e);
	// Checked = true on a radio button turns its group off, silently — the
	// write itself fired nothing, so the consequence fires nothing either.
	// Checked = false is left alone: a script may want a group with no answer
	// (a form reset), and only a press refuses that.
	if (prop == "Checked")
		if (auto* rb = HE::uiCast<HE::UIRadioButton>(&e); rb && rb->checked)
			checkRadioButton(w, *rb, /*notify=*/false);
}

void WidgetManager::checkRadioButton(Instance& w, HE::UIRadioButton& rb, bool notify)
{
	// The range of ids this button's group may be found in: its embed, or the
	// host's own elements when it is not inside one. Anything outside is a
	// different copy of a component and therefore a different question.
	int lo = 0, hi = std::numeric_limits<int>::max();
	for (auto it = w.embeds.rbegin(); it != w.embeds.rend(); ++it)
		if (rb.id > it->idOffset && rb.id <= it->idMax) { lo = it->idOffset; hi = it->idMax; break; }
	if (lo == 0)
		// A host element: everything that is NOT in an embed. The embeds are
		// contiguous ranges above the host's ids, so "below the first offset"
		// is the host — and a host with no embeds is the whole tree.
		for (const Instance::Embed& em : w.embeds) hi = std::min(hi, em.idOffset);

	const bool was = rb.checked;
	const int  self = rb.id;
	rb.checked = true;
	m_visualDirty = true;
	// The others first, so a graph that hears "this one is on" and asks the
	// group finds exactly one answer. All the flipping happens BEFORE any event
	// goes out: an event runs graph code, and graph code may add or remove
	// elements — which moves the vector this walk is standing in.
	std::vector<int> flipped;
	for (auto& ep : w.tree.elements)
	{
		auto* other = HE::uiCast<HE::UIRadioButton>(ep.get());
		if (!other || other == &rb || !other->checked) continue;
		if (other->id <= lo || other->id > hi) continue;
		if (!rb.sharesGroupWith(*other)) continue;
		other->checked = false;
		flipped.push_back(other->id);
	}
	if (!notify) return;
	for (const int id : flipped)
	{
		const ScriptTarget t = scriptTargetFor(w, id);
		rt().fireOnCheckChanged(t.scriptId, t.elem, false);
	}
	if (!was)
	{
		const ScriptTarget t = scriptTargetFor(w, self);
		rt().fireOnCheckChanged(t.scriptId, t.elem, true);
	}
}

void WidgetManager::syncLists()
{
	if (!m_content) return;
	for (Instance& w : m_instances) syncLists(w);
}

// What a row template says its columns are, read once per path.
//
// The precondition is checked here and said ONCE per template, not once per row
// and not once per frame: the root has to be a HorizontalBox and its cells must
// not use Slot Fill. The table writes a width onto each cell on every
// realization, and Slot Fill pulls against that — the columns would be one
// width on a row that fits and another on a row that does not, which looks like
// a rendering bug and is a layout disagreement. A violated precondition gives
// no columns at all: the header is empty and the list behaves as it always did.
const WidgetManager::ColumnInfo* WidgetManager::columnInfoFor(ContentManager& content,
                                                              const std::string& path)
{
	if (path.empty()) return nullptr;
	auto it = m_columnInfo.find(path);
	if (it != m_columnInfo.end()) return &it->second;

	ColumnInfo info;
	// Every way out stores what it has, even "no columns": the next call for the
	// path then answers from the cache instead of reading the asset again.
	auto remember = [&] { return &(m_columnInfo[path] = std::move(info)); };
	const HE::UUID id = content.loadAsset(path);
	const UIWidgetAsset* asset = id == HE::UUID{} ? nullptr : content.getWidget(id);
	if (!asset) return remember();
	// A COPY of the JSON before anything else touches the content manager: its
	// getters point into a dense vector, and the next load moves what they show.
	const std::string treeJson = asset->treeJson;

	HE::UIWidgetTree sub;
	if (!HE::uiWidgetTreeFromJson(treeJson, sub)) return remember();
	info.canvasW = sub.canvasWidth;

	// The root: the one element with no parent. More than one and there is no
	// single row to take the columns from.
	const HE::UIElement* root = nullptr;
	int roots = 0;
	for (const auto& ep : sub.elements)
		if (ep && ep->parentId == 0) { ++roots; root = ep.get(); }
	if (roots != 1 || !root || root->type() != HE::UIWidgetType::HorizontalBox)
	{
		HE_LOG_WARN(Widget, "Table row '%s': its root has to be a single Horizontal Box "
		                    "for the header to name columns — showing none",
		            path.c_str());
		return remember();
	}
	if (const auto* box = HE::uiCast<HE::UIBoxBase>(root))
	{
		info.padding = box->padding;
		info.spacing = box->spacing;
	}
	for (const auto& ep : sub.elements)
	{
		if (!ep || ep->parentId != root->id) continue;
		// Two ways a cell can insist on its own width, and both of them win
		// against the one the table writes each frame: Slot Fill takes a share
		// of what is left over, and Auto Size measures the text in it. Either
		// one and the columns would be one width on a row that says "Bob" and
		// another on the row that says "Bartholomew" — which reads as a drawing
		// bug and is a layout disagreement. Auto Size is ON by default for a
		// text element, so this is the one an author meets first. A slot
		// margin on the row's axis and a sideways alignment other than Fill
		// are the same kind of thing: both make the cell's slot something
		// other than the column width the table wrote.
		if (ep->slotFill > 0.0f ||
		    ep->slotPadLeft > 0.0f || ep->slotPadRight > 0.0f ||
		    ep->slotHAlign != HE::UISlotHAlign::Fill ||
		    (ep->autoSizedAxes() & HE::UIElement::kAxisX) != 0)
		{
			HE_LOG_WARN(Widget, "Table row '%s': cell '%s' decides its own width "
			                    "(Slot Fill, Slot Align H, a left/right Slot Padding "
			                    "or Auto Size), which fights the column width the "
			                    "table writes — showing no columns",
			            path.c_str(), ep->name.c_str());
			info.titles.clear();
			return remember();
		}
		info.titles.push_back(ep->name);
	}

	return remember();
}

void WidgetManager::syncLists(Instance& w)
{
	if (!m_content || m_syncingLists) return;
	// Everything below grafts rows, removes rows and runs the owner's graph. All
	// three can come back in here (see m_syncingLists), so the door is shut for
	// the duration and whatever they ask for is picked up by the next sync.
	struct Latch
	{
		bool& f;
		explicit Latch(bool& b) : f(b) { f = true; }
		~Latch() { f = false; }
	} latch{ m_syncingLists };

	// Ids first: realizing a row appends to tree.elements, and iterating it while
	// that happens walks off the end of the vector it is holding.
	std::vector<int> listIds;
	for (const auto& ep : w.tree.elements)
		if (ep && ep->type() == HE::UIWidgetType::ListView) listIds.push_back(ep->id);
	if (listIds.empty()) return;

	// A guard, not a design: a Row Height of one unit in a tall list would
	// otherwise ask for thousands of rows and defeat the whole point. Anything
	// above this is a list whose rows are too small to read anyway.
	constexpr int kMaxRealizedRows = 256;

	for (const int listId : listIds)
	{
		HE::UIListView* lv = HE::uiCast<HE::UIListView>(w.tree.find(listId));
		if (!lv) continue;

		// ── The column titles, from the ASSET ────────────────────────────────
		// Before anything is realized, because a table with an item count of
		// zero still shows its header — a table whose columns only appear once
		// it has data is one you cannot see the shape of while it is empty.
		if (lv->showHeader)
		{
			if (const ColumnInfo* ci = columnInfoFor(*m_content, lv->rowWidget))
			{
				if (lv->headerLabels != ci->titles) m_visualDirty = true;
				lv->headerLabels  = ci->titles;
				lv->columnPadding = ci->padding;
				lv->columnSpacing = ci->spacing;
				lv->columnCanvasW = ci->canvasW;
			}
			else if (!lv->headerLabels.empty())
			{
				lv->headerLabels.clear();
				m_visualDirty = true;
			}
		}
		else if (!lv->headerLabels.empty())
		{
			lv->headerLabels.clear();
			m_visualDirty = true;
		}

		// ── Which items can be seen ──────────────────────────────────────────
		int first = 0, count = 0;
		const float step = lv->rowStep();
		if (lv->itemCount > 0 && step > 0.0f && !lv->rowWidget.empty())
		{
			lv->scrollOffset = std::clamp(lv->scrollOffset, 0.0f, lv->maxScroll());
			first = static_cast<int>(std::floor(lv->scrollOffset / step));
			first = std::clamp(first, 0, lv->itemCount - 1);
			// Rows the view touches, plus one: while the list is scrolled between
			// two rows there is a sliver of a further one at the bottom edge, and
			// a list that realizes it only after the scroll has finished shows a
			// gap for exactly as long as the finger is down.
			const float reach = lv->scrollOffset + lv->innerHeight();
			count = static_cast<int>(std::ceil(reach / step)) - first + 1;
			count = std::clamp(count, 1, kMaxRealizedRows);
			count = std::min(count, lv->itemCount - first);
		}
		// ── Exactly that many rows, no more ──────────────────────────────────
		// A COPY of the template path: grafting fires the new row's Construct,
		// which is the owner's code and could take this very list out of the
		// tree. Everything below is written so that nothing reaches back through
		// `lv` after a graft or a removal without finding it again.
		const std::string rowAsset = lv->rowWidget;
		std::vector<HE::UIWidgetRef*> rows = listRowsOf(w, listId);
		// Rows whose template no longer matches are not recyclable — they are the
		// wrong widget entirely — so they go before anything is counted.
		std::vector<HorizonCode::InstanceId> doomed;
		for (HE::UIWidgetRef* r : rows)
			if (r->widgetPath != rowAsset)
				if (const HorizonCode::InstanceId id = instanceOfChild(w, r->id)) doomed.push_back(id);
		for (const HorizonCode::InstanceId id : doomed) removeChild(w.id, id);
		if (!doomed.empty()) rows = listRowsOf(w, listId);

		while (static_cast<int>(rows.size()) > count)
		{
			const HorizonCode::InstanceId id = instanceOfChild(w, rows.back()->id);
			if (id == 0 || !removeChild(w.id, id)) break;   // stop rather than spin
			const std::size_t before = rows.size();
			rows = listRowsOf(w, listId);
			if (rows.size() >= before) break;               // nothing went: give up
		}
		for (int i = static_cast<int>(rows.size()); i < count; ++i)
		{
			// Grafted at the item it will show, so it is placed correctly on the
			// very first frame rather than at row 0 for one of them.
			if (graftChildRef(w, *m_content, listId, rowAsset, first + i) == 0)
			{
				// The template is missing or circular; the graft already said so.
				// Stop asking for it this frame instead of failing once per row.
				count = i;
				break;
			}
			// A row's Construct could have taken the list away. Nothing below
			// this line is meaningful if it did.
			if (!w.tree.find(listId)) break;
		}
		lv = HE::uiCast<HE::UIListView>(w.tree.find(listId));
		if (!lv) continue;
		rows = listRowsOf(w, listId);
		if (rows.empty()) continue;
		count = std::min(count, static_cast<int>(rows.size()));
		const int last = first + count - 1;

		// ── Point them at the right items ────────────────────────────────────
		// Rows already standing on a wanted item keep it. That is the whole of
		// the recycling: scrolling by one moves ONE row, and the other nine are
		// not touched, not rebuilt and not asked again.
		std::vector<bool> taken(static_cast<std::size_t>(count), false);
		for (HE::UIWidgetRef* r : rows)
			if (r->rowIndex >= first && r->rowIndex <= last)
			{
				const std::size_t slot = static_cast<std::size_t>(r->rowIndex - first);
				if (!taken[slot]) taken[slot] = true;
				else r->rowIndex = -1;    // a duplicate; it will take a free item below
			}
			else r->rowIndex = -1;
		std::size_t next = 0;
		for (HE::UIWidgetRef* r : rows)
		{
			if (r->rowIndex >= 0) continue;
			while (next < taken.size() && taken[next]) ++next;
			if (next >= taken.size()) break;   // more rows than items: cannot happen
			taken[next] = true;
			r->rowIndex = first + static_cast<int>(next);
		}

		// ── The columns, written onto the cells of every realized row ────────
		// In the TEMPLATE's units, which is what a cell's Width is in: the row
		// is a widget of its own inside a WidgetRef, and its canvas meets the
		// slot through the ref's scale. The shares are the same number the
		// header lays itself out with, so a column and its title cannot drift.
		if (lv->showHeader && !lv->headerLabels.empty() && lv->columnCanvasW > 0.0f)
		{
			const std::vector<float> fr = lv->columnFractions();
			const int cols = static_cast<int>(fr.size());
			const float availT = std::max(0.0f, lv->columnCanvasW
			                                    - 2.0f * lv->columnPadding
			                                    - (cols - 1) * lv->columnSpacing);
			// The row's root box, then its cells. Both walks are over the host
			// tree: a grafted row lives in it like anything else. One pass over
			// the tree for each level, not two scans per row: with a few hundred
			// rows in a tree of thousands of elements that was a million
			// comparisons on every sync.
			std::unordered_map<int, const HE::UIElement*> rowRootOf;   // ref id -> its first child
			for (HE::UIWidgetRef* r : rows) rowRootOf.emplace(r->id, nullptr);
			for (const auto& ep : w.tree.elements)
				if (ep)
					if (const auto root = rowRootOf.find(ep->parentId);
					    root != rowRootOf.end() && !root->second)
						root->second = ep.get();
			std::unordered_map<int, int> cellsWritten;   // row root id -> cells so far
			for (const auto& [refId, rowRoot] : rowRootOf)
				if (rowRoot) cellsWritten.emplace(rowRoot->id, 0);
			for (const auto& ep : w.tree.elements)
			{
				if (!ep) continue;
				const auto written = cellsWritten.find(ep->parentId);
				if (written == cellsWritten.end() || written->second >= cols) continue;
				const float want = availT * fr[static_cast<std::size_t>(written->second++)];
				if (std::abs(ep->sizeX - want) > 0.01f)
				{
					ep->sizeX = want;
					m_visualDirty = true;
				}
			}
		}

		// ── …and tell the owner about the ones that moved ────────────────────
		// By ELEMENT ID, not by pointer, and re-found before every fire. The
		// handler is the owner's graph and it may legitimately remove a row it
		// was just handed (widget.removeChild on the Ref from Get List Row) —
		// that erases elements, and a pointer taken before the call would be
		// dangling for the rest of the loop. The latch above stops the list from
		// being resized underneath us; this stops one row from taking the others
		// with it.
		std::vector<std::pair<int, int>> pending;   // (ref element, item)
		for (HE::UIWidgetRef* r : rows)
			if (r->rowIndex >= 0 && r->rowBound != r->rowIndex)
			{
				r->rowBound = r->rowIndex;
				pending.emplace_back(r->id, r->rowIndex);
			}
		if (!pending.empty()) m_visualDirty = true;
		const ScriptTarget t = scriptTargetFor(w, listId);
		for (const auto& [refElem, item] : pending)
		{
			if (!w.tree.find(refElem)) continue;   // a previous bind took it out
			rt().fireOnRowBind(t.scriptId, t.elem, item);
		}
	}
}

void WidgetManager::destroyWidget(int id)
{
	m_visualDirty = true;
	if (m_focusWidget == id) m_focusWidget = 0;
	// A dialog that is destroyed rather than closed still has to let go of the
	// input — otherwise takesInput answers for a widget that no longer exists
	// and the whole application is inert with nothing on screen to blame.
	// Silently: OnDismissed goes to a graph that is being torn down.
	while (!m_grabs.empty() && m_grabs.back().widget == id) popGrab(/*notify=*/false);
	m_grabs.erase(std::remove_if(m_grabs.begin(), m_grabs.end(),
		[id](const Grab& g){ return g.widget == id; }), m_grabs.end());
	if (m_tooltipWidget == id)
	{
		m_tooltipWidget = m_tooltipElem = 0;
		m_tooltipHeld = 0.0f; m_tooltipUp = false;
	}
	// A carry whose SOURCE is being destroyed is over, and silently for the
	// source (its script is on its way out, see clear()). Not silently for the
	// zone it was hovering: that one is a different, living widget, it lit up
	// on Enter, and this is its only chance to hear that the thing is gone.
	if (m_dragWidget == id)
	{
		const bool wasActive = m_dragActive;
		const int  overW = m_dragOverWidget, overE = m_dragOverElem;
		m_dragWidget = m_dragElem = 0;
		m_dragArmed = m_dragActive = m_dragAteClick = m_dragReported = false;
		m_dragOverWidget = m_dragOverElem = 0;
		setDropMark(0, 0);
		if (wasActive && overE != 0 && overW != id)
			if (const Instance* zone = find(overW))
			{
				const ScriptTarget t = scriptTargetFor(*zone, overE);
				rt().fireOnDragLeave(t.scriptId, t.elem);
			}
	}
	// …and a zone being destroyed under a carry simply stops being one.
	if (m_dragOverWidget == id) m_dragOverWidget = m_dragOverElem = 0;
	if (Instance* w = find(id))
	{
		HE_LOG_DEBUG(Widget, "Destroying widget id %d", id);
		// Copied for createWidget's reason, in the mirror image: destroy() fires
		// Destruct, Destruct is user graph code, and a Destruct that creates or
		// destroys a widget moves m_instances out from under `w` — after which
		// the very next loop iteration reads a freed embed list.
		std::vector<HorizonCode::InstanceId> scripts;
		scripts.reserve(w->embeds.size() + 1);
		// Embedded widgets are instances of their own and have to go with it.
		appendTeardownOrder(scripts, *w, w->scriptId,
		                    [](const Instance::Embed&) { return true; });
		for (const HorizonCode::InstanceId sid : scripts)
			rt().destroy(sid); // fires "Destruct", then drops it
	}
	else
	{
		HE_LOG_WARN(Widget, "destroyWidget(%d): no such widget (already destroyed?)", id);
	}
	m_instances.erase(std::remove_if(m_instances.begin(), m_instances.end(),
		[&](const Instance& w){ return w.id == id; }), m_instances.end());
}

void WidgetManager::clear()
{
	m_visualDirty = true;
	// Nothing is holding the input any more, because nothing is left to hold it.
	m_grabs.clear();
	m_tooltipWidget = m_tooltipElem = 0;
	m_tooltipHeld = 0.0f; m_tooltipUp = false;
	// A carry in flight is over too, and silently: the element it was about is
	// being destroyed, so there is nobody left to tell. Dropped rather than
	// cancelled for exactly that reason — cancelDrag fires OnDragEnded at a
	// script that is on its way out. Ids, not pointers, so nothing dangles; what
	// this prevents is a reload mid-drag leaving the flag true against ids that
	// have since been reissued to different elements.
	m_dragWidget = m_dragElem = 0;
	m_dragArmed = m_dragActive = m_dragAteClick = m_dragReported = false;
	m_dropWidget = m_dropElem = 0;
	m_dragOverWidget = m_dragOverElem = 0;
	// Fire each widget's "Destruct" and unregister it from the shared runtime
	// (which may also host the level script / GameInstance — so tear down
	// per-instance, don't wipe). Snapshot the ids first: a Destruct handler may
	// itself destroy widgets, mutating m_instances mid-iteration.
	std::vector<HorizonCode::InstanceId> ids;
	ids.reserve(m_instances.size());
	for (const auto& w : m_instances)
	{
		appendTeardownOrder(ids, w, w.scriptId,
		                    [](const Instance::Embed&) { return true; });
	}
	if (!ids.empty()) HE_LOG_DEBUG(Widget, "Clearing %zu live widget(s)", ids.size());
	for (const HorizonCode::InstanceId sid : ids) rt().destroy(sid);
	m_instances.clear();
	m_focusWidget = 0;
	// Nothing is left to hover, so the pointer is over nothing — otherwise the
	// last verdict would outlive the widgets it was about.
	m_pointerOverUI = false;
}

// Each of these changes what the next frame would look like, so each raises the
// visual-dirty flag an event-driven app sleeps on (see consumeVisualDirty).
void WidgetManager::showWidget(int id)
{
	Instance* w = find(id);
	if (!w) return;
	const bool wasUp = w->visible;
	w->visible = true;
	m_visualDirty = true;
	// The widget's Start Focus (UIWidgetTree::startFocus): a menu put up for a
	// gamepad has to have the pad ON something. One that comes back goes on where
	// it was, or another menu shown in between would still have the keyboard.
	if (w->tree.inWorld || w->tree.startFocus == 0) return;
	if (w->focusedElem != 0 && (wasUp || m_focusWidget == id)) return;
	if (!focusIfUsable(id, w->focusedElem)) focusIfUsable(id, w->tree.startFocus);
}
void WidgetManager::hideWidget(int id)
{
	// Hiding a dialog IS closing it. The natural OK button is
	// "OnClicked → Hide Widget (Get Self)", and without this line the grab
	// outlives the picture: takesInput keeps naming a widget the pointer scan
	// skips for being invisible, so every route in refuses everything with
	// nothing on screen to blame for it. Only Escape would get the user out.
	releaseGrabsOf(id);
	if (Instance* w = find(id)) { w->visible = false; m_visualDirty = true; }
}

// Every layer this widget was holding, closed the way closeTopLayer closes one:
// the focus goes back and the widget's own graph hears OnDismissed. Hiding and
// closing are the same event seen from two sides, so they must not differ in
// what they leave behind.
void WidgetManager::releaseGrabsOf(int widgetId)
{
	const Instance* self = find(widgetId);
	const uint32_t window = self ? self->windowId : 0u;
	auto windowOf = [this](const Grab& g)
	{
		const Instance* gw = g.widget != 0 ? find(g.widget) : nullptr;
		return gw ? gw->windowId : 0u;
	};
	// Each pass pops one grab, so the stack's size bounds the loop; a handler
	// that opens the widget again from OnDismissed adds a grab per pop and must
	// not keep it going forever.
	for (std::size_t budget = m_grabs.size(); budget > 0; --budget)
	{
		std::size_t lowest = m_grabs.size();
		for (std::size_t i = 0; i < m_grabs.size(); ++i)
			if (m_grabs[i].widget == widgetId) { lowest = i; break; }
		if (lowest == m_grabs.size()) return;
		// Top down, so a popup opened FROM this dialog goes before the dialog does.
		// Only this window's: a popup in another window is not the dialog's to
		// close, and hiding it here would drop it without a word.
		std::size_t at = m_grabs.size();
		while (--at > lowest)
			if (m_grabs[at].widget == widgetId || windowOf(m_grabs[at]) == window) break;
		popGrabAt(at, /*notify=*/m_grabs[at].widget == widgetId);
	}
}
void WidgetManager::setZOrder(int id, int z) { if (Instance* w = find(id)) { w->zOrder = z; m_visualDirty = true; } }

void WidgetManager::setInWorld(int id)
{
	Instance* w = find(id);
	if (!w || w->tree.inWorld) return;
	w->tree.inWorld = true;
	// A window of its own that no window has: extract(worldWindowOf(id)) draws
	// this widget alone, and no pointer, key or pad of a real window reaches it.
	setWidgetWindow(id, worldWindowOf(id));
}

std::vector<int> WidgetManager::worldWidgets() const
{
	std::vector<int> ids;
	for (const Instance& w : m_instances) if (w.tree.inWorld) ids.push_back(w.id);
	return ids;
}

const HE::UIWidgetTree* WidgetManager::tree(int widgetId) const
{
	const Instance* w = find(widgetId);
	return w ? &w->tree : nullptr;
}

bool WidgetManager::setElementProp(int widgetId, int elemId, const std::string& prop,
                                   const HE::UIPropValue& value)
{
	Instance* w = find(widgetId);
	HE::UIElement* e = w ? w->tree.find(elemId) : nullptr;
	if (!e) return false;
	if (e->getPropAny(prop).type != value.type) return false;   // unknown name or wrong type
	e->setPropAny(prop, value);
	m_visualDirty = true;
	afterScriptWrite(*w, *e, prop);
	return true;
}

bool WidgetManager::isAlive(int id) const   { return find(id) != nullptr; }
bool WidgetManager::isVisible(int id) const
{
	const Instance* w = find(id);
	return w && w->visible;
}
int WidgetManager::zOrder(int id) const
{
	const Instance* w = find(id);
	return w ? w->zOrder : 0;
}

bool WidgetManager::callFunction(int id, const std::string& name)
{
	Instance* w = find(id);
	if (!w)
	{
		HE_LOG_WARN(Widget, "callWidgetFunction('%s') on widget id %d: no such widget",
		            name.c_str(), id);
		return false;
	}
	if (!rt().callFunction(w->scriptId, name, /*requirePublic=*/true))
	{
		// Either the function does not exist or it is not public — both look like
		// "the button does nothing" from the script side.
		HE_LOG_WARN(Widget, "Widget id %d has no public function '%s'", id, name.c_str());
		return false;
	}
	return true;
}

namespace
{
	// Can this kind of value be interpolated at all? A string or a bool has no
	// halfway, and an animation that "eased" one by snapping at the end would be
	// a duration that means nothing.
	bool animatable(HE::UIPropType t)
	{
		return t == HE::UIPropType::Float || t == HE::UIPropType::Color
		    || t == HE::UIPropType::Vec2;
	}

	// One step along the curve. OutBack leaves [0,1] on purpose, so a colour is
	// clamped at the write and a number is not: overshooting a position is the
	// point, overshooting a red channel is a colour nobody chose.
	HE::UIPropValue animLerp(const HE::UIPropValue& from, const HE::UIPropValue& to, float k)
	{
		switch (from.type)
		{
		case HE::UIPropType::Float:
			return HE::UIPropValue::ofFloat(from.f + (to.f - from.f) * k);
		case HE::UIPropType::Vec2:
			return HE::UIPropValue::ofVec2(from.v2 + (to.v2 - from.v2) * k);
		case HE::UIPropType::Color:
		{
			glm::vec4 c = from.col + (to.col - from.col) * k;
			c = glm::clamp(c, glm::vec4(0.0f), glm::vec4(1.0f));
			return HE::UIPropValue::ofColor(c);
		}
		default:
			return to;
		}
	}
}

bool WidgetManager::animate(int widgetId, int elemId, const std::string& prop,
                            const HE::UIPropValue& to, float seconds, HE::UIEase ease)
{
	Instance* w = find(widgetId);
	if (!w) return false;
	HE::UIElement* e = w->tree.find(elemId);
	if (!e) return false;
	const HE::UIPropValue cur = e->getPropAny(prop);
	// A property this element does not have reads back as a default-constructed
	// Float, which would happily "animate" and write nothing. The target's type
	// has to match what is actually there, which also catches "fade the Text".
	if (!animatable(cur.type) || cur.type != to.type) return false;

	// Whatever was running on this property stops here, from wherever it got to
	// — that is what makes a retarget smooth — and it reports nothing, because a
	// cancelled animation did not finish.
	stopAnimations(widgetId, elemId, prop);
	// Before the write below, for the same reason a clip does it before its
	// first frame: one line later this value is the animation's, not the
	// widget's (see Instance::originals).
	rememberOriginal(*w, elemId, prop);

	m_visualDirty = true;
	if (seconds <= 0.0f)
	{
		// A duration turned down to zero is still an instruction: write it, and
		// say it is done, so a graph that waits for the end is not left waiting.
		e->setPropAny(prop, to);
		afterScriptWrite(*w, *e, prop);
		const ScriptTarget t = scriptTargetFor(*w, elemId);
		rt().fireOnAnimationFinished(t.scriptId, t.elem, prop);
		return true;
	}
	Instance::Anim a;
	a.elem = elemId; a.prop = prop; a.from = cur; a.to = to;
	a.dur = seconds; a.ease = ease;
	w->anims.push_back(std::move(a));
	return true;
}

int WidgetManager::stopAnimations(int widgetId, int elemId, const std::string& prop)
{
	Instance* w = find(widgetId);
	if (!w) return 0;
	const std::size_t before = w->anims.size();
	w->anims.erase(std::remove_if(w->anims.begin(), w->anims.end(),
		[&](const Instance::Anim& a)
		{
			if (elemId != 0 && a.elem != elemId) return false;
			if (!prop.empty() && a.prop != prop) return false;
			return true;
		}), w->anims.end());
	const int stopped = static_cast<int>(before - w->anims.size());
	if (stopped) m_visualDirty = true;
	return stopped;
}

// The clips a playing entry draws from, and the id offset they need. One place,
// because "the widget's own or an embed's" is asked by play, by stop and by the
// tick, and three copies of that decision is three chances to forget the offset.
const std::vector<HE::UIAnimClip>* WidgetManager::clipsOf(const Instance& w, int embed,
                                                          int& offset) const
{
	offset = 0;
	if (embed < 0) return &w.tree.animations;
	if (embed >= static_cast<int>(w.embeds.size())) return nullptr;
	offset = w.embeds[embed].idOffset;
	return &w.embeds[embed].animations;
}

// Remember what a property looked like before an animation touched it, unless
// something already did. "Unless" is the whole rule: the second animation on a
// property must not record the first one's mid-flight value as the original.
void WidgetManager::rememberOriginal(Instance& w, int elem, const std::string& prop)
{
	for (const Instance::Original& o : w.originals)
		if (o.elem == elem && o.prop == prop) return;
	const HE::UIElement* e = w.tree.find(elem);
	// A track naming a property the element does not have records nothing:
	// getPropAny would hand back a default-constructed value, and restoring
	// THAT is writing a zero nobody authored. (setPropAny ignores the unknown
	// name on the way back anyway, but a list full of phantom rows is a list
	// nobody can read in a debugger.)
	if (!e) return;
	bool known = false;
	for (const HE::UIPropDesc& pd : e->allProperties()) if (pd.name == prop) { known = true; break; }
	if (!known) return;
	w.originals.push_back({ elem, prop, e->getPropAny(prop) });
}

bool WidgetManager::playAnimation(int widgetId, const std::string& clip, const bool* loop,
                                  HE::UIAnimDirection dir, bool restore)
{
	Instance* w = find(widgetId);
	if (!w || clip.empty()) return false;

	// The widget's own clips first, then each embed's — a page that names a clip
	// means its own, and a component's clips belong to the component.
	int embed = -1, offset = 0;
	const HE::UIAnimClip* c = HE::uiAnimFind(w->tree.animations, clip);
	if (!c)
		for (int i = 0; i < static_cast<int>(w->embeds.size()) && !c; ++i)
			if ((c = HE::uiAnimFind(w->embeds[i].animations, clip)))
			{ embed = i; offset = w->embeds[i].idOffset; }
	if (!c) return false;

	// Two writers on one property is the fight replace-on-same-property exists
	// to prevent, and between a clip and a tween the clip is the more specific
	// instruction. It takes every property it drives.
	for (const HE::UIAnimTrack& tr : c->tracks)
	{
		stopAnimations(widgetId, tr.element + offset, tr.prop);
		// Before the first frame writes anything: this is the state a Restore
		// puts back, and one tick later it would already be the animation's.
		rememberOriginal(*w, tr.element + offset, tr.prop);
	}

	// The clip's first frame is written NOW, not by the next tick. Left to the
	// tick, the frame between here and it draws the widget as authored: a fade-in
	// started from Construct showed the element at full opacity for one frame and
	// then dropped it to 0 to fade it in, which reads as a flicker or a hitch.
	// After rememberOriginal above, so a Restore still puts back the authored
	// value and not this one.
	std::vector<HE::UIAnimSample> samples;
	const float start = HE::uiAnimDirectedTime(dir, 0.0f, HE::uiAnimPlayEnd(*c));

	// Already playing = rewind, not a second player on the same clip.
	for (Instance::Playing& p : w->playing)
		if (p.clip == clip && p.embed == embed)
		{
			p.t = 0.0f;
			p.loop = loop ? *loop : c->loop;
			p.dir = dir; p.restore = restore;
			applyClipAt(*w, *c, offset, start, samples);
			m_visualDirty = true;
			return true;
		}
	Instance::Playing p;
	p.embed = embed; p.clip = clip; p.loop = loop ? *loop : c->loop;
	p.dir = dir; p.restore = restore;
	w->playing.push_back(std::move(p));
	applyClipAt(*w, *c, offset, start, samples);
	m_visualDirty = true;
	return true;
}

void WidgetManager::applyClipAt(Instance& w, const HE::UIAnimClip& c, int offset, float time,
                                std::vector<HE::UIAnimSample>& scratch)
{
	scratch.clear();
	HE::uiAnimEvaluate(c, time, scratch);
	for (const HE::UIAnimSample& s : scratch)
		if (HE::UIElement* e = w.tree.find(s.element + offset))
		{
			// The track's type has to match what is there, for the same reason
			// animate() checks: a clip authored against an element that has
			// since changed type must not write a colour into a number.
			if (e->getPropAny(s.prop).type == s.value.type)
				e->setPropAny(s.prop, s.value);
		}
}

// Put one property back and forget it. Forgetting matters: the entry is what
// makes the NEXT animation on that property record its own starting point, and
// a stale one would restore a value from two animations ago.
void WidgetManager::restoreOne(Instance& w, int elem, const std::string& prop)
{
	for (std::size_t i = 0; i < w.originals.size(); ++i)
	{
		const Instance::Original& o = w.originals[i];
		if (o.elem != elem || o.prop != prop) continue;
		if (HE::UIElement* e = w.tree.find(elem)) e->setPropAny(prop, o.value);
		w.originals.erase(w.originals.begin() + static_cast<long>(i));
		m_visualDirty = true;
		return;
	}
}

int WidgetManager::stopAllAnimations(int widgetId)
{
	return stopAnimationClip(widgetId) + stopAnimations(widgetId);
}

int WidgetManager::restoreOriginalState(int widgetId)
{
	Instance* w = find(widgetId);
	if (!w) return 0;
	// Stopped first, and not optionally: a clip still running would write its
	// own value over the restored one on the next tick, and the node would look
	// like it had done nothing.
	stopAllAnimations(widgetId);
	int n = 0;
	for (const Instance::Original& o : w->originals)
		if (HE::UIElement* e = w->tree.find(o.elem)) { e->setPropAny(o.prop, o.value); ++n; }
	w->originals.clear();
	if (n) m_visualDirty = true;
	return n;
}

int WidgetManager::hostElementId(HorizonCode::InstanceId scriptId, int elem) const
{
	if (!scriptId || elem == 0) return elem;
	for (const Instance& w : m_instances)
		for (const Instance::Embed& em : w.embeds)
			if (em.scriptId == scriptId) return elem + em.idOffset;
	return elem;
}

namespace {
struct ElementKey { int widget = 0; int elem = 0; };
std::mutex                              s_elemMutex;
std::vector<ElementKey>                 s_elems{ ElementKey{} };   // [0] = none
std::unordered_map<uint64_t, uint32_t>  s_elemIds;
} // namespace

uint32_t WidgetManager::elementHandle(int widgetId, int elem)
{
	if (widgetId == 0 || elem == 0) return 0;
	const uint64_t k = (uint64_t(uint32_t(widgetId)) << 32) | uint32_t(elem);
	std::lock_guard<std::mutex> lock(s_elemMutex);
	auto [it, added] = s_elemIds.emplace(k, static_cast<uint32_t>(s_elems.size()));
	if (added) s_elems.push_back({ widgetId, elem });
	return it->second;
}

bool WidgetManager::elementOfHandle(uint32_t handle, int& widgetId, int& elem)
{
	std::lock_guard<std::mutex> lock(s_elemMutex);
	const ElementKey k = handle < s_elems.size() ? s_elems[handle] : ElementKey{};
	widgetId = k.widget;
	elem = k.elem;
	return k.widget != 0;
}

void WidgetManager::setScriptOwner(int widgetId, uint64_t owner)
{
	if (Instance* w = find(widgetId)) w->scriptOwner = owner;
}

uint64_t WidgetManager::scriptOwner(int widgetId) const
{
	const Instance* w = find(widgetId);
	return w ? w->scriptOwner : 0;
}

int WidgetManager::widgetIdForScript(HorizonCode::InstanceId scriptId) const
{
	if (!scriptId) return 0;
	for (const Instance& w : m_instances)
	{
		if (w.scriptId == scriptId) return w.id;
		// An embedded component's graph is its own instance, and "this widget"
		// for it is the page it was grafted into — that page is what owns the
		// elements and the clips its offset points at.
		for (const Instance::Embed& em : w.embeds) if (em.scriptId == scriptId) return w.id;
	}
	return 0;
}

int WidgetManager::stopAnimationClip(int widgetId, const std::string& clip)
{
	Instance* w = find(widgetId);
	if (!w) return 0;
	const std::size_t before = w->playing.size();
	w->playing.erase(std::remove_if(w->playing.begin(), w->playing.end(),
		[&](const Instance::Playing& p){ return clip.empty() || p.clip == clip; }),
		w->playing.end());
	const int stopped = static_cast<int>(before - w->playing.size());
	if (stopped) m_visualDirty = true;
	return stopped;
}

bool WidgetManager::isPlayingAnimation(int widgetId, const std::string& clip) const
{
	const Instance* w = find(widgetId);
	if (!w) return false;
	if (clip.empty()) return !w->playing.empty();
	for (const Instance::Playing& p : w->playing) if (p.clip == clip) return true;
	return false;
}

float WidgetManager::animationTime(int widgetId, const std::string& clip) const
{
	const Instance* w = find(widgetId);
	if (!w) return -1.0f;
	for (const Instance::Playing& p : w->playing) if (p.clip == clip) return p.t;
	return -1.0f;
}

// The element of `w` called `name`, or 0. Same lookup findList does, without the
// type: anything can be animated.
int WidgetManager::elementIdByName(int widgetId, const std::string& name) const
{
	const Instance* w = find(widgetId);
	if (!w || name.empty()) return 0;
	for (const auto& ep : w->tree.elements)
		if (ep && ep->name == name) return ep->id;
	return 0;
}

bool WidgetManager::animateNamed(int widgetId, const std::string& elemName,
                                 const std::string& prop, const HE::UIPropValue& to,
                                 float seconds, HE::UIEase ease)
{
	const int elem = elementIdByName(widgetId, elemName);
	return elem != 0 && animate(widgetId, elem, prop, to, seconds, ease);
}

int WidgetManager::stopAnimationsNamed(int widgetId, const std::string& elemName,
                                       const std::string& prop)
{
	const int elem = elementIdByName(widgetId, elemName);
	return elem == 0 ? 0 : stopAnimations(widgetId, elem, prop);
}

bool WidgetManager::isAnimating() const
{
	// A bar that has no end to report is the one thing here that moves forever.
	if (m_spinning) return true;
	for (const Instance& w : m_instances)
		// The state blends belong here with the tweens and the clips: a button
		// fading from its resting colour to its hovered one changes the picture
		// with nobody touching the machine, which is the whole test. Left out,
		// an event-driven application falls asleep in the middle of the blend
		// and wakes up somewhere in it whenever the next event happens to come.
		// The glide belongs here for the same reason: a list still moving after
		// the wheel stopped is the picture changing with nobody touching the
		// machine, and an application that slept through it would show the throw
		// as a jump the next time an event happened to come.
		if (!w.anims.empty() || !w.playing.empty() || !w.blends.empty() ||
		    !w.scrollVel.empty()) return true;
	return false;
}

void WidgetManager::tick(float dt)
{
	// ── Input glyphs ─────────────────────────────────────────────────────────
	// Asked every tick rather than on a change: nothing tells the UI that the
	// player rebound a key or picked up the pad, and the layout reads the
	// answer the same frame (the keycap is as wide as what is written on it).
	for (auto& w : m_instances)
		for (const auto& ep : w.tree.elements)
			if (ep && ep->type() == HE::UIWidgetType::InputGlyph)
			{
				auto& g = static_cast<HE::UIInputGlyph&>(*ep);
				g.shown = m_inputGlyphSource ? m_inputGlyphSource(g.actionName()) : std::string();
			}
			// Aged whether or not anybody can see it: a message shown on a
			// hidden widget must not be waiting there when the widget comes back.
			else if (dt > 0.0f && ep && ep->type() == HE::UIWidgetType::Toast)
			{
				auto& t = static_cast<HE::UIToast&>(*ep);
				if (!t.shown.empty()) { t.advance(dt); m_visualDirty = true; }
			}

	// ── Element parameter instances follow their material ────────────────────
	if (m_content)
		for (auto& w : m_instances)
			for (const auto& [elemId, materialId] : w.materials)
				if (followMaterialOfParamInstance(*m_content, materialId)) m_visualDirty = true;

	// ── Authored clips ───────────────────────────────────────────────────────
	// Before the single-property ones, so that a tween started DURING a clip
	// (the "animate() replaces a clip's track" half of the rule) has the last
	// word on the property they share within the same frame.
	if (dt > 0.0f)
	{
		// (widget id, clip) of every clip that ended, fired after the walk: a
		// graph reacting to one may create or destroy widgets, which moves
		// m_instances under the reference the walk holds.
		std::vector<std::pair<int, std::string>> clipsEnded;
		for (auto& w : m_instances)
		{
			if (w.playing.empty()) continue;
			std::vector<HE::UIAnimSample> samples;
			for (auto& p : w.playing)
			{
				int offset = 0;
				const std::vector<HE::UIAnimClip>* clips = clipsOf(w, p.embed, offset);
				const HE::UIAnimClip* c = clips ? HE::uiAnimFind(*clips, p.clip) : nullptr;
				if (!c) { p.t = -1.0f; continue; }   // the asset changed under it

				// Playback ends at the LAST KEY, not at the authored length.
				// After it every track is holding a value that will not change
				// again, so the tail is a wait with nothing in it — and a clip
				// that reports finished a second after it visibly finished makes
				// every graph waiting on it late.
				const float end  = HE::uiAnimPlayEnd(*c);
				// A pass, which is the clip's length forwards or backwards and
				// twice it out and back. p.t counts the PASS; what gets sampled
				// is worked out from it below.
				const float span = HE::uiAnimPlaySpan(p.dir, end);
				p.t += dt;
				bool done = false;
				if (p.t >= span)
				{
					// A looping clip never ends, so it never reports one either.
					// Wrapping rather than resetting to 0 keeps a long frame from
					// swallowing the start of the next pass. With no keys there
					// is nothing to loop, and looping forever over nothing is a
					// widget that never stops asking for frames.
					if (p.loop && span > 0.0f) p.t = std::fmod(p.t, span);
					else                       { p.t = span; done = true; }
				}
				applyClipAt(w, *c, offset, HE::uiAnimDirectedTime(p.dir, p.t, end), samples);
				if (done)
				{
					// "Play it and put it back": the properties this clip drove
					// go back to what they were before anything animated them,
					// BEFORE the finished event fires. A graph reacting to the
					// end must not see the last frame of an animation that, as
					// far as this widget is concerned, has been undone.
					if (p.restore)
						for (const HE::UIAnimTrack& tr : c->tracks)
							restoreOne(w, tr.element + offset, tr.prop);
					clipsEnded.emplace_back(w.id, p.clip);
					p.t = -1.0f;
				}
			}
			w.playing.erase(std::remove_if(w.playing.begin(), w.playing.end(),
				[](const Instance::Playing& p){ return p.t < 0.0f; }), w.playing.end());
			m_visualDirty = true;
		}
		// Fired after the lists are settled, like the tweens': a graph reacting
		// to the end may start the next clip on this same widget. The widget is
		// found again for each, since an earlier handler may have destroyed it.
		for (const auto& [widgetId, name] : clipsEnded)
			if (const Instance* w = find(widgetId))
				rt().fireOnClipFinished(w->scriptId, name);
	}

	// ── Animations ───────────────────────────────────────────────────────────
	// Before the Tick events, so a graph that reads a property in its Tick reads
	// the value this frame DRAWS rather than the one before it.
	//
	// Hidden widgets animate too, on purpose: "fade it in" is started on the
	// frame the thing appears, and half of those start while it is still hidden.
	if (dt > 0.0f)
	{
		// Finished ones are collected and fired AFTER both loops: a graph
		// reacting to one may start the next animation on this same widget, or
		// create or destroy widgets, and either moves what the loops hold.
		struct Finished { int widgetId; int elem; std::string prop; };
		std::vector<Finished> finished;
		for (auto& w : m_instances)
		{
			if (w.anims.empty()) continue;
			for (auto& a : w.anims)
			{
				a.t += dt;
				const bool done = a.t >= a.dur;
				HE::UIElement* e = w.tree.find(a.elem);
				if (!e) { a.t = a.dur; continue; }   // element gone: drop it below
				// The last write is the target ITSELF rather than the curve's
				// value at t=1. Belt and braces: every curve here returns
				// exactly 1 at 1 (a test pins that) and the interpolation then
				// lands on the target for every value anyone would animate — so
				// this guards the rounding case nobody has produced, not a bug
				// that was ever seen. It costs a branch.
				e->setPropAny(a.prop, done ? a.to
					: animLerp(a.from, a.to, HE::uiEaseApply(a.ease, a.t / a.dur)));
				if (done) finished.push_back({ w.id, a.elem, a.prop });
			}
			w.anims.erase(std::remove_if(w.anims.begin(), w.anims.end(),
				[](const Instance::Anim& a){ return a.t >= a.dur; }), w.anims.end());
			m_visualDirty = true;
		}
		// The widget is found again for each: an earlier handler may have
		// destroyed it, and scriptTargetFor needs the live Instance.
		for (const Finished& f : finished)
			if (const Instance* w = find(f.widgetId))
			{
				const ScriptTarget t = scriptTargetFor(*w, f.elem);
				rt().fireOnAnimationFinished(t.scriptId, t.elem, f.prop);
			}
	}

	// ── Transitions between states ───────────────────────────────────────────
	// Hover and press stop being a switch and become a journey, for the elements
	// whose "Transition" says how long the journey takes. Everything else has a
	// transition of 0, gets no entry here, and keeps snapping the way it always
	// did — which is why every widget authored before this draws unchanged.
	//
	// After the tweens and before the Tick events, for the same reason the
	// tweens are: what a graph reads in its Tick should be what this frame
	// draws, not what the last one did.
	if (dt > 0.0f)
		for (auto& w : m_instances)
		{
			// What each of the two is heading FOR. Read from the same two fields
			// the render state is filled from further down, so the blend cannot
			// aim somewhere other than where the snap would have landed.
			const int hoverTarget = w.hoveredElem;
			const int pressTarget = (w.pressedElem != 0 && m_wasDown) ? w.pressedElem : 0;

			// Elements that need an entry: the two targets, when they have a
			// transition at all. Anything else in the map is on its way back to 0
			// and stays until it gets there.
			// A new entry starts from what the tick last saw of focus and
			// disabled, or a hover on a focused element would blend its focus
			// in from nothing.
			const auto entryFor = [&w](int elem)
			{
				if (elem == 0) return;
				const HE::UIElement* e = w.tree.find(elem);
				if (!e || e->transition <= 0.0f) return;
				const auto [it, fresh] = w.blends.try_emplace(elem);
				if (!fresh) return;
				it->second.focus    = elem == w.blendFocusElem ? 1.0f : 0.0f;
				it->second.disabled = w.blendDisabled.count(elem) ? 1.0f : 0.0f;
			};
			for (const int elem : { hoverTarget, pressTarget }) entryFor(elem);

			// Focus moved since the last tick: the element it left and the one
			// it landed on both have a journey to make.
			const int focusTarget = w.focusedElem;
			if (focusTarget != w.blendFocusElem)
			{
				if (w.blendSeeded) { entryFor(w.blendFocusElem); entryFor(focusTarget); }
				w.blendFocusElem = focusTarget;
			}
			// Disabled or enabled since the last tick. Only elements that have a
			// Disabled state effect to blend are looked at; the first tick only
			// takes stock, so a widget that starts disabled does not fade into it.
			for (const auto& ep : w.tree.elements)
			{
				const HE::UIElement& e = *ep;
				if (e.transition <= 0.0f ||
				    !e.stateEffects[static_cast<int>(HE::UIEffectState::Disabled)].active()) continue;
				const bool now = !HE::uiElementEffectiveEnabled(w.tree, e);
				if (now == (w.blendDisabled.count(e.id) != 0)) continue;
				if (w.blendSeeded) entryFor(e.id);
				if (now) w.blendDisabled.insert(e.id); else w.blendDisabled.erase(e.id);
			}
			w.blendSeeded = true;

			bool moved = false;
			for (auto it = w.blends.begin(); it != w.blends.end(); )
			{
				const HE::UIElement* e = w.tree.find(it->first);
				// Gone, or the transition was edited down to nothing while this
				// one was running: drop the entry rather than let it crawl. The
				// element goes back to the bools on the very next frame, which
				// is what a transition of 0 means.
				if (!e || e->transition <= 0.0f) { it = w.blends.erase(it); continue; }

				const float step = dt / e->transition;
				auto toward = [step, &moved](float cur, float target)
				{
					if (cur == target) return cur;
					const float next = cur < target ? std::min(target, cur + step)
					                                : std::max(target, cur - step);
					if (next != cur) moved = true;
					return next;
				};
				it->second.hover = toward(it->second.hover, it->first == hoverTarget ? 1.0f : 0.0f);
				it->second.press = toward(it->second.press, it->first == pressTarget ? 1.0f : 0.0f);
				const float focusGoal    = it->first == focusTarget ? 1.0f : 0.0f;
				const float disabledGoal = w.blendDisabled.count(it->first) ? 1.0f : 0.0f;
				it->second.focus    = toward(it->second.focus, focusGoal);
				it->second.disabled = toward(it->second.disabled, disabledGoal);

				// Arrived, and arrived at rest: nothing is left to draw and
				// nothing is left to remember. Kept while the value is 1, because
				// that entry is what the way back out will start from. Focus and
				// disabled need no entry once they have arrived at either end.
				if (it->second.hover == 0.0f && it->second.press == 0.0f &&
				    it->second.focus == focusGoal && it->second.disabled == disabledGoal &&
				    it->first != hoverTarget && it->first != pressTarget)
					it = w.blends.erase(it);
				else
					++it;
			}
			// The picture changed because time passed and for no other reason —
			// the same thing the tooltip's wait has to say about itself.
			if (moved) m_visualDirty = true;
		}

	// ── The clock the spinners read ──────────────────────────────────────────
	// An indeterminate bar moves with nobody touching the machine, so it has to
	// ask for its frames the way the tooltip's wait does. Whether one is up is
	// settled here and remembered, because isAnimating() needs the same answer
	// and a second walk over every element would be the same walk twice.
	if (dt > 0.0f)
	{
		constexpr float kClockWrap = 3600.0f;
		m_uiClock += dt;
		if (m_uiClock >= kClockWrap) m_uiClock -= kClockWrap;
		m_spinning = false;
		for (const auto& w : m_instances)
		{
			if (!w.visible) continue;
			for (const auto& ep : w.tree.elements)
			{
				// An indeterminate bar, a playing sprite sheet, or a material that
				// reads Time (a pulse, a sheen, a panner): the picture is a function
				// of the clock, and an event-driven app has to keep drawing it.
				if (!ep) continue;
				bool moves = ep->movesWithTime();
				if (!moves && m_content)
					if (const auto mit = w.materials.find(ep->id); mit != w.materials.end())
						if (const MaterialAsset* ma = m_content->getMaterial(mit->second))
							moves = HE::matGlslUsesTime(ma->customShaderFragGlsl);
				if (!moves || !HE::uiElementEffectiveVisible(w.tree, *ep)) continue;
				m_spinning = true;
				break;
			}
			if (m_spinning) break;
		}
		if (m_spinning) m_visualDirty = true;
	}

	// ── The glide the wheel left behind ──────────────────────────────────────
	// Scrolling stops where the wheel stopped only on a machine; on paper it
	// carries. The notch already moved the box (processWheel); this is the part
	// that keeps moving it, damped exponentially so it settles rather than
	// creeps, and cut off below a speed that would take a second to cross a
	// pixel.
	if (dt > 0.0f)
		for (auto& w : m_instances)
		{
			if (w.scrollVel.empty()) continue;
			constexpr float kDamping = 0.12f;   // seconds to lose ~63% of it
			constexpr float kStop    = 8.0f;    // canvas units per second
			for (auto it = w.scrollVel.begin(); it != w.scrollVel.end(); )
			{
				HE::UIElement* e = w.tree.find(it->first);
				// Gone, held by the hand, or scrolled into an end: in all three
				// cases there is nothing left to spend. uiScrollBy returning
				// false IS "it did not move", which at the top or the bottom is
				// exactly the throw being over.
				if (!e || it->first == w.draggingScroll ||
				    !HE::uiScrollBy(w.tree, it->first, it->second * dt))
				{ it = w.scrollVel.erase(it); continue; }
				m_visualDirty = true;
				it->second *= std::exp(-dt / kDamping);
				if (std::fabs(it->second) < kStop) it = w.scrollVel.erase(it);
				else                               ++it;
			}
		}

	// ── The tooltip's wait ───────────────────────────────────────────────────
	// The delay IS the feature: a hint that appears the moment the pointer
	// crosses a button is a hint that gets in the way of using it.
	//
	// And this is the one place that has to raise the dirty flag itself. An
	// application draws when something CHANGED; the change here is time passing,
	// which nothing else reports — without this line the tooltip would appear
	// the next time the mouse moves, which is exactly when it is no longer
	// wanted (docs/he-apps-plan.md A2, and the risk list's "forgotten flag").
	if (m_tooltipElem != 0 && !m_tooltipUp)
	{
		constexpr float kTooltipDelay = 0.5f;   // seconds
		m_tooltipHeld += dt > 0.0f ? dt : 0.0f;
		if (m_tooltipHeld >= kTooltipDelay) { m_tooltipUp = true; m_visualDirty = true; }
	}

	// By id, not by reference: a Tick is graph code and may create or destroy
	// widgets (its own included), which moves m_instances. A widget made during
	// the walk first ticks next frame; one destroyed during it is skipped.
	std::vector<int> widgetIds;
	widgetIds.reserve(m_instances.size());
	for (const Instance& w : m_instances) widgetIds.push_back(w.id);
	std::vector<HorizonCode::InstanceId> scripts;
	for (const int widgetId : widgetIds)
	{
		const Instance* w = find(widgetId);
		if (!w || !w->visible) continue;
		// Embedded widgets tick as themselves — a health bar that animates has
		// its own Tick, and it must run while the page holding it is up. All the
		// scripts are read now, before the first of them runs.
		scripts.clear();
		scripts.push_back(w->scriptId);
		for (const Instance::Embed& em : w->embeds) scripts.push_back(em.scriptId);
		for (const HorizonCode::InstanceId sid : scripts) rt().fireTick(sid, dt);
	}

	// ── Variable bindings (UIElement::varBindings) ───────────────────────────
	// After the scripts, so what a Tick just computed is on screen this frame.
	for (auto& w : m_instances)
	{
		if (w.scriptId == 0) continue;
		for (const auto& ep : w.tree.elements)
		{
			if (!ep || ep->varBindings.empty()) continue;
			// An embedded widget's elements are bound to ITS graph's variables:
			// the innermost embed whose id range holds this element.
			HorizonCode::InstanceId sid = w.scriptId;
			int innermost = -1;
			for (const Instance::Embed& em : w.embeds)
				if (ep->id > em.idOffset && ep->id <= em.idMax && em.idOffset > innermost)
				{ innermost = em.idOffset; sid = em.scriptId; }
			for (const auto& [prop, var] : ep->varBindings)
			{
				const HE::UIPropValue cur = ep->getPropAny(prop);
				HE::UIPropValue v;
				// shortcut: an undeclared name reads as Float 0 (Runtime::getVariable),
				// so a binding left behind by a renamed variable shows 0; check
				// variablesSnapshot here if that ever confuses anybody.
				if (!uiPropFromScriptValue(rt().getVariable(sid, var), cur.type, v)) continue;
				if (v.f == cur.f && v.i == cur.i && v.b == cur.b && v.s == cur.s &&
				    v.v2 == cur.v2 && v.col == cur.col) continue;
				ep->setPropAny(prop, v);
				m_visualDirty = true;
				afterScriptWrite(w, *ep, prop);   // what a Set Property node's write is followed by
			}
		}
	}
}

bool uiPropFromScriptValue(const HorizonCode::Value& v, HE::UIPropType want, HE::UIPropValue& out)
{
	using P = HorizonCode::PinType;
	if (v.isArray) return false;
	const bool number = v.type == P::Float || v.type == P::Int || v.type == P::Double;
	const double n = v.type == P::Int ? v.i : v.type == P::Double ? v.d : v.f;
	switch (want)
	{
	case HE::UIPropType::Float:  if (!number) return false; out = HE::UIPropValue::ofFloat(static_cast<float>(n)); return true;
	case HE::UIPropType::Int:    if (!number) return false; out = HE::UIPropValue::ofInt(static_cast<int>(std::lround(n))); return true;
	case HE::UIPropType::Bool:   if (v.type != P::Bool) return false; out = HE::UIPropValue::ofBool(v.b); return true;
	case HE::UIPropType::Vec2:   if (v.type != P::Vec2) return false; out = HE::UIPropValue::ofVec2(v.v2); return true;
	case HE::UIPropType::Color:
		if (v.type != P::Color && v.type != P::Vec4) return false;
		out = HE::UIPropValue::ofColor(v.type == P::Color ? v.col : v.v4); return true;
	case HE::UIPropType::String:
	{
		if (v.type == P::String) { out = HE::UIPropValue::ofString(v.s); return true; }
		if (v.type == P::Bool)   { out = HE::UIPropValue::ofString(v.b ? "true" : "false"); return true; }
		if (!number) return false;
		// A whole number without a tail, anything else as short as it reads.
		char buf[32];
		if (v.type == P::Int) std::snprintf(buf, sizeof buf, "%d", v.i);
		else                  std::snprintf(buf, sizeof buf, "%.6g", n);
		out = HE::UIPropValue::ofString(buf); return true;
	}
	default: return false;
	}
}

namespace
{
	// The item under the pointer in a list, or -1 for padding, a gap or past the
	// end. The list's own numbers (row height, spacing, the offset) are in the
	// units of the widget it was authored in, so the pointer has to be brought
	// all the way into THOSE — canvas scale first, then the embed's scale.
	int listRowAtPointer(const HE::UIWidgetTree& tree, const HE::UIListView& lv,
	                     const HE::UIWidgetCanvas& canvas, float mouseY)
	{
		if (canvas.scaleY <= 0.0f) return -1;
		const HE::UIWidgetRect r = HE::uiElementRect(tree, lv, &canvas);
		float us = 1.0f, vs = 1.0f;
		HE::uiElementUnitScale(tree, lv, us, vs, &canvas);
		if (vs <= 0.0f) return -1;
		return lv.rowAt((mouseY / canvas.scaleY - r.y) / vs);
	}

	// The pointer in a TREE's own units, measured from its top-left corner.
	// Both axes divided by the Y factor, because that is the one factor
	// UITreeView::render draws with (it has no other — see the note there), and
	// a hit test that used the X factor would grab the fold arrow a little to
	// the side of where it is drawn under a non-uniform Stretch canvas.
	bool treeLocalPoint(const HE::UIWidgetTree& tree, const HE::UITreeView& tv,
	                    const HE::UIWidgetCanvas& canvas, float mouseX, float mouseY,
	                    float& localX, float& localY)
	{
		if (canvas.scaleX <= 0.0f || canvas.scaleY <= 0.0f) return false;
		const HE::UIWidgetRect r = HE::uiElementRect(tree, tv, &canvas);
		float us = 1.0f, vs = 1.0f;
		HE::uiElementUnitScale(tree, tv, us, vs, &canvas);
		if (vs <= 0.0f) return false;
		const float k = canvas.scaleY * vs;   // one tree unit, in pixels
		localX = (mouseX - r.x * canvas.scaleX) / k;
		localY = (mouseY - r.y * canvas.scaleY) / k;
		return true;
	}

	// A list's rect in the element's own PIXEL space — the space render() lays
	// the header out in, and therefore the only space a hit test on it may ask
	// its questions in. One helper because the hover cursor, the press and the
	// drag all need it, and three copies of a coordinate transform is how a
	// divider ends up grabbable half a column away from where it is drawn.
	bool listPixelRect(const HE::UIWidgetTree& tree, const HE::UIListView& lv,
	                   const HE::UIWidgetCanvas& canvas, HE::UIWidgetRect& out)
	{
		if (canvas.scaleX <= 0.0f || canvas.scaleY <= 0.0f) return false;
		const HE::UIWidgetRect r = HE::uiElementRect(tree, lv, &canvas);
		out = toPixelRect(r, canvas);
		return true;
	}

	// Is the point on a splitter's DIVIDER, the strip between the two panes?
	// In canvas units, like the rect it is measured against. One function
	// because three things ask it and they must not drift: the press decides
	// whether a drag starts, the hover decides whether the resize cursor is
	// shown, and a cursor that promises a grab the press does not give is worse
	// than no cursor at all.
	bool splitterDividerAt(const HE::UIWidgetTree& tree, const HE::UISplitter& sp,
	                       const HE::UIWidgetCanvas& canvas, float canvasX, float canvasY)
	{
		const HE::UIWidgetRect r = HE::uiElementRect(tree, sp, &canvas);
		float us = 1.0f, vs = 1.0f;
		HE::uiElementUnitScale(tree, sp, us, vs, &canvas);
		const float len = sp.vertical ? r.h : r.w;
		const float divScale = sp.vertical ? vs : us;
		const float div = std::min(sp.dividerSize * divScale, len);
		const float first = sp.clampedRatio(len, divScale) * std::max(0.0f, len - div);
		const float p  = sp.vertical ? canvasY : canvasX;
		const float lo = (sp.vertical ? r.y : r.x) + first;
		return p >= lo && p <= lo + div;
	}

	// The cursor a splitter's divider asks for. Named after what the PANES do,
	// so a vertical splitter (panes stacked) has a divider that moves up and
	// down — the arrows point the way the drag goes, not the way the strip lies.
	HE::UICursor splitterCursor(const HE::UISplitter& sp)
	{
		return sp.vertical ? HE::UICursor::ResizeNS : HE::UICursor::ResizeWE;
	}

	// What a modal dims the rest of the screen with. A plain constant and not a
	// theme role: a scrim is not a colour anybody designs, it is the absence of
	// one, and it has to work on a light page and a dark one alike.
	constexpr glm::vec4 kModalScrim{ 0.0f, 0.0f, 0.0f, 0.45f };

	// ── The open list of a ComboBox ──────────────────────────────────────────
	// Where the dropdown hangs, in the combo's own canvas units. It is computed
	// in ONE place because two things need it and they must not drift: the draw
	// puts the rows there, and the pointer decides which row it is over from the
	// same numbers. Below the box normally, above it when there is no room — a
	// menu that opens off the bottom of the screen is a menu with no last entry.
	HE::UIWidgetRect comboListRect(const HE::UIWidgetTree& tree, const HE::UIComboBox& cb,
	                               const HE::UIWidgetCanvas* canvas)
	{
		const HE::UIWidgetRect box = HE::uiElementRect(tree, cb, canvas);
		float us = 1.0f, vs = 1.0f;
		HE::uiElementUnitScale(tree, cb, us, vs, canvas);
		const float rowH  = cb.optionHeight() * vs;
		const float total = rowH * static_cast<float>(cb.options.size());
		// A context menu hangs from where it was opened, as wide as the element
		// is, and is pushed back inside the canvas: opened near the right or
		// the bottom edge it grows the other way, as every menu does.
		if (const auto* menu = HE::uiCast<HE::UIContextMenu>(&cb))
		{
			const float cw = canvas ? canvas->width : tree.canvasWidth;
			const float ch = canvas ? canvas->height : tree.canvasHeight;
			HE::UIWidgetRect r{ menu->anchorX, menu->anchorY, box.w, total };
			if (r.x + r.w > cw) r.x = std::max(0.0f, r.x - r.w);
			if (r.y + r.h > ch) r.y = std::max(0.0f, r.y - r.h);
			return r;
		}
		// A CARD with a gap, not a lid glued to the box. The box may be a pill,
		// and a rectangle glued under a pill leaves two notches of background
		// where its bottom corners curve away — while a card that stands off it
		// reads correctly at every rounding, which is what a menu has to do when
		// the shape it hangs from is the author's to choose.
		const float gap   = 4.0f * vs;
		const float below = box.y + box.h + gap;
		const float space = (canvas ? canvas->height : tree.canvasHeight) - below;
		HE::UIWidgetRect r{ box.x, below, box.w, total };
		if (total > space && box.y - gap - total >= 0.0f) r.y = box.y - gap - total;
		return r;
	}

	// Which option the pointer is over, or -1 for "not on the list at all" —
	// which is the click that closes it without picking anything.
	int comboOptionAtPointer(const HE::UIWidgetTree& tree, const HE::UIComboBox& cb,
	                         const HE::UIWidgetCanvas& canvas, float mouseX, float mouseY)
	{
		if (cb.options.empty() || canvas.scaleX <= 0.0f || canvas.scaleY <= 0.0f) return -1;
		const HE::UIWidgetRect r = comboListRect(tree, cb, &canvas);
		const float cx = mouseX / canvas.scaleX, cy = mouseY / canvas.scaleY;
		if (cx < r.x || cx > r.x + r.w || cy < r.y || cy > r.y + r.h) return -1;
		const float rowH = r.h / static_cast<float>(cb.options.size());
		if (rowH <= 0.0f) return -1;
		const int i = static_cast<int>((cy - r.y) / rowH);
		return (i >= 0 && i < static_cast<int>(cb.options.size())) ? i : -1;
	}

	// Is `elemId` inside `ancestorId` (or is it that element)? What "the pointer
	// is still on this list" means when it is really on a button in one of its
	// rows.
	bool isSelfOrDescendant(const HE::UIWidgetTree& tree, int ancestorId, int elemId)
	{
		return firstAncestorWhere(tree, elemId,
			[ancestorId](const HE::UIElement& e) { return e.id == ancestorId; }) != nullptr;
	}
}

bool WidgetManager::isInteractive(const Instance& w, const HE::UIElement& e) const
{
	if (e.interactive()) return true;
	// Something you can pick up takes the pointer by definition. Without this a
	// draggable panel that binds no click is not "interactive", the press
	// bubbles past it to whatever is, and nothing ever arms: a flag that says
	// "the pointer does something here" has to be one of the answers to "does
	// the pointer do something here".
	if (e.draggable) return true;
	// …and so does anything its author says does (UIElement::takesPointer).
	if (e.takesPointer) return true;
	// Bound by a pointer-event node? (elem 0 = any element.) eventBindingsOf
	// serves interpreted (Event nodes) and compiled (static tables) scripts alike.
	// The bindings to ask are the ones of the script that OWNS this element, and
	// they name it by its own id — for an embedded widget both differ.
	const ScriptTarget target = scriptTargetFor(w, e.id);
	for (const auto& b : rt().eventBindingsOf(target.scriptId))
		if (b.elem == 0 || b.elem == target.elem)
		{
			const std::string& n = b.name;
			if (n == "OnClicked" || n == "OnPressed"    || n == "OnReleased" ||
			    n == "OnHoverEnter" || n == "OnHoverExit")
				return true;
		}
	return false;
}

bool WidgetManager::pointerWouldHit(uint32_t windowId, float vpWidth, float vpHeight, float x, float y)
{
	if (topGrabOf(windowId)) return true;   // a dialog, an open menu or a dropdown owns the whole window
	// topmostHit asks which window the mouse is in; for the length of the question it is this one.
	const uint32_t was = m_pointerWindow;
	m_pointerWindow = windowId;
	const bool hit = topmostHit(vpWidth, vpHeight, x, y).widget != nullptr;
	m_pointerWindow = was;
	return hit;
}

// Topmost hit-testable element under a point. The pointer asks this, and so
// does a file being dragged in — one arithmetic with two callers, because the
// day they are two is the day the drop lands somewhere other than the highlight
// promised.
WidgetManager::PointerHit WidgetManager::topmostHit(float vpWidth, float vpHeight,
                                                    float x, float y)
{
	PointerHit hit;
	long long topKey = 0;
	for (auto& w : m_instances)
	{
		if (!w.visible) continue;
		// A layer is up and this is not it: inert, all the way down. The
		// same question every other way in asks (takesInput).
		if (!takesInput(w.id)) continue;
		// …and it has to be in the window the mouse is actually in.
		if (w.windowId != m_pointerWindow) continue;
		// Same resolution the draw uses (see extract) — a hit test on a
		// differently-scaled canvas is a button that is not where it looks.
		const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
		const float sx = canvas.scaleX;
		const float sy = canvas.scaleY;
		// The scan only reads (UILayoutScope.h), so every rect and inherited
		// state is solved once for this widget rather than once per question.
		HE::UILayoutScope layout(w.tree, &canvas);
		layout.memoizeValues();
		for (const auto& ep : w.tree.elements)
		{
			const HE::UIElement& e = *ep;
			// hitTestable false = transparent to the pointer: the only way
			// out of the stack. Asked first because it is one field — the
			// tests below are a conjunction, so their order changes nothing
			// but the cost (CORE-702).
			if (!e.hitTestable) continue;
			if (!HE::uiElementEffectiveVisible(w.tree, e)) continue;
			// Disabled is inert, all the way down: a greyed-out button that
			// still hovers and clicks is the classic UI lie.
			if (!HE::uiElementEffectiveEnabled(w.tree, e)) continue;
			// Faded to nothing means gone — a menu at opacity 0 must not
			// keep swallowing the clicks meant for what is behind it.
			if (HE::uiElementEffectiveOpacity(w.tree, e) <= 0.001f) continue;
			HE::UIWidgetRect r = HE::uiElementRect(w.tree, e, &canvas);
			// Rotated? Then the pointer is turned back into the element's
			// own unrotated space and the test stays a plain rectangle —
			// a tilted button has to be clickable where it LOOKS, and its
			// corners are the parts that move the furthest.
			float mcx = x / sx, mcy = y / sy;
			if (HE::UIRotation rot; HE::uiElementRotation(w.tree, e, rot, &canvas))
				HE::uiUnrotatePoint(rot, mcx, mcy, mcx, mcy);
			const float testX = mcx * sx, testY = mcy * sy;
			// A clipping ancestor cuts the hit area down with the picture:
			// the half of a list row that hangs out of its box is not
			// visible, so it must not be clickable either.
			HE::UIWidgetRect clip{};
			if (HE::uiElementClipRect(w.tree, e, clip, &canvas))
			{
				const float cx0 = std::max(r.x, clip.x), cy0 = std::max(r.y, clip.y);
				const float cx1 = std::min(r.x + r.w, clip.x + clip.w);
				const float cy1 = std::min(r.y + r.h, clip.y + clip.h);
				if (cx1 <= cx0 || cy1 <= cy0) continue;   // fully cut off
				r.x = cx0; r.y = cy0; r.w = cx1 - cx0; r.h = cy1 - cy0;
			}
			const float x0 = r.x * sx, y0 = r.y * sy;
			const float x1 = (r.x + r.w) * sx, y1 = (r.y + r.h) * sy;
			if (testX < x0 || testX > x1 || testY < y0 || testY > y1)
				continue;
			const long long key = (long long)w.zOrder * 1000000 + elementSortKey(w.tree, e);
			if (!hit.widget || key >= topKey)
			{
				hit.widget = &w; hit.elem = e.id;
				topKey = key; hit.cursor = e.hoverCursor;
				hit.interactive = isInteractive(w, e);
				// A text field asks for the I-beam by BEING a text field.
				// Only when the author picked nothing else: an explicit
				// hoverCursor is a decision and stays one.
				if (hit.cursor == HE::UICursor::Default &&
				    e.type() == HE::UIWidgetType::TextInput)
					hit.cursor = HE::UICursor::Text;
				// …and a link asks for the hand, by being under the pointer
				// rather than by the label being under it: the words around a
				// link are not clickable and must not say they are.
				if (hit.cursor == HE::UICursor::Default &&
				    e.type() == HE::UIWidgetType::Text &&
				    !linkAtPoint(w, e.id, x, y).empty())
					hit.cursor = HE::UICursor::Hand;
				// …and a label somebody may select in asks for the I-beam, for
				// the same reason the field does: the shape is what tells a
				// reader that the words can be picked up at all.
				if (hit.cursor == HE::UICursor::Default)
					if (const auto* lb = HE::uiCast<HE::UIText>(&e))
						if (lb->selectionEnabled()) hit.cursor = HE::UICursor::Text;
				// …and a splitter asks for the arrows only where it can be
				// GRABBED. Its rect covers both panes, so asking by type alone
				// would put a resize cursor over the whole thing and promise a
				// drag that a press there does not start.
				if (hit.cursor == HE::UICursor::Default)
					if (const auto* sp = HE::uiCast<HE::UISplitter>(&e))
						if (splitterDividerAt(w.tree, *sp, canvas, mcx, mcy))
							hit.cursor = splitterCursor(*sp);
				// …and a table's column divider, for exactly that reason: a
				// list's rect is mostly rows, and the seams are a few pixels of
				// it. Asked of the same geometry the drawing used.
				if (hit.cursor == HE::UICursor::Default)
					if (const auto* lv = HE::uiCast<HE::UIListView>(&e);
					    lv && lv->resizableColumns)
					{
						HE::UIWidgetRect pxr{};
						if (listPixelRect(w.tree, *lv, canvas, pxr) &&
						    lv->headerAtPoint(pxr, x, y).divider)
							hit.cursor = HE::UICursor::ResizeWE;
					}
			}
		}
	}
	return hit;
}

// ── The frame of a window that has none (docs/he-apps-plan.md F3) ───────────
HE::UIWindowHit WidgetManager::windowHitAt(float vpWidth, float vpHeight,
                                           float x, float y, float borderPx)
{
	// A press that is already on a widget owns the pointer until it is let go.
	// Without this, dragging a slider that sits in the title bar and wandering a
	// few pixels upwards would hand the window to the window manager mid-drag —
	// the value would stop following the mouse and the window would start.
	if (m_dragArmed || m_dragActive) return HE::UIWindowHit::Normal;
	for (const auto& w : m_instances)
		if (w.draggingSlider || w.draggingText || w.draggingSplit || w.draggingScroll ||
		    w.draggingColor || w.draggingColumn)
			return HE::UIWindowHit::Normal;

	// The edges come before the picture: a title bar that runs to the very top
	// of the window would otherwise cover the band the top edge is grabbed by,
	// and there is nowhere else to put that band.
	const HE::UIWindowHit edge = HE::uiWindowEdgeAt(vpWidth, vpHeight, x, y, borderPx);
	if (edge != HE::UIWindowHit::Normal) return edge;

	// Anything that takes clicks itself keeps them. This is why the close button
	// on a custom title bar still closes instead of moving the window.
	const PointerHit hit = topmostHit(vpWidth, vpHeight, x, y);
	if (hit.interactive) return HE::UIWindowHit::Normal;

	// …and only now, is this part of the window a handle? Asked GEOMETRICALLY
	// rather than through the hit test above: a title bar is a container, and
	// containers are hitTestable = false by construction (UIElements.h) — the
	// one scan would never see it, and making it hit-testable to be draggable
	// would swallow the clicks of everything inside it.
	bool drag = false;
	long long topKey = 0;
	for (auto& w : m_instances)
	{
		if (!w.visible || !takesInput(w.id) || w.windowId != m_pointerWindow) continue;
		const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
		const float sx = canvas.scaleX, sy = canvas.scaleY;
		HE::UILayoutScope layout(w.tree, &canvas);
		layout.memoizeValues();
		for (const auto& ep : w.tree.elements)
		{
			const HE::UIElement& e = *ep;
			if (!e.windowDrag) continue;
			if (!HE::uiElementEffectiveVisible(w.tree, e)) continue;
			if (HE::uiElementEffectiveOpacity(w.tree, e) <= 0.001f) continue;
			HE::UIWidgetRect r = HE::uiElementRect(w.tree, e, &canvas);
			float mcx = x / sx, mcy = y / sy;
			if (HE::UIRotation rot; HE::uiElementRotation(w.tree, e, rot, &canvas))
				HE::uiUnrotatePoint(rot, mcx, mcy, mcx, mcy);
			HE::UIWidgetRect clip{};
			if (HE::uiElementClipRect(w.tree, e, clip, &canvas))
			{
				const float cx0 = std::max(r.x, clip.x), cy0 = std::max(r.y, clip.y);
				const float cx1 = std::min(r.x + r.w, clip.x + clip.w);
				const float cy1 = std::min(r.y + r.h, clip.y + clip.h);
				if (cx1 <= cx0 || cy1 <= cy0) continue;
				r.x = cx0; r.y = cy0; r.w = cx1 - cx0; r.h = cy1 - cy0;
			}
			const float testX = mcx * sx, testY = mcy * sy;
			if (testX < r.x * sx || testX > (r.x + r.w) * sx ||
			    testY < r.y * sy || testY > (r.y + r.h) * sy)
				continue;
			// Topmost wins, the same key the draw and the hit test rank by: a
			// dialog laid over the title bar is not a handle for the window.
			const long long key = (long long)w.zOrder * 1000000 + elementSortKey(w.tree, e);
			if (!drag || key >= topKey) { drag = true; topKey = key; }
		}
	}
	return drag ? HE::UIWindowHit::Drag : HE::UIWindowHit::Normal;
}

bool WidgetManager::processPointer(uint32_t windowId, float vpWidth, float vpHeight,
                                   float mouseX, float mouseY,
                                   bool primaryDown, bool valid,
                                   bool secondaryDown)
{
	// Where the mouse is, which is one window at a time. Written before any
	// scan runs, because every one of them asks.
	m_pointerWindow = windowId;
	// Remembered for the calls that get no frame with them: a context menu opens
	// at the pointer, a tooltip is drawn beside it, and a popup is placed in a
	// canvas that needs the viewport. The MAIN window's, only: a popup placed
	// against the size of a 300-pixel tool window would be clamped into a
	// corner of the window it actually opens in.
	if (windowId == 0) { m_lastViewportW = vpWidth; m_lastViewportH = vpHeight; }
	// Did the POINTER move, or is this just the next frame? An application calls
	// this every frame whether the mouse stirred or not, so "where the mouse is"
	// arrives sixty times a second and would otherwise outvote the keyboard on
	// everything the two of them share — a menu's highlight, above all.
	const bool moved = valid && (mouseX != m_pointerX || mouseY != m_pointerY);
	if (valid) { m_pointerX = mouseX; m_pointerY = mouseY; m_pointerVpW = vpWidth; m_pointerVpH = vpHeight; }

	// ── An open dropdown owns the pointer ────────────────────────────────────
	// Its list hangs OUTSIDE the combo's own rectangle, and every rectangle the
	// scan below knows is an element's own — so the scan cannot see it, and
	// nothing short of owning the pointer outright would work. Nothing
	// underneath hears any of it.
	//
	// ── Everything here commits on RELEASE, never on the press ───────────────
	// Which is what a choice IS: pressing aims, letting go decides, and until
	// you let go you may still change your mind by moving. A dropdown that
	// picks the row the moment the button goes down takes the decision away
	// half a gesture early, and it feels exactly as wrong as it is — that was
	// the report this comes from.
	//
	// It also gets press-drag-release for nothing: hold the button, run down
	// the list, let go on the entry you want. That is how a menu has worked
	// since menus existed, and it falls out of committing on the release rather
	// than being a second code path.
	// ── An open menu owns the pointer, and the strip owns its own band ───────
	// Before the dropdown block because the bar is the application's chrome and
	// sits above every page. It never steals from a dialog, though: the strip
	// only answers while nothing else holds the input.
	// …and only in the main window, which is the only one that draws a bar.
	if (windowId == 0 && m_menuOpen >= 0 && !m_grabs.empty() &&
	    m_grabs.back().kind == Grab::Kind::MenuBar)
	{
		const int overTitle = valid ? menuTitleAt(mouseX, mouseY) : -1;
		const int overItem  = valid ? menuItemAt(mouseX, mouseY) : -1;
		// Walking onto another title switches menus without letting go. That is
		// the one thing a menu BAR does which a dropdown cannot, so it is the one
		// thing worth a test of its own.
		if (moved && overTitle >= 0 && overTitle != m_menuOpen) openMenuAt(overTitle);
		if (moved && m_menuHover != overItem) { m_menuHover = overItem; m_visualDirty = true; }
		m_hoverCursor = HE::UICursor::Default;

		if (primaryDown && !m_wasDown && overTitle >= 0)
		{
			// Pressing the open title again closes it — the same click that
			// opened it, used the other way round.
			if (overTitle == m_menuOpen) closeMenu();
			else                         openMenuAt(overTitle);
		}
		else if (!primaryDown && m_wasDown)
		{
			// Letting go decides, exactly as it does in a dropdown. On a title
			// it decides nothing: that release belongs to the press that opened
			// the menu, and closing there would make a menu impossible to click.
			if (overItem >= 0)
			{
				const HE::AppMenu& m = m_menuBar[static_cast<std::size_t>(m_menuOpen)];
				const std::string id = m.items[static_cast<std::size_t>(overItem)].id;
				closeMenu();
				if (id.empty()) {}
				else if (m_menuItemSink) m_menuItemSink(id);
				else if (const HorizonCode::InstanceId gi = rt().gameInstance())
					rt().fireOnMenuItem(gi, 0, id);
			}
			else if (overTitle < 0)
			{
				// Outside the whole thing closes it. INSIDE the card but not on
				// an entry — a separator, or the padding — decides nothing and
				// leaves it open: a line is not a row, and closing on it would
				// punish an aim that was off by three pixels.
				float px = 0.0f, py = 0.0f, pw = 0.0f, ph = 0.0f;
				const bool inCard = menuPopupRect(px, py, pw, ph) && valid &&
				                    mouseX >= px && mouseX < px + pw &&
				                    mouseY >= py && mouseY < py + ph;
				if (!inCard) closeMenu();
			}
		}
		m_wasDown = primaryDown;
		m_wasSecondaryDown = secondaryDown;
		m_pointerOverUI = true;
		return true;
	}
	if (windowId == 0 && !m_menuBar.empty() && !m_menuNative && m_grabs.empty() && valid &&
	    mouseY < menuBarHeight())
	{
		// Closed, but the strip is still there: a click on it opens a menu and a
		// click on its empty part reaches nothing underneath. A bar that let the
		// page beneath be clicked through it would not be a bar.
		if (primaryDown && !m_wasDown)
			openMenuAt(menuTitleAt(mouseX, mouseY));
		m_hoverCursor = HE::UICursor::Default;
		m_wasDown = primaryDown;
		m_wasSecondaryDown = secondaryDown;
		m_pointerOverUI = true;
		return true;
	}

	if (!m_grabs.empty() && m_grabs.back().kind == Grab::Kind::Dropdown)
	{
		const Grab g = m_grabs.back();
		Instance* w = find(g.widget);
		auto* cb = w ? HE::uiCast<HE::UIComboBox>(w->tree.find(g.elem)) : nullptr;
		if (!w || !cb) popGrab(/*notify=*/false);   // it went away under us
		else
		{
			const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);
			const int over = valid
				? comboOptionAtPointer(w->tree, *cb, canvas, mouseX, mouseY) : -1;
			// Only a pointer that MOVED takes the highlight. Without that the
			// arrow keys were unusable: they set the highlighted row, this ran
			// on the very next frame with the mouse parked somewhere else, and
			// put it back — which looks exactly like the row flashing and the
			// selection snapping home, because that is what it was.
			//
			// It is also how every menu behaves: the keyboard has it until the
			// mouse is moved, and then the mouse has it.
			if (moved && cb->hoverIndex != over) { cb->hoverIndex = over; m_visualDirty = true; }
			m_hoverCursor = HE::UICursor::Default;
			// The row under the pointer when the button comes UP is the one
			// that is chosen — and a release with nothing under it closes the
			// list without choosing, which is the same decision made the other
			// way and therefore happens at the same moment.
			if (!primaryDown && m_wasDown)
			{
				// Closed first: the handler may open something of its own.
				popGrab(/*notify=*/false);
				pickDropdownOption(g.widget, g.elem, over);
			}
			// Right-click closes it too — on ITS release, for the same reason.
			// A menu that one button dismisses and the other does not is a menu
			// that behaves differently depending on which finger you used.
			if (!secondaryDown && m_wasSecondaryDown && !m_grabs.empty() &&
			    m_grabs.back().kind == Grab::Kind::Dropdown)
				popGrab(/*notify=*/false);
			m_wasDown = primaryDown;
			// BOTH edges settle here, not just the left one: a right button held
			// across the close would otherwise read as a fresh press next frame
			// and open a context menu nobody asked for.
			m_wasSecondaryDown = secondaryDown;
			m_pointerOverUI = true;
			return true;
		}
	}

	// Topmost hit-testable element under the pointer, across all visible
	// widgets: highest (widget zOrder, element sort key) wins — the same order
	// the draw paints in, so what you SEE on top is what the pointer meets.
	//
	// "Topmost" is the whole rule, and it is not "topmost among the ones that
	// react": an element that is hit-testable takes the pointer even when it
	// does nothing with it, and what lies under it stays untouched. Anything
	// else means a panel drawn over a button is a panel you can click straight
	// through. Decoration opts out by being hitTestable = false, which is what
	// that flag has always claimed to mean.
	// Rows a list can show may have changed since the last frame (the count was
	// set, it was scrolled, the window resized). Done before the hit test, not
	// after the draw, so a row that has just appeared is clickable in the same
	// frame it becomes visible.
	syncLists();

	const PointerHit ph = valid ? topmostHit(vpWidth, vpHeight, mouseX, mouseY)
	                            : PointerHit{};
	Instance* topW = ph.widget;
	int  topElem = ph.elem;
	// The element the pointer LANDED on, before the bubbling below moves the
	// event to whoever reacts. A list highlights the row under the pointer even
	// when what is under it is a button in that row, and only the raw hit can
	// answer that.
	const int topHit = ph.elem;
	bool topActs = ph.interactive;      // does the winner actually take events?
	HE::UICursor topCursor = ph.cursor;
	// The winner blocks either way. Who RECEIVES the hover, the press and the
	// focus is decided from there — and it bubbles UP, never down: a click on a
	// button's caption is a click on the button, and so is one on the icon next
	// to it. That is what makes a button out of several children behave like one
	// thing. Only when nothing on the way up reacts does the pointer stop dead,
	// which is the blocking half of the rule.
	if (!topActs && topW)
	{
		const HE::UIElement* hit = topW->tree.find(topElem);
		topElem = 0;
		if (hit)
			if (const HE::UIElement* p = firstAncestorWhere(topW->tree, hit->parentId,
			        [&](const HE::UIElement& c) { return isInteractive(*topW, c); }))
			{
				topElem = p->id;
				// The cursor comes with the element that took the pointer,
				// unless the thing under it named one of its own.
				if (topCursor == HE::UICursor::Default) topCursor = p->hoverCursor;
			}
	}
	m_hoverCursor = topCursor; // app maps this to a system cursor

	// ── Which tooltip is being waited out ────────────────────────────────────
	// The nearest thing under the pointer that has something to say. A caption
	// on a button carries no tooltip and the button does — and the pointer being
	// on the caption is still the pointer being on the button, which is why this
	// walks up from the RAW hit rather than from whatever took the click.
	{
		int tipW = 0, tipE = 0;
		if (topW && topHit != 0)
		{
			if (const HE::UIElement* e = firstAncestorWhere(topW->tree, topHit,
			        [](const HE::UIElement& c) { return !c.tooltip.empty(); }))
			{ tipW = topW->id; tipE = e->id; }
		}
		if (tipW != m_tooltipWidget || tipE != m_tooltipElem)
		{
			// One that was already showing has to be taken off the screen, and
			// that is a change even though nothing was drawn yet this frame.
			if (m_tooltipUp) m_visualDirty = true;
			m_tooltipWidget = tipW; m_tooltipElem = tipE;
			m_tooltipHeld = 0.0f; m_tooltipUp = false;
		}
	}

	const bool pressEdge   = primaryDown && !m_wasDown;
	const bool releaseEdge = !primaryDown && m_wasDown;
	const bool secondEdge  = secondaryDown && !m_wasSecondaryDown;
	const bool secondUp    = !secondaryDown && m_wasSecondaryDown;
	m_wasSecondaryDown = secondaryDown;

	// ── Which scrollbar thumb this press would take ──────────────────────────
	// Settled once and BEFORE the per-widget loop, because it is a
	// topmost-wins question the way the wheel's is, and that loop runs in
	// creation order — which is not the order things are stacked in. Asking
	// inside it would let two overlapping widgets both grab the same press.
	Instance* thumbW    = nullptr;
	int       thumbElem = 0;
	float     thumbGrab = 0.0f;
	if (pressEdge)
	{
		const auto byZ = widgetsByZ(m_instances, m_pointerWindow, /*topFirst=*/true,
			[this](const Instance& w) { return takesInput(w.id); });
		for (Instance* wp : byZ)
		{
			float g = 0.0f;
			if (const int t = scrollThumbAtPointer(*wp, vpWidth, vpHeight, mouseX, mouseY, g))
			{ thumbW = wp; thumbElem = t; thumbGrab = g; break; }
		}
	}

	// The two widgets the loop below has to recognise, as ids: everything from
	// here on can run graph code, and a handler that creates or destroys a
	// widget moves m_instances, which makes the pointers above compare equal to
	// nothing.
	const int topWId   = topW ? topW->id : 0;
	const int thumbWId = thumbW ? thumbW->id : 0;

	// ── A press on nothing closes a popup ────────────────────────────────────
	// That IS the difference between a popup and a modal: one is dismissed by
	// looking somewhere else, the other has to be answered. `topW` can only be
	// the popup itself here — everything else was already refused by
	// takesInput — so "nothing was hit" means "nothing of the popup was hit".
	if ((pressEdge || secondEdge) && topW == nullptr && !m_grabs.empty() &&
	    m_grabs.back().kind == Grab::Kind::Popup)
	{
		closeTopLayer();
		m_wasDown = primaryDown;
		// The click belonged to the UI: it dismissed the menu, and it must not
		// also fire into the world behind it.
		m_pointerOverUI = true;
		return true;
	}

	// ── The other button ─────────────────────────────────────────────────────
	// Fired at the nearest element above the hit that is actually listening for
	// it, so a right-click on a row's label reaches the row. Its own event and
	// not a flag on OnClicked: a right-click opens things, it never presses one.
	if (secondEdge && topW && topHit != 0)
	{
		ScriptTarget listener;
		if (firstAncestorWhere(topW->tree, topHit, [&](const HE::UIElement& e)
		    {
			    const ScriptTarget t = scriptTargetFor(*topW, e.id);
			    for (const auto& b : rt().eventBindingsOf(t.scriptId))
				    if (b.name == "OnRightClicked" && (b.elem == 0 || b.elem == t.elem))
				    { listener = t; return true; }
			    return false;
		    }))
			rt().fireOnRightClicked(listener.scriptId, listener.elem);
	}

	// …and when it comes UP over an element that has a ContextMenu placed under
	// it (or under one of its ancestors), that menu opens at the pointer. On the
	// release, because the open list closes on a right button's release: opened
	// on the press, the same click would shut it again.
	if (secondUp && valid && topW && topHit != 0)
	{
		int menuElem = 0;
		firstAncestorWhere(topW->tree, topHit, [&](const HE::UIElement& e)
		{
			for (const auto& c : topW->tree.elements)
				if (c && c->parentId == e.id && c->type() == HE::UIWidgetType::ContextMenu &&
				    static_cast<const HE::UIContextMenu&>(*c).openOnRightClick)
				{ menuElem = c->id; return true; }
			return false;
		});
		if (menuElem != 0 && openContextMenuAt(*topW, menuElem, vpWidth, vpHeight, mouseX, mouseY))
		{
			m_pointerOverUI = true;
			return true;
		}
	}

	// ── An armed press that has travelled far enough is a drag ───────────────
	// The threshold is the whole difference between a draggable thing you can
	// still click and one you cannot. Measured from where the press landed, not
	// from the last frame: a slow drag crosses no single frame's distance and is
	// still a drag.
	if (m_dragArmed && !m_dragActive && primaryDown && valid)
	{
		const float dx = mouseX - m_dragStartX, dy = mouseY - m_dragStartY;
		if (dx * dx + dy * dy >= kDragThreshold * kDragThreshold)
		{
			m_dragActive = true;
			// Whatever this press was going to be, it is not a click any more.
			m_dragAteClick = true;
			m_dragReported = false;
			m_dragOverWidget = m_dragOverElem = 0;
			m_visualDirty = true;
			if (Instance* src = find(m_dragWidget))
			{
				const ScriptTarget s = scriptTargetFor(*src, m_dragElem);
				rt().fireOnDragStarted(s.scriptId, s.elem);
			}
		}
	}
	// The pointer went away under a carry (captured, off the viewport). Nothing
	// can be let go over a place the pointer is not, so it goes back.
	if (m_dragActive && !valid) cancelDrag();
	// …and while it IS being carried, the source hears where the hand is. Only
	// on a MOVE: the pointer is reported every frame, and a graph that binds
	// "moved" to move a ghost would otherwise run sixty times a second for a
	// hand that is still. The first report goes out on the lift itself — the
	// hand is already past the threshold then, and a ghost that only caught up
	// on the NEXT movement would start where the press was, not where it is.
	// In the source widget's canvas units, the space Position lives in.
	if (m_dragActive && (!m_dragReported || mouseX != m_dragLastX || mouseY != m_dragLastY))
	{
		m_dragReported = true;
		m_dragLastX = mouseX; m_dragLastY = mouseY;
		if (Instance* src = find(m_dragWidget))
		{
			const HE::UIWidgetCanvas canvas =
				resolveCanvas(src->tree, src->windowId, vpWidth, vpHeight);
			const glm::vec2 p(canvas.scaleX > 0.0f ? mouseX / canvas.scaleX : mouseX,
			                  canvas.scaleY > 0.0f ? mouseY / canvas.scaleY : mouseY);
			const ScriptTarget s = scriptTargetFor(*src, m_dragElem);
			rt().fireOnDragMoved(s.scriptId, s.elem, p);
			// A handler may have ended the drag (destroyed the widget, called
			// cancel). The mark below is only for a carry that still exists.
		}
	}
	// …and the mark follows: the same highlight the file drop uses, because it
	// answers the same question. The target hears it too, once per crossing.
	if (m_dragActive)
	{
		Instance* tw = nullptr;
		const int te = dragTargetUnder(vpWidth, vpHeight, mouseX, mouseY, &tw);
		setDropMark(te != 0 && tw ? tw->id : 0, te);
		setDragOver(te != 0 ? tw : nullptr, te);
	}

	// By id, found again for each: a handler (OnClicked, OnHovered...) may create
	// or destroy widgets, which moves m_instances under a held reference or
	// iterator. A widget made during the pass is first seen by the next event.
	std::vector<int> widgetIds;
	widgetIds.reserve(m_instances.size());
	for (const Instance& inst : m_instances) widgetIds.push_back(inst.id);
	for (const int widgetId : widgetIds)
	{
		Instance* current = find(widgetId);
		if (!current) continue;   // destroyed by an earlier widget's handler
		Instance& w = *current;
		const bool isTop = topWId == widgetId;
		const int  hot   = isTop ? topElem : 0;
		// Hover, press and focus are DRAWN states (a button lights up, a field
		// takes the ring), so a change in any of them is a reason to redraw —
		// and mere pointer movement that changes none of them is not. Sampled
		// before this widget's block runs, compared after it.
		const int wasHovered = w.hoveredElem, wasPressed = w.pressedElem,
		          wasFocused = w.focusedElem;
		struct DirtyOnStateChange
		{
			// By id: the handlers this widget's block runs may have moved it.
			WidgetManager& m; int widgetId;
			int h, p, f;
			~DirtyOnStateChange()
			{
				if (const Instance* w = m.find(widgetId))
					if (w->hoveredElem != h || w->pressedElem != p || w->focusedElem != f)
						m.m_visualDirty = true;
			}
		} dirtyGuard{ *this, widgetId, wasHovered, wasPressed, wasFocused };
		// Typed entry points: the compiled side takes a method, the interpreted
		// one the same named path as before, and both still reach everyone bound
		// to this widget's script.
		auto fireP = [&](void (HorizonCode::Runtime::*fn)(HorizonCode::InstanceId, int), int elem)
		{
			// An element that came in with a WidgetRef belongs to THAT widget's
			// script, under the id it has in its own asset.
			const ScriptTarget t = scriptTargetFor(w, elem);
			(rt().*fn)(t.scriptId, t.elem);
		};

		// ── Hover transitions ────────────────────────────────────────────────
		// One pair for every type (UI.md, answer 104: the two name pairs this
		// fired back to back were merged).
		if (w.hoveredElem != hot)
		{
			if (w.hoveredElem != 0) fireP(&HorizonCode::Runtime::fireOnHoverExit, w.hoveredElem);
			if (hot != 0)           fireP(&HorizonCode::Runtime::fireOnHoverEnter, hot);
			if (hot != 0)           playElementSound(w, hot, &HE::UIElement::hoverSound);
			w.hoveredElem = hot;
		}

		// ── The hovered ROW of every list ────────────────────────────────────
		// Not part of the hover transition above and it cannot be: the pointer
		// stays on the same list element while it travels from row to row, so
		// the element the hover is ON never changes. What changes is the item
		// under it, which only this arithmetic knows.
		for (auto& ep : w.tree.elements)
		{
			auto* lv = HE::uiCast<HE::UIListView>(ep.get());
			if (!lv) continue;
			const int was = lv->hoveredRow;
			// Still "on the list" when the pointer is on something INSIDE one of
			// its rows — a button in a row must not make the row go cold.
			lv->hoveredRow = (isTop && topHit != 0 &&
			                  isSelfOrDescendant(w.tree, lv->id, topHit))
				? listRowAtPointer(w.tree, *lv,
				                   resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight), mouseY)
				: -1;
			if (lv->hoveredRow != was) m_visualDirty = true;
		}
		// …and the hovered row of every tree, which has nothing inside its rows
		// and so only needs the pointer to be on the tree itself.
		for (auto& ep : w.tree.elements)
		{
			auto* tv = HE::uiCast<HE::UITreeView>(ep.get());
			if (!tv) continue;
			const int was = tv->hoveredRow;
			tv->hoveredRow = -1;
			if (isTop && topHit == tv->id)
			{
				float lx = 0.0f, ly = 0.0f;
				if (treeLocalPoint(w.tree, *tv,
				                   resolveCanvas(w.tree, w.windowId, vpWidth, vpHeight),
				                   mouseX, mouseY, lx, ly))
					tv->hoveredRow = tv->rowAt(ly);
			}
			if (tv->hoveredRow != was) m_visualDirty = true;
		}

		// …and the hovered DAY of every calendar, for exactly the same reason:
		// the pointer never leaves the picker while it travels from day to day.
		for (auto& ep : w.tree.elements)
		{
			auto* dp = HE::uiCast<HE::UIDatePicker>(ep.get());
			if (!dp) continue;
			const int was = dp->hoverCell;
			dp->hoverCell = -1;
			if (isTop && topHit == dp->id)
			{
				const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
				const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *dp, &canvas);
				const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
				dp->hoverCell = HE::UIDatePicker::cellAt(pxr, mouseX, mouseY);
			}
			if (dp->hoverCell != was) m_visualDirty = true;
		}

		// ── Press ────────────────────────────────────────────────────────────
		if (pressEdge)
		{
			// The bar first, and instead of everything else. It is drawn over
			// the box's content, so a press that lands on it is a press on it —
			// and letting the element underneath have the same press would
			// select a row while dragging the thumb past it.
			const int thumb = thumbWId == widgetId ? thumbElem : 0;
			if (thumb != 0)
			{
				w.draggingScroll = thumb;
				w.scrollGrabDy   = thumbGrab;
				w.scrollVel.erase(thumb);   // a hand on the bar stops the glide
			}
			w.pressedElem = thumb != 0 ? 0 : hot;
			// A press one of the number field's arrows has already answered.
			// Its own flag rather than an early exit, because the rest of this
			// widget's frame still has to run.
			bool stepperTook = false;
			if (thumb == 0 && hot != 0)
			{
				const HE::UIElement* e = w.tree.find(hot);
				if (e && e->type() == HE::UIWidgetType::Button)
					fireP(&HorizonCode::Runtime::fireOnPressed, hot);
				// Slider: start dragging (value updated below).
				if (e && e->type() == HE::UIWidgetType::Slider)
				{
					w.draggingSlider = hot;
					// Which of a range's two handles: decided in the drag below,
					// which is where the pointer becomes a place on the track.
					static_cast<HE::UISlider*>(w.tree.find(hot))->pickPending = true;
				}
				// Splitter: only the DIVIDER starts a drag. A press anywhere
				// else in the splitter's rect is a press on whatever pane is
				// there, and grabbing the whole container would make the panes
				// unclickable.
				if (const auto* sp = HE::uiCast<HE::UISplitter>(e))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					if (canvas.scaleX > 0.0f && canvas.scaleY > 0.0f &&
					    splitterDividerAt(w.tree, *sp, canvas,
					                      mouseX / canvas.scaleX, mouseY / canvas.scaleY))
						w.draggingSplit = hot;
				}
				// A number field: the two arrows step it, the rest of the field
				// takes the caret as it always did. Same shape as the tab strip
				// below — the geometry is asked of the ELEMENT, so what is
				// clicked and what is drawn cannot come apart.
				if (const auto* ti = HE::uiCast<HE::UITextInput>(e))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *ti, &canvas);
					const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
					auto inside = [&](const HE::UIWidgetRect& q)
					{
						return mouseX >= q.x && mouseX <= q.x + q.w &&
						       mouseY >= q.y && mouseY <= q.y + q.h;
					};
					// The cross that empties it, before the arrows: they never
					// overlap (clearButtonRect sits to their left), and asking
					// in one order rather than none is what keeps that true if
					// the geometry ever moves.
					HE::UIWidgetRect clearR{};
					if (ti->clearButtonRect(pxr, clearR) && inside(clearR))
						if (auto* live = HE::uiCast<HE::UITextInput>(w.tree.find(hot)))
							if (live->applyClear())
							{
								m_visualDirty = true;
								const ScriptTarget t2 = scriptTargetFor(w, hot);
								rt().fireOnTextChanged(t2.scriptId, t2.elem, live->text);
								// Taken, for the arrows' reason: a cross that
								// also put the caret in the text would leave the
								// field focused on a spot that no longer exists.
								w.pressedElem = 0;
								stepperTook = true;
							}
					HE::UIWidgetRect upR{}, downR{};
					if (!stepperTook && ti->stepperRects(pxr, upR, downR))
					{
						const int dir = inside(upR) ? 1 : (inside(downR) ? -1 : 0);
						if (dir != 0)
							if (auto* live = HE::uiCast<HE::UITextInput>(w.tree.find(hot)))
							{
								// A read-only field shows its number and does
								// not let anyone change it — by the arrows any
								// more than by the keyboard.
								if (live->editable && live->applyStep(dir))
								{
									m_visualDirty = true;
									const ScriptTarget t2 = scriptTargetFor(w, hot);
									rt().fireOnTextChanged(t2.scriptId, t2.elem, live->text);
								}
								// Taken either way: an arrow that also put the
								// caret in the text would select the digit under
								// it on every click.
								w.pressedElem = 0;
								stepperTook = true;
							}
					}
				}
				// A calendar: the two arrows page the month, the grid is
				// answered by the RELEASE (activateElement) like every other
				// click. The arrows are here for the same reason the number
				// field's are — pressing one and holding must not also drop a
				// selection on the day behind it.
				if (const auto* dp = HE::uiCast<HE::UIDatePicker>(e))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *dp, &canvas);
					const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
					const int dir = HE::UIDatePicker::arrowAt(pxr, mouseX, mouseY);
					if (dir != 0)
						if (auto* live = HE::uiCast<HE::UIDatePicker>(w.tree.find(hot)))
						{
							live->addMonths(dir);
							m_visualDirty = true;
							// Paging is not picking: the date the owner holds is
							// unchanged, so nothing is fired. The release must
							// not land on the day now under the arrow either.
							w.pressedElem = 0;
						}
				}
				// A colour picker: which of its three parts took hold is
				// decided HERE, once, and held for the whole drag.
				if (const auto* cp = HE::uiCast<HE::UIColorPicker>(e))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *cp, &canvas);
					float us = 1.0f, vs = 1.0f;
					HE::uiElementUnitScale(w.tree, *cp, us, vs, &canvas);
					const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
					const auto parts = HE::UIColorPicker::partsIn(
						pxr, cp->barWidth * canvas.scaleY * vs,
						cp->gap * canvas.scaleY * vs, cp->showAlpha);
					auto in = [&](const HE::UIWidgetRect& q)
					{
						return mouseX >= q.x && mouseX <= q.x + q.w &&
						       mouseY >= q.y && mouseY <= q.y + q.h;
					};
					const int part = in(parts.hue) ? 1
					               : (parts.hasAlpha && in(parts.alpha)) ? 2
					               : (in(parts.sv) ? 0 : -1);
					if (part >= 0) { w.draggingColor = hot; w.colorPart = part; }
				}
				// A Carousel: an arrow or a dot turns the page at the press.
				// Anywhere else in it (its page, or anything on the page) the
				// press may become a swipe, settled when it is let go.
				const HE::UICarousel* car = HE::uiCast<HE::UICarousel>(e);
				w.swipeElem = 0;
				for (const HE::UIElement* a = e; a && !w.swipeElem; a = w.tree.find(a->parentId))
					if (a->type() == HE::UIWidgetType::Carousel) w.swipeElem = a->id;
				w.swipeX = mouseX;
				if (car)
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					float us = 1.0f, vs = 1.0f;
					HE::uiElementUnitScale(w.tree, *car, us, vs, &canvas);
					const HE::UIWidgetRect pxr =
						toPixelRect(HE::uiElementRect(w.tree, *car, &canvas), canvas);
					const int to = car->pageAtPoint(pxr, canvas.scaleY * vs,
						HE::uiChildCountOf(w.tree, hot), mouseX, mouseY);
					if (to >= 0) { w.swipeElem = 0; turnCarousel(w, hot, to); }
				}
				// A Tab Box: the strip switches pages, the rest is the page.
				else if (const auto* tb = HE::uiCast<HE::UITabBox>(e))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *tb, &canvas);
					float us = 1.0f, vs = 1.0f;
					HE::uiElementUnitScale(w.tree, *tb, us, vs, &canvas);
					// The labels come from the TREE, not from the drawing cache:
					// what a click hits must never depend on whether a frame has
					// been drawn yet.
					std::vector<std::string> labels;
					for (const auto& cp : w.tree.elements)
						if (cp && cp->parentId == tb->id)
							labels.push_back(cp->name.empty() ? std::string("Page") : cp->name);
					// In the element's own pixel space, like everything the
					// shared layout answers in.
					const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
					// The three numbers render() lays the strip out with, and
					// they have to be the SAME three. Two things were wrong
					// here: the canvas scale was missing (`pxr` is in canvas
					// pixels, so a tab was hit half a strip away from where it
					// was drawn on any canvas that scales), and the label needs
					// the reader's text size like every other measured string.
					const float tabPx = canvas.scaleY * vs;
					const int hit = HE::UITabBox::tabAtPoint(
						pxr, tb->fontSize * tabPx * m_fontScale,
						tb->tabPadding * tabPx, tb->tabHeight * tabPx,
						labels, tb->fontAtlasKey, mouseX, mouseY);
					if (hit >= 0 && hit != tb->activeTab)
						if (auto* live = HE::uiCast<HE::UITabBox>(w.tree.find(hot)))
						{
							live->activeTab = hit;
							m_visualDirty = true;
							const ScriptTarget t2 = scriptTargetFor(w, hot);
							rt().fireOnValueChanged(t2.scriptId, t2.elem,
							                        static_cast<float>(hit));
						}
				}
				// An Accordion: the headings fold, the rest is the section's own.
				if (const auto* ac = HE::uiCast<HE::UIAccordion>(e))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *ac, &canvas);
					float us = 1.0f, vs = 1.0f;
					HE::uiElementUnitScale(w.tree, *ac, us, vs, &canvas);
					// The body heights come from the TREE, not from the drawing
					// cache: what a click hits must never depend on whether a
					// frame has been drawn yet.
					std::vector<float> bodies;
					for (const auto& cp : w.tree.elements)
						if (cp && cp->parentId == ac->id) bodies.push_back(cp->sizeY);
					// Into the element's OWN units, which is the space the slot
					// rect answers in — one conversion, the same factors, so a
					// heading is grabbable exactly where it was drawn.
					if (canvas.scaleY > 0.0f && vs > 0.0f)
					{
						const float localY =
							(mouseY / canvas.scaleY - r.y) / vs + ac->scrollOffset;
						const int n = static_cast<int>(bodies.size());
						const int hit = HE::UIAccordion::headerAt(
							0.0f, ac->headerHeight, ac->spacing, bodies,
							ac->effectiveMask(n), localY);
						if (hit >= 0)
							if (auto* live = HE::uiCast<HE::UIAccordion>(w.tree.find(hot)))
							{
								const uint32_t was = live->effectiveMask(n);
								const uint32_t next = HE::UIAccordion::toggledMask(
									static_cast<uint32_t>(live->expanded), hit, n,
									live->allowMultiple);
								if (next != static_cast<uint32_t>(live->expanded))
								{
									live->expanded = static_cast<int>(next);
									m_visualDirty = true;
								}
								// Only when something actually folded. The 33rd
								// heading has no bit to turn, and an event named
								// "Toggled" that fires when nothing toggled is
								// the same lie the Tab Box avoids by comparing
								// against its active tab.
								if (next != was)
								{
									const ScriptTarget t2 = scriptTargetFor(w, hot);
									rt().fireOnValueChanged(t2.scriptId, t2.elem,
									                        static_cast<float>(hit));
								}
							}
					}
				}
				// TextInput: focus it, and put the caret where the click was —
				// a field you can only ever append to is not a field.
				if (stepperTook)
				{
					// The arrow answered it. Not the field's focus and not the
					// caret: a click on a stepper is a click on a button that
					// happens to live inside a text box.
				}
				else if (e && e->type() == HE::UIWidgetType::TextInput)
				{
					// Also when it already is this widget's focused element: another
					// widget may have had the keyboard since (see setFocus).
					m_focusWidget = w.id;
					if (w.focusedElem != hot)
					{
						w.focusedElem = hot;
						fireP(&HorizonCode::Runtime::fireOnFocused, hot);
						playElementSound(w, hot, &HE::UIElement::focusSound);
					}
					// A click IS the confirmation: pointing at a field and
					// pressing is nobody's idea of "select it for later". The
					// two-state rule is for the keyboard, where the same
					// gesture has to serve arriving and entering.
					m_focusEditing = true;
					setCaretFromPointer(vpWidth, vpHeight, mouseX, mouseY);
					// From here until the button comes up, pointer movement
					// extends the selection instead of moving the caret.
					w.draggingText = hot;
				}
				// A label somebody may select in: focus it and drop the caret,
				// exactly like the field above minus the one thing a label does
				// not have. m_focusEditing stays where it is — nothing here is
				// being edited, and a label that claimed to be would take the
				// keyboard away from a form it happens to sit in.
				else if (const auto* lb = HE::uiCast<HE::UIText>(e);
				         lb && lb->selectionEnabled())
				{
					m_focusWidget = w.id;   // see the field above
					if (w.focusedElem != hot)
					{
						if (w.focusedElem != 0)
							fireP(&HorizonCode::Runtime::fireOnUnfocused, w.focusedElem);
						w.focusedElem = hot;
						fireP(&HorizonCode::Runtime::fireOnFocused, hot);
						playElementSound(w, hot, &HE::UIElement::focusSound);
					}
					setCaretFromPointer(vpWidth, vpHeight, mouseX, mouseY);
					w.draggingText = hot;
				}
				else
				{
					if (w.focusedElem != 0 && w.focusedElem != hot)
					{
						// Pressed something else in this widget → unfocus its field.
						fireP(&HorizonCode::Runtime::fireOnUnfocused, w.focusedElem);
						w.focusedElem = 0;
						if (m_focusWidget == w.id) m_focusWidget = 0;
					}
					// A press in a tree: on the fold arrow it folds, anywhere else
					// on the row it picks. The tree has nothing inside its rows,
					// so what took the press is the tree itself and no walk up
					// is needed. It takes the focus for the same reason the list
					// does — the arrows then step through its rows.
					if (auto* tv = HE::uiCast<HE::UITreeView>(w.tree.find(hot)))
					{
						setFocus(w.id, tv->id);
						float lx = 0.0f, ly = 0.0f;
						if (treeLocalPoint(w.tree, *tv,
						                   resolveCanvas(w.tree, w.windowId, vpWidth, vpHeight),
						                   mouseX, mouseY, lx, ly))
						{
							const int row = tv->rowAt(ly);
							const std::vector<int> rows = tv->visibleRows();
							const int node = row >= 0 ? rows[static_cast<std::size_t>(row)] : -1;
							if (node >= 0 &&
							    tv->nodes()[static_cast<std::size_t>(node)].hasChildren &&
							    tv->onArrow(lx, tv->nodes()[static_cast<std::size_t>(node)].depth))
								toggleTreeNode(w, *tv, node);
							else
								selectTreeNode(w, *tv, node);
						}
					}
					// A press in a list picks the row under it — and takes the
					// keyboard focus, so the arrows step through the list rather
					// than hunting for the next button somewhere on the page.
					//
					// Found by walking UP from what the pointer actually HIT, not
					// from whatever took the press. The two used to be the same
					// thing because nothing in a row reacted; a row that can be
					// picked up does (draggable is interactive), and asking only
					// "did the press land on the list" then makes a reorderable
					// list one you cannot select in — which is precisely the case
					// B2 and B7 meet in. The hover highlight already walks from
					// the raw hit for the same reason.
					const HE::UIElement* onList = firstAncestorWhere(w.tree, isTop ? topHit : 0,
						[](const HE::UIElement& c) { return HE::uiCast<HE::UIListView>(&c) != nullptr; });
					if (auto* lv = onList ? HE::uiCast<HE::UIListView>(w.tree.find(onList->id)) : nullptr)
					{
						setFocus(w.id, lv->id);
						// The HEADER first, and instead of the rows. A
						// press in the band is never a row: rowAt says
						// -1 up there, and letting that through would
						// clear the selection every time somebody
						// reached for a column title.
						const HE::UIWidgetCanvas canvas =
							resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
						HE::UIWidgetRect pxr{};
						HE::UIListView::HeaderHit hh;
						if (listPixelRect(w.tree, *lv, canvas, pxr))
							hh = lv->headerAtPoint(pxr, mouseX, mouseY);
						if (!hh.inBand)
							selectListRow(w, *lv,
								listRowAtPointer(w.tree, *lv, canvas, mouseY));
						else if (hh.divider && lv->resizableColumns)
						{
							w.draggingColumn = lv->id;
							w.columnSeam     = hh.column;
						}
						// A seam that cannot be dragged is not a dead
						// strip: it is part of the title it sits on,
						// or a table with fixed columns has an
						// eight-pixel hole beside every one of them.
						else if (hh.column >= 0)
						{
							const ScriptTarget th = scriptTargetFor(w, lv->id);
							rt().fireOnHeaderClicked(th.scriptId, th.elem,
							                        hh.column);
						}
					}
				}
			}
			else if (w.focusedElem != 0)
			{
				// Pressed empty space → unfocus.
				fireP(&HorizonCode::Runtime::fireOnUnfocused, w.focusedElem);
				w.focusedElem = 0;
				if (m_focusWidget == w.id) m_focusWidget = 0;
			}

			// ── A press that MIGHT become a drag ──────────────────────────────
			// Armed, not started. The distance decides that later, and until then
			// this is an ordinary press with an ordinary click still ahead of it.
			// The three drags above get first claim: a slider's handle inside a
			// draggable card belongs to the slider, and the card would otherwise
			// steal every value change made on it.
			if (hot != 0 && !w.draggingSlider && !w.draggingText && !w.draggingSplit &&
			    !w.draggingColor && !w.draggingColumn)
				if (const int src = draggableAt(w, hot))
				{
					m_dragWidget = w.id; m_dragElem = src;
					m_dragStartX = mouseX; m_dragStartY = mouseY;
					m_dragArmed = true; m_dragActive = false;
				}
		}

		// ── Slider drag ──────────────────────────────────────────────────────
		if (w.draggingSlider != 0 && primaryDown)
		{
			if (auto* s = HE::uiCast<HE::UISlider>(w.tree.find(w.draggingSlider)))
			{
				const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
				const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *s, &canvas);
				float t;
				if (s->vertical)   // Max is at the top
					t = r.h > 0.0f ? 1.0f - (mouseY / canvas.scaleY - r.y) / r.h : 0.0f;
				else
					t = r.w > 0.0f ? (mouseX / canvas.scaleX - r.x) / r.w : 0.0f;
				t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
				if (s->pickPending)
				{
					s->pickPending = false;
					if (s->range) s->pickHandle(t);
				}
				if (float nv = 0.0f; s->moveActive(s->minValue + t * (s->maxValue - s->minValue), nv))
				{
					const ScriptTarget t2 = scriptTargetFor(w, w.draggingSlider);
					rt().fireOnValueChanged(t2.scriptId, t2.elem, nv);
				}
			}
		}

		// ── Splitter drag ────────────────────────────────────────────────────
		// Same shape as the slider above, and the same reason for it: the
		// pointer is turned into a fraction of the ELEMENT's own rect, in canvas
		// units, so a nested splitter measures against its own half and not
		// against the window.
		if (w.draggingSplit != 0 && primaryDown)
		{
			if (auto* sp = HE::uiCast<HE::UISplitter>(w.tree.find(w.draggingSplit)))
			{
				// The arrows stay for as long as the grab does. A drag runs
				// ahead of the divider it is moving — the pointer is off the
				// band on any fast pull — and a cursor that flickers back to
				// the arrow mid-drag says the grab was lost when it was not.
				m_hoverCursor = splitterCursor(*sp);
				const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
				const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *sp, &canvas);
				float us = 1.0f, vs = 1.0f;
				HE::uiElementUnitScale(w.tree, *sp, us, vs, &canvas);
				const float len = sp->vertical ? r.h : r.w;
				const float divScale = sp->vertical ? vs : us;
				const float div = std::min(sp->dividerSize * divScale, len);
				const float usable = std::max(1.0f, len - div);
				const float p = (sp->vertical ? mouseY / canvas.scaleY - r.y
				                              : mouseX / canvas.scaleX - r.x) - div * 0.5f;
				float nv = p / usable;
				nv = nv < 0.0f ? 0.0f : (nv > 1.0f ? 1.0f : nv);
				// Stored raw and clamped by the layout, so the minimums are
				// enforced in ONE place — pushing against a minimum and letting
				// go must not leave the ratio somewhere the layout would move it.
				if (nv != sp->ratio)
				{
					sp->ratio = nv;
					m_visualDirty = true;
					const ScriptTarget t2 = scriptTargetFor(w, w.draggingSplit);
					rt().fireOnValueChanged(t2.scriptId, t2.elem, sp->clampedRatio(len, divScale));
				}
			}
		}

		// ── Column divider drag ──────────────────────────────────────────────
		// Same shape as the splitter's: no hit test, because the seam was chosen
		// at the press and letting go is what ends a grab. The arrows stay for
		// as long as the grab does — a fast pull leaves the divider behind, and
		// a cursor that flicks back mid-drag says the grab was lost.
		if (w.draggingColumn != 0 && primaryDown)
		{
			if (auto* lv = HE::uiCast<HE::UIListView>(w.tree.find(w.draggingColumn)))
			{
				m_hoverCursor = HE::UICursor::ResizeWE;
				const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
				HE::UIWidgetRect pxr{};
				if (listPixelRect(w.tree, *lv, canvas, pxr) &&
				    lv->dragColumnDivider(pxr, w.columnSeam, mouseX))
					m_visualDirty = true;
			}
		}

		// ── Colour picker drag ───────────────────────────────────────────────
		// Same shape as the slider and the divider: no hit test, because the
		// part was chosen at the press and letting go is what ends a grab. The
		// pointer is turned into a fraction of the PART's own rect, so a picker
		// inside a scaled canvas measures against itself.
		if (w.draggingColor != 0 && primaryDown)
		{
			if (auto* cp = HE::uiCast<HE::UIColorPicker>(w.tree.find(w.draggingColor)))
			{
				const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
				const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *cp, &canvas);
				float us = 1.0f, vs = 1.0f;
				HE::uiElementUnitScale(w.tree, *cp, us, vs, &canvas);
				const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
				const auto parts = HE::UIColorPicker::partsIn(
					pxr, cp->barWidth * canvas.scaleY * vs,
					cp->gap * canvas.scaleY * vs, cp->showAlpha);
				auto frac = [](float v, float lo, float len)
				{ return len > 0.0f ? std::clamp((v - lo) / len, 0.0f, 1.0f) : 0.0f; };
				const glm::vec4 before = cp->color;
				if (w.colorPart == 1)
					cp->setHsv(frac(mouseY, parts.hue.y, parts.hue.h) * 360.0f,
					           cp->saturationOf(), cp->valueOf());
				else if (w.colorPart == 2 && parts.hasAlpha)
					cp->color.a = 1.0f - frac(mouseY, parts.alpha.y, parts.alpha.h);
				else
					cp->setHsv(cp->hueOf(), frac(mouseX, parts.sv.x, parts.sv.w),
					           1.0f - frac(mouseY, parts.sv.y, parts.sv.h));
				if (cp->color != before)
				{
					m_visualDirty = true;
					const ScriptTarget t2 = scriptTargetFor(w, w.draggingColor);
					rt().fireOnColorChanged(t2.scriptId, t2.elem, cp->color);
				}
			}
			else w.draggingColor = 0;   // the element went away under the hand
		}

		// ── Scrollbar drag ───────────────────────────────────────────────────
		// No hit test, like the two above: dragging the pointer off the side of
		// the bar must keep scrolling, because letting go is what ends a grab.
		if (w.draggingScroll != 0 && primaryDown)
		{
			if (HE::UIElement* e = w.tree.find(w.draggingScroll))
			{
				if (float* off = e->scrollOffsetPtr())
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
					const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *e, &canvas);
					const HE::UIWidgetRect px = toPixelRect(r, canvas);
					// The pointer minus where on the thumb it took hold IS the
					// thumb's top, and the offset that puts it there is the
					// drawing sum read backwards.
					const float nv = HE::uiScrollOffsetForThumbTop(
						*e, px, mouseY - w.scrollGrabDy);
					if (nv != *off) { *off = nv; m_visualDirty = true; }
				}
			}
			else w.draggingScroll = 0;   // the element went away under the hand
		}

		// ── Text selection drag ──────────────────────────────────────────────
		// Held down after a press inside a field: the anchor stays put and the
		// caret follows the pointer, which is what selecting with the mouse is.
		// No hit test — dragging past the edge of the field must keep extending,
		// exactly like it does everywhere else.
		if (w.draggingText != 0 && primaryDown && m_focusWidget == w.id &&
		    w.focusedElem == w.draggingText)
			dragCaretFromPointer(vpWidth, vpHeight, mouseX, mouseY);

		// ── Release ──────────────────────────────────────────────────────────
		if (releaseEdge)
		{
			// A press that turned into a drag is not a click. Without this every
			// draggable button fires the moment it is put down again, which is
			// the one thing a drag must not do.
			// A press inside a carousel let go well to the side of where it
			// began is a swipe: the page turns and nothing is clicked. Not while
			// the same press is dragging something of its own (a slider on the
			// page, a selection, a divider) — that hand is busy.
			bool swiped = false;
			if (const int sw = std::exchange(w.swipeElem, 0);
			    sw != 0 && w.pressedElem != 0 && !m_dragAteClick && w.draggingSlider == 0 &&
			    w.draggingText == 0 && w.draggingSplit == 0 && w.draggingColor == 0)
				if (const auto* car = HE::uiCast<HE::UICarousel>(w.tree.find(sw)))
				{
					const HE::UIWidgetCanvas canvas =
						resolveCanvas(w.tree, w.windowId, vpWidth, vpHeight);
					const HE::UIWidgetRect pxr =
						toPixelRect(HE::uiElementRect(w.tree, *car, &canvas), canvas);
					const float dx = mouseX - w.swipeX;
					if (std::abs(dx) >= std::max(24.0f, pxr.w * 0.15f))
					{
						swiped = true;
						// Dragging the page to the left brings the next one in.
						turnCarousel(w, sw, car->stepped(
							HE::uiChildCountOf(w.tree, sw), dx < 0.0f ? +1 : -1));
					}
				}
			if (Instance* still = swiped ? nullptr : find(widgetId);
			    still && still->pressedElem != 0 && still->pressedElem == hot && !m_dragAteClick)
				activateElement(*still, hot);
			// Found again: OnClicked is graph code, and opening a dialog from it
			// is the commonest thing it does — that moves m_instances, so `w`
			// may no longer be this widget. If a handler destroyed it, there is
			// nothing left to release.
			Instance* released = find(widgetId);
			if (!released) continue;
			released->pressedElem    = 0;
			released->draggingSlider = 0;
			released->draggingText   = 0;
			released->draggingSplit  = 0;
			released->draggingColor  = 0;
			released->draggingColumn = 0;
			released->columnSeam     = -1;
			// Let go of the bar and it STAYS: a thumb has been put exactly
			// where it was wanted, and throwing it on afterwards would undo the
			// aim the drag just took.
			released->draggingScroll = 0;
		}
	}

	// ── Letting go ends the carry, once, after every widget has had the frame ─
	// Out here and not in the loop above: a drop concerns two elements that may
	// live in two different widgets, and a per-widget block would finish it
	// twice or from the wrong side. The suppressed click is consumed here too,
	// because the release that used it has just run.
	if (releaseEdge)
	{
		if (m_dragActive)
		{
			Instance* tw = nullptr;
			const int te = dragTargetUnder(vpWidth, vpHeight, mouseX, mouseY, &tw);
			finishDrag(te != 0, tw, te);
		}
		m_dragArmed = false;
		m_dragAteClick = false;
	}

	m_wasDown = primaryDown;
	// Remembered, not just returned: both apps discard the return value, and a
	// script asking "is the pointer on the UI?" runs long after this call.
	// A modal's dim covers the whole screen and is drawn by THIS class, not by
	// any element — so nothing but this line can say that a click on it belongs
	// to the UI. Without it, clicking beside a pause dialog fires into the game.
	// …a modal IN THIS WINDOW, though. The scrim is drawn per window (see
	// extract), so a dialog in a tool window does not cover the main window's
	// game, and saying it did would make the main window's clicks vanish into a
	// dim that is not there.
	m_pointerOverUI = topW != nullptr || hasModalIn(windowId);
	return m_pointerOverUI;
}

// ── What a drop would land on ────────────────────────────────────────────────
// The hit walks UP to the first element that accepts one. That is the same
// bubbling a click does and it is the same reason: a control people see as one
// thing is several, and a file dragged onto a card's caption is dragged onto the
// card. An element that never said "Accepts Drop" is simply not in the answer,
// which is what makes the flag mean something.
int WidgetManager::dropTargetAt(Instance& w, int hitElem) const
{
	const HE::UIElement* e = firstAncestorWhere(w.tree, hitElem,
		[](const HE::UIElement& c) { return c.acceptsDrop; });
	return e ? e->id : 0;
}

// The same walk for the other half of the gesture. Written out rather than
// folded into one function with a flag: "who takes this" and "who moves" are two
// questions, and an element is often the answer to one and not the other.
int WidgetManager::draggableAt(Instance& w, int hitElem) const
{
	const HE::UIElement* e = firstAncestorWhere(w.tree, hitElem,
		[](const HE::UIElement& c) { return c.draggable; });
	return e ? e->id : 0;
}

void WidgetManager::setDropMark(int widgetId, int elemId)
{
	// Only a CHANGE is a redraw. A drag reports its position continuously, and
	// an application that repaints on every one of them is the idle-CPU problem
	// (A2) wearing a different hat.
	if (widgetId == m_dropWidget && elemId == m_dropElem) return;
	m_dropWidget = widgetId; m_dropElem = elemId;
	m_visualDirty = true;
}

bool WidgetManager::dropHover(float vpWidth, float vpHeight, float x, float y,
                              bool active)
{
	m_lastViewportW = vpWidth; m_lastViewportH = vpHeight;
	int newW = 0, newE = 0;
	if (active)
	{
		// Rows a list can show may have moved since the last frame, exactly as
		// in processPointer — a drag hovering over a list that has just been
		// scrolled must highlight the row that is there NOW.
		syncLists();
		const PointerHit ph = topmostHit(vpWidth, vpHeight, x, y);
		if (ph.widget)
		{
			const int t = dropTargetAt(*ph.widget, ph.elem);
			if (t != 0) { newW = ph.widget->id; newE = t; }
		}
	}
	setDropMark(newW, newE);
	return m_dropElem != 0;
}

bool WidgetManager::processDrop(float vpWidth, float vpHeight, float x, float y,
                                const std::vector<std::string>& paths)
{
	m_lastViewportW = vpWidth; m_lastViewportH = vpHeight;
	// The highlight is over either way — the gesture ended, whatever it hit.
	setDropMark(0, 0);
	if (paths.empty()) return false;

	// Resolved HERE and not from the remembered hover: the two agree in the
	// normal case, and where they do not it is because the drag moved after the
	// last position we were told about. Where the file was let go is the truth.
	syncLists();
	Instance* w = nullptr;
	int elem = 0;
	{
		const PointerHit ph = topmostHit(vpWidth, vpHeight, x, y);
		if (ph.widget)
		{
			const int t = dropTargetAt(*ph.widget, ph.elem);
			if (t != 0) { w = ph.widget; elem = t; }
		}
	}

	if (w && elem != 0)
	{
		const ScriptTarget t = scriptTargetFor(*w, elem);
		for (const std::string& p : paths)
			rt().fireOnFileDropped(t.scriptId, t.elem, p);
		return true;
	}

	// Nothing accepted it, so the WINDOW did. An application that opens what it
	// is handed wants one place to say so, and the GameInstance is the one thing
	// that is always there — elem 0, because no element took it.
	if (const HorizonCode::InstanceId gi = rt().gameInstance())
		for (const std::string& p : paths)
			rt().fireOnFileDropped(gi, 0, p);
	return false;
}

// ── Where a carried payload would land ───────────────────────────────────────
// The drop target under the pointer, minus one case: the source itself and
// anything inside it. Dropping a row onto itself is not a move, and a highlight
// that says otherwise promises something the release cannot keep. It is also the
// common case, because the thing being carried is under the pointer by
// definition.
int WidgetManager::dragTargetUnder(float vpWidth, float vpHeight, float x, float y,
                                   Instance** outW)
{
	if (outW) *outW = nullptr;
	if (!m_dragActive) return 0;
	const PointerHit ph = topmostHit(vpWidth, vpHeight, x, y);
	if (!ph.widget) return 0;
	const int t = dropTargetAt(*ph.widget, ph.elem);
	if (t == 0) return 0;
	if (ph.widget->id == m_dragWidget && isSelfOrDescendant(ph.widget->tree, m_dragElem, t))
		return 0;
	if (outW) *outW = ph.widget;
	return t;
}

// ── What the carry says about itself ─────────────────────────────────────────
// Its payload, or its name when nobody set one. The fallback is not a nicety —
// it is what lets a drag between two named panels work without a line of
// script. Empty when there is no carry.
std::string WidgetManager::dragPayloadText() const
{
	if (!m_dragActive) return {};
	if (const Instance* src = find(m_dragWidget))
		if (const HE::UIElement* e = src->tree.find(m_dragElem))
			return e->dragPayload.empty() ? e->name : e->dragPayload;
	return {};
}

// ── The target's side of the movement ────────────────────────────────────────
// Enter and Leave, once per crossing. Kept apart from setDropMark on purpose:
// that one is the drawn ring and the OS file drag uses it too, and a Finder
// drag hovering a zone must not tell its graph that an in-app payload arrived.
void WidgetManager::setDragOver(Instance* w, int elem)
{
	const int wid = (w && elem != 0) ? w->id : 0;
	if (wid == 0) elem = 0;
	if (wid == m_dragOverWidget && elem == m_dragOverElem) return;
	// Leave the old one first, then enter the new: a slot that opens a gap on
	// Enter and closes it on Leave must never see two gaps open at once.
	if (m_dragOverElem != 0)
	{
		ScriptTarget t; bool have = false;
		if (const Instance* old = find(m_dragOverWidget))
		{ t = scriptTargetFor(*old, m_dragOverElem); have = true; }
		m_dragOverWidget = m_dragOverElem = 0;
		if (have) rt().fireOnDragLeave(t.scriptId, t.elem);
	}
	// The Leave handler may have ended the carry (cancelled it, destroyed the
	// source); then nothing is over anything, and the pair stays cleared
	// rather than pointing at a zone nobody will ever leave.
	if (wid == 0 || !m_dragActive) return;
	m_dragOverWidget = wid; m_dragOverElem = elem;
	if (const Instance* nw = find(wid))
	{
		const ScriptTarget t = scriptTargetFor(*nw, elem);
		rt().fireOnDragEnter(t.scriptId, t.elem, dragPayloadText());
	}
}

// ── The end of a carry ───────────────────────────────────────────────────────
// One place for both endings. Letting go over a target and giving up are the
// same event with a different answer, and writing them apart is how the two
// drift until only one of them tells the source it is over.
void WidgetManager::finishDrag(bool accepted, Instance* targetW, int targetElem)
{
	// Everything the three events need is resolved HERE, before the first of
	// them runs: a handler may destroy a widget, and m_instances is a vector,
	// so after the first event neither `src` nor `targetW` is a pointer anyone
	// may follow. A ScriptTarget is two ints and survives anything.
	const bool drops = accepted && targetW && targetElem != 0;
	ScriptTarget srcT, dropT, leaveT;
	bool haveSrc = false, haveLeave = false;
	if (const Instance* src = find(m_dragWidget))
	{ srcT = scriptTargetFor(*src, m_dragElem); haveSrc = true; }
	if (drops) dropT = scriptTargetFor(*targetW, targetElem);
	// What the source SAYS it is — read while the carry still exists.
	const std::string payload = dragPayloadText();
	// The zone the carry was last over, if the release is NOT a drop on it:
	// it lit up on Enter, and a cancel (Escape, letting go over nothing) is
	// its only chance to hear that the thing is gone. A drop on it is told by
	// OnDrop instead, once — a slot does not need "it left" and "it landed"
	// for the same release.
	if (m_dragOverElem != 0 &&
	    !(drops && targetW->id == m_dragOverWidget && targetElem == m_dragOverElem))
		if (const Instance* old = find(m_dragOverWidget))
		{ leaveT = scriptTargetFor(*old, m_dragOverElem); haveLeave = true; }

	// Cleared BEFORE the events: a handler may destroy the widget it was told
	// about, and leaving a live drag pointing at freed memory is the kind of
	// crash that only happens to whoever ships it.
	m_dragActive = false; m_dragArmed = false;
	m_dragWidget = 0; m_dragElem = 0;
	m_dragReported = false;
	m_dragOverWidget = m_dragOverElem = 0;
	setDropMark(0, 0);
	m_visualDirty = true;

	if (haveLeave) rt().fireOnDragLeave(leaveT.scriptId, leaveT.elem);
	if (drops)     rt().fireOnDrop(dropT.scriptId, dropT.elem, payload);
	// …and the source hears how it went either way, which is how it knows
	// whether to put itself back.
	if (haveSrc)   rt().fireOnDragEnded(srcT.scriptId, srcT.elem, accepted);
}

void WidgetManager::cancelDrag()
{
	if (!m_dragActive) { m_dragArmed = false; return; }
	finishDrag(/*accepted=*/false, nullptr, 0);
}

// The focused text field, or nullptr. Every editing entry point starts here,
// and each one re-clamps: a script can have rewritten the text since the last
// keystroke, leaving the caret pointing past the end of it.
HE::UITextInput* WidgetManager::focusedTextField(Instance*& outWidget)
{
	outWidget = nullptr;
	// Focused is not editing. Every entry point below this one is a keystroke,
	// and a field that has merely been tabbed onto does not take keystrokes —
	// that is the whole of the two-state rule, kept in ONE place so no entry
	// point can be added that forgets it.
	if (!m_focusEditing) return nullptr;
	if (m_focusWidget == 0) return nullptr;
	Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return nullptr;
	auto* ti = HE::uiCast<HE::UITextInput>(w->tree.find(w->focusedElem));
	if (!ti) return nullptr;
	// Switched off or hidden while it had the focus — by a clip's Enabled or
	// Visible track, a script, or with its whole widget. It takes no keystrokes
	// until it is back, the same as a click could not have focused it in that
	// state. The focus itself stays, so a field unlocked again mid-typing
	// carries on where it was.
	if (!w->visible || !HE::uiElementEffectiveEnabled(w->tree, *ti) ||
	    !HE::uiElementEffectiveVisible(w->tree, *ti)) return nullptr;
	ti->clampCaret();
	outWidget = w;
	return ti;
}

void WidgetManager::inputText(const std::string& utf8)
{
	// Typing, deleting, moving the caret and selecting all change the picture —
	// the glyphs, the caret bar, the selection quad. Raised up front rather than
	// on each success path: these are keystrokes, and a frame drawn for one that
	// turned out to be a no-op costs nothing anybody can measure.
	m_visualDirty = true;
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	if (!ti || utf8.empty()) return;
	// A read-only field shows its text and lets it be selected and copied, but
	// takes nothing in.
	if (!ti->editable) return;

	// Committed text ends the composition that produced it: the input method has
	// handed over the finished characters, and leaving the preedit run up would
	// draw them twice.
	ti->composition.clear();
	ti->compositionCursor = -1;

	// What undo has to put back. Taken before anything is touched, because the
	// rest of this function has three exits that have already dropped the
	// selection by the time they decide the keystroke does not fit.
	const HE::UITextInput::EditState before{ ti->text, ti->caret, ti->selAnchor };
	// The single exit that records the step and tells the scripts. Every early
	// return below goes through it: dropping the selection HAS changed the text
	// even when the filter then throws the character away, and that used to
	// leave the field changed with nobody told.
	// The announcement runs graph code, and a handler may destroy the field, so
	// it is the last thing this does and nothing touches `ti` after it:
	// `keepRunOpen` is settled before it fires, and the text is handed over as a
	// copy because the field's own string dies with the field.
	auto commit = [&](bool coalesce, bool keepRunOpen = false)
	{
		ti->recordEdit(before, HE::UITextInput::EditKind::Insert, coalesce);
		if (keepRunOpen) ti->openRun = HE::UITextInput::EditKind::Insert;
		const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);
		const std::string text = ti->text;
		rt().fireOnTextChanged(t.scriptId, t.elem, text);
	};

	// Typing over a selection replaces it — the thing every text field does and
	// this one could not, because it only ever appended.
	const bool replaced = ti->deleteSelection();

	std::string add = utf8;

	// The input filter, applied character by character BEFORE the length limit.
	// Per character rather than per call, so a paste keeps what fits instead of
	// being refused whole — and judged against the text as it grows, because
	// whether a '-' or a '.' is allowed depends on what is already there.
	if (ti->inputFilter != HE::UITextInput::FilterAny)
	{
		std::string kept;
		kept.reserve(add.size());
		for (size_t i = 0; i < add.size(); )
		{
			const size_t next = HE::uiUtf8Next(add, i);
			const std::string ch = add.substr(i, next - i);
			// Where this character would land: the caret, plus what we have
			// already accepted from this same paste.
			if (ti->acceptsCharacter(ch, ti->caret + kept.size()))
			{
				// Appended to the field's own text as we go, so the NEXT character
				// is judged against a field that already contains this one — that
				// is what stops "1-2" and "1.2.3" from slipping through a paste.
				ti->text.insert(ti->caret + kept.size(), ch);
				kept += ch;
			}
			i = next;
		}
		// Put the text back the way it was; the insert below is the real one.
		ti->text.erase(ti->caret, kept.size());
		add.swap(kept);
		if (add.empty()) { if (replaced) commit(false); return; }
	}

	if (ti->maxLength > 0)
	{
		// Counted in CHARACTERS: a limit of 8 that lets through two accented
		// letters fewer is a limit nobody can explain.
		int room = ti->maxLength - ti->charCount();
		if (room <= 0) { if (replaced) commit(false); return; }
		size_t cut = 0;
		while (cut < add.size() && room > 0) { cut = HE::uiUtf8Next(add, cut); --room; }
		add.resize(cut);
		if (add.empty()) { if (replaced) commit(false); return; }
	}
	ti->text.insert(ti->caret, add);
	ti->caret += add.size();
	ti->selAnchor = ti->caret;
	// One typed character continues the run that is open. A paste and a
	// replaced selection each begin their own, because undo should take back a
	// paste in one step rather than letter by letter.
	const bool single = HE::uiUtf8Next(add, 0) == add.size();
	// …but a keystroke that replaced a selection leaves its run OPEN, so the
	// letters after it join in. "Select the word, type a new one" is the most
	// ordinary edit there is and has to come back in one Ctrl+Z; only a paste
	// closes itself off.
	commit(!replaced && single, /*keepRunOpen=*/replaced && single);
}

void WidgetManager::inputComposition(const std::string& utf8, int cursorByte)
{
	m_visualDirty = true;   // the preedit run is drawn, so it changes the picture
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	if (!ti) return;
	// A read-only field takes no composition either — otherwise it would show
	// preedit text that can never land in it.
	if (!ti->editable) { ti->composition.clear(); return; }
	ti->composition       = utf8;
	ti->compositionCursor = cursorByte;
}

bool WidgetManager::hasComposition() const
{
	const Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return false;
	const auto* ti = HE::uiCast<HE::UITextInput>(w->tree.find(w->focusedElem));
	return ti && !ti->composition.empty();
}

bool WidgetManager::focusedFieldRect(float vpWidth, float vpHeight, HE::UIWidgetRect& out) const
{
	const Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return false;
	const HE::UIElement* e = w->tree.find(w->focusedElem);
	if (!e) return false;
	const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);
	const HE::UIWidgetRect r = HE::uiElementRect(w->tree, *e, &canvas);
	out = toPixelRect(r, canvas);
	return true;
}

void WidgetManager::inputBackspace()
{
	m_visualDirty = true;   // see inputText
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	if (!ti || !ti->editable) return;
	const HE::UITextInput::EditState before{ ti->text, ti->caret, ti->selAnchor };
	const bool replaced = ti->deleteSelection();
	if (!replaced)
	{
		if (ti->caret == 0) return;               // nothing before it
		const size_t from = HE::uiUtf8Prev(ti->text, ti->caret);
		ti->text.erase(from, ti->caret - from);
		ti->caret = ti->selAnchor = from;
	}
	// A run of Backspaces is one step; wiping out a selection is its own.
	ti->recordEdit(before, HE::UITextInput::EditKind::DeleteBack, !replaced);
	const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);
	rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
}

namespace
{
// ── Word boundaries ──────────────────────────────────────────────────────────
// "Word" here is the editor convention every text field uses: runs of
// letters/digits/underscore are words, everything else is a separator, and a
// jump first skips the separators it is standing in. Byte-based on purpose —
// the callers only ever hand in offsets that are already on UTF-8 boundaries,
// and a multi-byte character is never one of the ASCII separators below, so it
// falls on the "word" side and the offsets stay valid.
bool isWordByte(unsigned char ch)
{
	return std::isalnum(ch) != 0 || ch == '_' || ch >= 0x80;
}

size_t wordStartBefore(const std::string& s, size_t pos)
{
	while (pos > 0 && !isWordByte(static_cast<unsigned char>(s[pos - 1]))) --pos;
	while (pos > 0 &&  isWordByte(static_cast<unsigned char>(s[pos - 1]))) --pos;
	return pos;
}

size_t wordEndAfter(const std::string& s, size_t pos)
{
	while (pos < s.size() && !isWordByte(static_cast<unsigned char>(s[pos]))) ++pos;
	while (pos < s.size() &&  isWordByte(static_cast<unsigned char>(s[pos]))) ++pos;
	return pos;
}

// The word AROUND a position, for a double-click. Standing on a separator
// selects that run of separators instead of silently jumping to a neighbour.
void wordAround(const std::string& s, size_t pos, size_t& from, size_t& to)
{
	if (s.empty()) { from = to = 0; return; }
	if (pos >= s.size()) pos = s.size() - 1;
	const bool word = isWordByte(static_cast<unsigned char>(s[pos]));
	from = pos;
	while (from > 0 && isWordByte(static_cast<unsigned char>(s[from - 1])) == word) --from;
	to = pos;
	while (to < s.size() && isWordByte(static_cast<unsigned char>(s[to])) == word) ++to;
}
} // namespace

bool WidgetManager::editFocusedText(TextEdit op, bool extendSelection)
{
	m_visualDirty = true;   // see inputText
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	if (!ti) return editFocusedLabel(op, extendSelection);
	const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);

	// Selection off: the caret still moves, it just never drags an anchor
	// behind it, so Select All and shift-arrows have nothing to do.
	const bool extend = extendSelection && ti->selectable;

	switch (op)
	{
	case TextEdit::Delete:
	{
		if (!ti->editable) return false;
		const HE::UITextInput::EditState before{ ti->text, ti->caret, ti->selAnchor };
		const bool replaced = ti->deleteSelection();
		if (!replaced)
		{
			if (ti->caret >= ti->text.size()) return false;   // nothing after it
			const size_t to = HE::uiUtf8Next(ti->text, ti->caret);
			ti->text.erase(ti->caret, to - ti->caret);
		}
		ti->recordEdit(before, HE::UITextInput::EditKind::DeleteForward, !replaced);
		rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
		return true;
	}
	case TextEdit::SelectAll:
		if (ti->text.empty() || !ti->selectable) return false;
		ti->selAnchor = 0;
		ti->caret     = ti->text.size();
		// Selecting is not editing, but it does end the run: type, Select All,
		// type again has to be two steps or the first typing comes back with the
		// second.
		ti->sealUndoRun();
		return true;
	case TextEdit::DeleteWordLeft:
	{
		if (!ti->editable) return false;
		const HE::UITextInput::EditState before{ ti->text, ti->caret, ti->selAnchor };
		// A selection wins: Ctrl+Backspace over a selection deletes exactly the
		// selection, like every other destructive key here.
		const bool replaced = ti->deleteSelection();
		if (!replaced)
		{
			if (ti->caret == 0) return false;
			const size_t from = wordStartBefore(ti->text, ti->caret);
			if (from == ti->caret) return false;
			ti->text.erase(from, ti->caret - from);
			ti->caret = ti->selAnchor = from;
		}
		ti->recordEdit(before, HE::UITextInput::EditKind::DeleteWord, !replaced);
		rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
		return true;
	}
	case TextEdit::Left:
	case TextEdit::Right:
	case TextEdit::Home:
	case TextEdit::End:
	case TextEdit::WordLeft:
	case TextEdit::WordRight:
	case TextEdit::Up:
	case TextEdit::Down:
	{
		const size_t before = ti->caret;
		// Moving the caret ends the group of edits that was being collected —
		// that is what makes "type, arrow away, type again" two undo steps.
		// Set for every one of the eight moves, including the ones that turn out
		// not to move at all, since the intent is the same either way.
		ti->sealUndoRun();
		// Without shift, a plain arrow COLLAPSES a selection to its near end
		// rather than moving off the caret — what every text field does.
		if (!extend && ti->hasSelection() &&
		    (op == TextEdit::Left || op == TextEdit::Right))
		{
			ti->caret = op == TextEdit::Left ? ti->selMin() : ti->selMax();
			ti->selAnchor = ti->caret;
			ti->preferredCaretX = -1.0f;
			return true;
		}
		// Where the lines are. Cheap and only asked for by the four operations
		// below that mean something per line; a single-line field gets one range
		// covering everything, so Home and End keep their old answers exactly.
		//
		// The rows the field SHOWS, not the ones somebody typed: in a wrapping
		// field Down means the row below, and that is regularly the same
		// paragraph. Without wrapping the two are the same list.
		const std::vector<HE::UITextVisualLine> lines = ti->visualLines();
		const size_t li = HE::uiVisualLineOfOffset(lines, ti->caret);

		switch (op)
		{
		case TextEdit::Left:      ti->caret = HE::uiUtf8Prev(ti->text, ti->caret); break;
		case TextEdit::Right:     ti->caret = HE::uiUtf8Next(ti->text, ti->caret); break;
		// Per LINE, not per field. In a single-line field that is the same
		// thing, which is why there is no `multiline` test here.
		case TextEdit::Home:      ti->caret = lines[li].begin; break;
		case TextEdit::End:       ti->caret = lines[li].end;   break;
		case TextEdit::WordLeft:  ti->caret = wordStartBefore(ti->text, ti->caret); break;
		case TextEdit::WordRight: ti->caret = wordEndAfter(ti->text, ti->caret); break;
		case TextEdit::Up:
		case TextEdit::Down:
		{
			if (!ti->multiline) return false;
			const size_t target = op == TextEdit::Up
				? (li == 0 ? li : li - 1)
				: (li + 1 >= lines.size() ? li : li + 1);
			if (target == li)
			{
				// Already at the top or the bottom. Go to that line's very
				// start or end instead of doing nothing — the same thing every
				// editor does, and it is how you reach the ends with two keys.
				ti->caret = op == TextEdit::Up ? lines[li].begin : lines[li].end;
				break;
			}
			// The COLUMN, in characters, remembered across the move: stepping
			// down through a short line and on again has to come back to where
			// it started. Counted in characters rather than pixels because that
			// is what survives a proportional font honestly — the caret lands on
			// the same character position, which is what a person is aiming at.
			const size_t col = ti->preferredCaretX >= 0.0f
				? static_cast<size_t>(ti->preferredCaretX)
				: [&] {
					size_t n = 0;
					for (size_t i = lines[li].begin; i < ti->caret; i = HE::uiUtf8Next(ti->text, i))
						++n;
					return n;
				}();
			ti->preferredCaretX = static_cast<float>(col);
			size_t at = lines[target].begin;
			for (size_t n = 0; n < col && at < lines[target].end; ++n)
				at = HE::uiUtf8Next(ti->text, at);
			ti->caret = std::min(at, lines[target].end);
			break;
		}
		default: break;
		}
		// Every move except up and down forgets the column those two aim for.
		if (op != TextEdit::Up && op != TextEdit::Down) ti->preferredCaretX = -1.0f;
		if (!extend) ti->selAnchor = ti->caret;
		return ti->caret != before || (!extend && ti->selAnchor != before);
	}
	}
	return false;
}

// The same keys on a label, and only the ones that mean something there. A
// label cannot be typed into, so Delete and DeleteWordLeft answer false rather
// than quietly doing nothing that looks like something; everything else moves a
// caret and drags an anchor behind it exactly as it does in a field. No undo
// run to seal and no OnTextChanged to fire: nothing here changes a character.
bool WidgetManager::editFocusedLabel(TextEdit op, bool extendSelection)
{
	Instance* w = nullptr;
	HE::UIText* lb = focusedSelectableLabel(w);
	if (!lb) return false;
	const std::string& s = lb->text;
	const size_t wasCaret = lb->caret, wasAnchor = lb->selAnchor;
	const std::vector<HE::UITextVisualLine> rows = lb->rowRanges();
	const size_t li = HE::uiVisualLineOfOffset(rows, lb->caret);

	switch (op)
	{
	case TextEdit::SelectAll:
		if (s.empty()) return false;
		lb->selectAllText();
		break;
	case TextEdit::Left:
		// A plain Left over a selection collapses it to its left edge rather
		// than stepping from the caret — the convention every text control on
		// every platform shares, and the field's own rule.
		if (!extendSelection && lb->hasSelection()) lb->caret = lb->selMin();
		else                                        lb->caret = HE::uiUtf8Prev(s, lb->caret);
		break;
	case TextEdit::Right:
		if (!extendSelection && lb->hasSelection()) lb->caret = lb->selMax();
		else if (lb->caret < s.size())              lb->caret = HE::uiUtf8Next(s, lb->caret);
		break;
	case TextEdit::WordLeft:  lb->caret = wordStartBefore(s, lb->caret); break;
	case TextEdit::WordRight: lb->caret = wordEndAfter(s, lb->caret);    break;
	// Per ROW, which for a label without word wrap is the authored line — the
	// same answer the field gives, arrived at the same way.
	case TextEdit::Home: lb->caret = rows.empty() ? 0        : rows[li].begin; break;
	case TextEdit::End:  lb->caret = rows.empty() ? s.size() : rows[li].end;   break;
	case TextEdit::Up:
	case TextEdit::Down:
	{
		if (rows.size() < 2) return false;
		const bool up = (op == TextEdit::Up);
		if ((up && li == 0) || (!up && li + 1 >= rows.size())) return false;
		// The column stays the one the FIRST arrow left from, or a walk down a
		// paragraph creeps left every time it passes a short line.
		if (lb->preferredCaretX < 0.0f)
			lb->preferredCaretX = lb->caretXInRow(rows[li], lb->caret);
		// Never drawn, nothing measured: no column to aim at, so the arrows say
		// so instead of jumping to the start of the row above.
		if (lb->rowSizePx <= 0.0f) return false;
		lb->caret = lb->byteAtRowX(rows[up ? li - 1 : li + 1], lb->preferredCaretX);
		break;
	}
	// Delete and DeleteWordLeft: a label is not editable, and that is the whole
	// of the answer.
	default: return false;
	}

	if (op != TextEdit::Up && op != TextEdit::Down) lb->preferredCaretX = -1.0f;
	// Selection off (a plain arrow) means the anchor follows the caret, which is
	// what turns a move into "nothing is selected any more".
	if (!extendSelection && op != TextEdit::SelectAll) lb->selAnchor = lb->caret;
	return lb->caret != wasCaret || lb->selAnchor != wasAnchor;
}

// The focused selectable LABEL, or nullptr — the second, much smaller half of
// focusedTextField. A label has no editing state, so there is no m_focusEditing
// test here: focus IS the whole of it, and everything a label answers to
// (select, copy, move the caret) is harmless on one that was merely tabbed to.
HE::UIText* WidgetManager::focusedSelectableLabel(Instance*& outWidget)
{
	outWidget = nullptr;
	if (m_focusWidget == 0) return nullptr;
	Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return nullptr;
	auto* lb = HE::uiCast<HE::UIText>(w->tree.find(w->focusedElem));
	if (!lb || !lb->selectionEnabled()) return nullptr;
	// Same reason the field re-clamps: a script, an animation or a component
	// parameter may have rewritten the text since the last keystroke.
	lb->clampCaret();
	outWidget = w;
	return lb;
}

// Byte offset in the focused label that a pointer names. The label's own
// arithmetic, not the field's: a field draws its text six pixels in from the
// left and never anywhere else, a label is aligned in nine positions and wraps
// against its own width, so the rect goes in whole and UIText::caretAtPoint
// does the rest out of the same row list its glyphs came from.
bool WidgetManager::labelCaretAtPointer(float vpWidth, float vpHeight,
                                        float mouseX, float mouseY, size_t& outOffset)
{
	Instance* w = nullptr;
	HE::UIText* lb = focusedSelectableLabel(w);
	if (!lb) return false;
	const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);
	const HE::UIWidgetRect r = HE::uiElementRect(w->tree, *lb, &canvas);
	float us = 1.0f, vs = 1.0f;
	HE::uiElementUnitScale(w->tree, *lb, us, vs, &canvas);
	const HE::UIWidgetRect px = toPixelRect(r, canvas);
	outOffset = lb->caretAtPoint(px, canvas.scaleY * vs, mouseX, mouseY, m_fontScale);
	return true;
}

std::string WidgetManager::focusedSelection() const
{
	const Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return {};
	const HE::UIElement* e = w->tree.find(w->focusedElem);
	// A label answers this too — copying out of one is the whole point of the
	// flag, and the clipboard key must not have to ask which of the two it is
	// standing on.
	if (const auto* lb = HE::uiCast<HE::UIText>(e))
		return lb->selectionEnabled() ? lb->selectedText() : std::string();
	const auto* ti = HE::uiCast<HE::UITextInput>(e);
	return ti ? ti->selectedText() : std::string();
}

bool WidgetManager::deleteFocusedSelection()
{
	m_visualDirty = true;   // see inputText
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	if (!ti || !ti->editable) return false;
	const HE::UITextInput::EditState before{ ti->text, ti->caret, ti->selAnchor };
	if (!ti->deleteSelection()) return false;
	// A cut is always its own step, never folded into neighbouring typing.
	ti->recordEdit(before, HE::UITextInput::EditKind::Replace, /*coalesce=*/false);
	const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);
	rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
	return true;
}

bool WidgetManager::undoFocusedText() { return stepFocusedTextHistory(/*redo=*/false); }
bool WidgetManager::redoFocusedText() { return stepFocusedTextHistory(/*redo=*/true);  }

bool WidgetManager::stepFocusedTextHistory(bool redo)
{
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	// A read-only field has no history to walk: nothing was ever typed into it,
	// and putting text back into one would be the one way to edit it.
	if (!ti || !ti->editable) return false;
	if (!(redo ? ti->redoEdit() : ti->undoEdit())) return false;
	m_visualDirty = true;
	const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);
	rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
	return true;
}

void WidgetManager::sealFocusedUndoRun()
{
	Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return;
	if (auto* ti = HE::uiCast<HE::UITextInput>(w->tree.find(w->focusedElem)))
		ti->sealUndoRun();
}

// Byte offset in the focused field that a pointer at (mouseX, mouseY) points at.
// The one place the canvas/rect/padding arithmetic lives, so click, drag and
// double-click cannot drift apart the way image and hit-area would if extract
// and processPointer used different canvases.
bool WidgetManager::caretOffsetAtPointer(float vpWidth, float vpHeight,
                                         float mouseX, float mouseY, size_t& outOffset)
{
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	if (!ti) return false;
	const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);
	const HE::UIWidgetRect r = HE::uiElementRect(w->tree, *ti, &canvas);
	float us = 1.0f, vs = 1.0f;
	HE::uiElementUnitScale(w->tree, *ti, us, vs, &canvas);
	// Same 6-unit padding the field draws its text with, in pixels.
	constexpr float kPad = 6.0f;
	const float localX = mouseX - (r.x * canvas.scaleX + kPad);
	// Y is measured from the top of the text area, which is where render() puts
	// the first line. Single-line fields ignore it.
	const float localY = mouseY - (r.y * canvas.scaleY + kPad);
	outOffset = ti->caretAtPoint(localX, localY, canvas.scaleY * vs, m_fontScale);
	return true;
}

bool WidgetManager::setCaretFromPointer(float vpWidth, float vpHeight,
                                        float mouseX, float mouseY)
{
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	size_t at = 0;
	if (!ti)
	{
		// Not a field: a selectable label, where a press puts the caret and
		// drops whatever was selected before it.
		if (HE::UIText* lb = focusedSelectableLabel(w))
			if (labelCaretAtPointer(vpWidth, vpHeight, mouseX, mouseY, at))
			{
				lb->caret = lb->selAnchor = at;
				return true;
			}
		return false;
	}
	if (!caretOffsetAtPointer(vpWidth, vpHeight, mouseX, mouseY, at)) return false;
	ti->caret = ti->selAnchor = at;
	// Any move that is not an up/down arrow forgets the column those arrows were
	// aiming for — see UITextInput::preferredCaretX.
	ti->preferredCaretX = -1.0f;
	ti->sealUndoRun();   // clicking elsewhere ends the run, like an arrow key
	return true;
}

bool WidgetManager::dragCaretFromPointer(float vpWidth, float vpHeight,
                                         float mouseX, float mouseY)
{
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	size_t at = 0;
	if (!ti)
	{
		if (HE::UIText* lb = focusedSelectableLabel(w))
			if (labelCaretAtPointer(vpWidth, vpHeight, mouseX, mouseY, at))
			{
				if (at == lb->caret) return false;
				lb->caret = at;   // the anchor stays where the press put it
				return true;
			}
		return false;
	}
	if (!ti->selectable) return false;
	if (!caretOffsetAtPointer(vpWidth, vpHeight, mouseX, mouseY, at)) return false;
	if (at == ti->caret) return false;
	// The ANCHOR stays where the press put it — that is what makes this a drag
	// rather than a second click.
	ti->caret = at;
	ti->preferredCaretX = -1.0f;
	ti->sealUndoRun();
	return true;
}

bool WidgetManager::selectWordAtPointer(float vpWidth, float vpHeight,
                                        float mouseX, float mouseY)
{
	pointerPlace(vpWidth, vpHeight, mouseX, mouseY);
	Instance* w = nullptr;
	HE::UITextInput* ti = focusedTextField(w);
	size_t at = 0;
	if (!ti)
	{
		HE::UIText* lb = focusedSelectableLabel(w);
		if (!lb || lb->text.empty()) return false;
		if (!labelCaretAtPointer(vpWidth, vpHeight, mouseX, mouseY, at)) return false;
		size_t lfrom = 0, lto = 0;
		wordAround(lb->text, at, lfrom, lto);
		if (lfrom == lto) return false;
		lb->selAnchor = lfrom;
		lb->caret     = lto;
		return true;
	}
	if (!ti->selectable || ti->text.empty()) return false;
	if (!caretOffsetAtPointer(vpWidth, vpHeight, mouseX, mouseY, at)) return false;
	size_t from = 0, to = 0;
	wordAround(ti->text, at, from, to);
	if (from == to) return false;
	ti->selAnchor = from;
	ti->caret     = to;
	ti->sealUndoRun();
	return true;
}

std::vector<int> WidgetManager::liveIds() const
{
	std::vector<int> ids;
	ids.reserve(m_instances.size());
	for (const Instance& w : m_instances) ids.push_back(w.id);
	return ids;
}

// ── Keeping what the preview holds across a reload (plan E4, Stufe 3) ────────
namespace
{
// What a person can put INTO an element, per type. Deliberately short: a label
// a script wrote is output, not state, and carrying it across a reload would
// paste the old answer over a freshly computed one.
//
// One table rather than a chain of dynamic_casts, because "which properties are
// state" is a question about the TYPE and this is the only place that answers
// it — a new widget type adds a row here or is simply not carried, which is the
// safe direction to be wrong in.
const std::vector<std::string>* statePropsOf(HE::UIWidgetType t)
{
	static const std::vector<std::string> kText   = { "Text" };
	static const std::vector<std::string> kCheck  = { "Checked" };
	static const std::vector<std::string> kSlider = { "Value", "Value Low" };
	static const std::vector<std::string> kCombo  = { "Selected Index" };
	// Column Widths sits beside Selection for exactly the same reason: it is
	// what a PERSON dragged, and a reload that threw it away would put every
	// column back where the author left it.
	static const std::vector<std::string> kList   = { "Selection", "Column Widths" };
	// Which tab you were on and where you dragged the divider are things a
	// PERSON put there, so a save must not throw them away — the same rule the
	// text in a field follows.
	static const std::vector<std::string> kTab    = { "Active Tab" };
	static const std::vector<std::string> kPage   = { "Page" };
	static const std::vector<std::string> kSplit  = { "Ratio" };
	// Which sections are folded open is the same kind of thing: a person put it
	// there by clicking headings, and a reload that threw it away would fold the
	// stack back to whatever the author left.
	static const std::vector<std::string> kAcc    = { "Expanded" };
	// A picked date and a picked colour are things a PERSON put there, so a
	// reload must carry them across — the same rule the text in a field follows.
	// The calendar's three, because the date is three properties.
	static const std::vector<std::string> kDate   = { "Year", "Month", "Day" };
	static const std::vector<std::string> kColor  = { "Color" };
	// A tree's picked node and its folds are the list's selection and the
	// accordion's folds in one element: both a person's doing.
	static const std::vector<std::string> kTree   = { "Selected", "Collapsed" };
	switch (t)
	{
		case HE::UIWidgetType::RadioButton: return &kCheck;
		case HE::UIWidgetType::TreeView:    return &kTree;
		case HE::UIWidgetType::TabBox:      return &kTab;
		case HE::UIWidgetType::Carousel:    return &kPage;
		case HE::UIWidgetType::Splitter:    return &kSplit;
		case HE::UIWidgetType::Accordion:   return &kAcc;
		case HE::UIWidgetType::DatePicker:  return &kDate;
		case HE::UIWidgetType::ColorPicker: return &kColor;
		case HE::UIWidgetType::TextInput:   return &kText;
		case HE::UIWidgetType::CheckBox:    return &kCheck;
		case HE::UIWidgetType::Slider:      return &kSlider;
		case HE::UIWidgetType::ComboBox:    return &kCombo;
		case HE::UIWidgetType::ListView:    return &kList;
		default:                            return nullptr;
	}
}
} // namespace

WidgetManager::StateSnapshot WidgetManager::captureState() const
{
	StateSnapshot snap;
	std::unordered_map<std::string, int> seen;   // asset path → copies so far

	for (const Instance& w : m_instances)
	{
		StateSnapshot::Key key;
		key.asset = w.assetPath;
		key.copy  = seen[w.assetPath]++;

		for (const auto& ep : w.tree.elements)
		{
			if (!ep) continue;
			const HE::UIElement& e = *ep;
			StateSnapshot::Element row;
			row.key       = key;
			row.elementId = e.id;

			if (const std::vector<std::string>* props = statePropsOf(e.type()))
				for (const std::string& p : *props)
					row.props.emplace_back(p, e.getPropAny(p));

			if (const auto* ti = HE::uiCast<HE::UITextInput>(&e))
				row.caret = static_cast<long long>(ti->caret);
			// Asked through the same virtual the scrolling itself goes through,
			// so a scroll box and a list are one case and a container added
			// later is carried without touching this.
			if (const float* off = const_cast<HE::UIElement&>(e).scrollOffsetPtr())
			{ row.scroll = *off; row.hasScroll = true; }

			if (!row.props.empty() || row.caret >= 0 || row.hasScroll)
				snap.elements.push_back(std::move(row));
		}

		snap.focus.emplace_back(key, w.focusedElem);
		if (w.scriptId != 0)
			snap.vars.emplace_back(key, rt().variablesSnapshot(w.scriptId));
	}
	return snap;
}

int WidgetManager::restoreState(const StateSnapshot& snapshot)
{
	int landed = 0;
	// Which live widget answers to which key: the copies of each asset in
	// creation order, so a key (asset, copy) is one hash lookup and an index.
	// Built once rather than searched per row: a page with a list of a hundred
	// rows is a hundred widgets, and the snapshot has an entry for each of them.
	std::unordered_map<std::string, std::vector<Instance*>> copiesOf;
	for (Instance& w : m_instances)
		copiesOf[w.assetPath].push_back(&w);

	auto findWidget = [&](const StateSnapshot::Key& k) -> Instance*
	{
		const auto it = copiesOf.find(k.asset);
		if (it == copiesOf.end() || k.copy < 0 ||
		    static_cast<std::size_t>(k.copy) >= it->second.size()) return nullptr;
		return it->second[static_cast<std::size_t>(k.copy)];
	};

	for (const StateSnapshot::Element& row : snapshot.elements)
	{
		Instance* w = findWidget(row.key);
		if (!w) continue;
		HE::UIElement* e = w->tree.find(row.elementId);
		// The id is gone, or now belongs to a different KIND of element — the
		// widget was restructured. Dropped rather than written into whatever is
		// there now, which is the same rule a component parameter follows.
		if (!e) continue;

		for (const auto& [prop, value] : row.props)
		{
			// The property has to still exist AND still mean the same type. A
			// CheckBox turned into a Slider keeps neither.
			const HE::UIPropValue cur = e->getPropAny(prop);
			if (cur.type != value.type) continue;
			e->setPropAny(prop, value);
			++landed;
		}
		if (row.caret >= 0)
			if (auto* ti = HE::uiCast<HE::UITextInput>(e))
			{
				// Clamped to the text that is actually there now, and moved to a
				// character boundary: the text may have been restored from the
				// snapshot or may be the asset's own, and a caret in the middle
				// of a UTF-8 sequence is a crash waiting for the next keypress.
				const size_t want = static_cast<size_t>(row.caret);
				ti->caret = HE::uiUtf8Clamp(ti->text, want > ti->text.size() ? ti->text.size() : want);
				ti->selAnchor = ti->caret;
				++landed;
			}
		if (row.hasScroll)
			if (float* off = e->scrollOffsetPtr()) { *off = row.scroll; ++landed; }
	}

	for (const auto& [key, elem] : snapshot.focus)
		if (Instance* w = findWidget(key))
			if (elem != 0 && w->tree.find(elem))
			{
				// Only a REAL focus counts. Restoring "nothing was focused" onto
				// a widget that already has nothing focused is not a piece of
				// state that survived, and counting it would keep `landed` above
				// zero for every widget — which is exactly the number the editor
				// uses to decide whether to say the state was lost.
				w->focusedElem = elem;
				++landed;
			}

	for (const auto& [key, values] : snapshot.vars)
	{
		Instance* w = findWidget(key);
		if (!w || w->scriptId == 0) continue;
		// What the REBUILT instance declares. Taken right after OnInit, this is
		// the graph's own variable set seeded from its defaults — so membership
		// in it is the only honest answer to "does this variable still exist".
		//
		// Asking getVariable instead does NOT work, and the difference is easy
		// to miss: an undeclared name reads back as a default-constructed Value,
		// whose type is Float. A Float variable that was renamed or deleted
		// therefore type-MATCHES that accidental default and would be recreated
		// in the store — a value nothing reads, nothing clears, and a later
		// rename could collide with. The type check below still earns its place
		// for a variable that stayed but changed type.
		const auto declared = rt().variablesSnapshot(w->scriptId);
		for (const auto& [name, value] : values)
		{
			const auto it = declared.find(name);
			if (it == declared.end()) continue;      // renamed or removed
			if (it->second.type != value.type) continue;
			rt().setVariable(w->scriptId, name, value);
			++landed;
		}
	}

	// Everything above changed what is on screen, and in an app nothing else
	// asks for a frame.
	if (landed > 0) m_visualDirty = true;
	return landed;
}

bool WidgetManager::selectAllFocused()
{
	return editFocusedText(TextEdit::SelectAll, false);
}

void WidgetManager::inputSubmit()
{
	if (m_focusWidget == 0) return;
	Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return;
	auto* ti = HE::uiCast<HE::UITextInput>(w->tree.find(w->focusedElem));
	if (!ti) return;
	const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);

	// In a MULTILINE field, Return is a new line and not a commit — decided
	// here, in the one place Return arrives, rather than by asking every host to
	// learn the difference. There is no key left to mean "done" once Enter means
	// "new line"; such a field commits when it loses focus (see UITextInput).
	if (ti->multiline)
	{
		if (!ti->editable) return;
		const HE::UITextInput::EditState before{ ti->text, ti->caret, ti->selAnchor };
		const bool replaced = ti->deleteSelection();
		// Through the same filter every other character goes through: a field
		// that only accepts digits must not gain a newline through the one key
		// that skipped the check.
		if (!ti->acceptsCharacter("\n", ti->caret))
		{
			// The selection is already gone; record that much and say so.
			if (replaced)
			{
				ti->recordEdit(before, HE::UITextInput::EditKind::Replace, false);
				m_visualDirty = true;
				rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
			}
			return;
		}
		ti->text.insert(ti->caret, 1, '\n');
		ti->caret = ti->selAnchor = ti->caret + 1;
		ti->preferredCaretX = -1.0f;
		// A new line is its own undo step: taking back a paragraph should not
		// also take back the sentence before it.
		ti->recordEdit(before, HE::UITextInput::EditKind::Replace, /*coalesce=*/false);
		ti->sealUndoRun();
		m_visualDirty = true;
		rt().fireOnTextChanged(t.scriptId, t.elem, ti->text);
		return;
	}
	rt().fireOnTextCommitted(t.scriptId, t.elem, ti->text);
}

void WidgetManager::playElementSound(const Instance& w, int elem, std::string HE::UIElement::* which)
{
	if (!m_soundSink) return;
	const HE::UIElement* e = w.tree.find(elem);
	// A disabled control answers nothing, and that includes the click it would
	// have made.
	if (!e || (e->*which).empty() || !HE::uiElementEffectiveEnabled(w.tree, *e)) return;
	m_soundSink(e->*which);
}

void WidgetManager::activateElement(Instance& w, int elemId)
{
	HE::UIElement* e = w.tree.find(elemId);
	if (!e) return;
	playElementSound(w, elemId, &HE::UIElement::clickSound);
	const ScriptTarget target = scriptTargetFor(w, elemId);
	auto fireP = [&](void (HorizonCode::Runtime::*fn)(HorizonCode::InstanceId, int))
	{ (rt().*fn)(target.scriptId, target.elem); };

	switch (e->type())
	{
	case HE::UIWidgetType::Button:
		fireP(&HorizonCode::Runtime::fireOnClicked);
		fireP(&HorizonCode::Runtime::fireOnReleased);
		break;
	case HE::UIWidgetType::Panel:
	case HE::UIWidgetType::Image:
		fireP(&HorizonCode::Runtime::fireOnClicked);
		break;
	case HE::UIWidgetType::CheckBox:
		if (auto* cb = HE::uiCast<HE::UICheckBox>(e))
		{
			cb->checked = !cb->checked;
			rt().fireOnCheckChanged(target.scriptId, target.elem, cb->checked);
		}
		break;
	case HE::UIWidgetType::RadioButton:
		// On, never off: a group with no answer is not a state a set of radio
		// buttons has. The others in its group go off inside.
		if (auto* rb = HE::uiCast<HE::UIRadioButton>(e))
			checkRadioButton(w, *rb);
		break;
	case HE::UIWidgetType::ComboBox:
		// It OPENS. It used to advance to the next option, which was usable with
		// three entries, unusable with twenty, and is not what a dropdown means
		// anywhere else in computing. The open list belongs to the manager (see
		// the Dropdown grab) because it hangs outside this element's rect.
		if (auto* combo = HE::uiCast<HE::UIComboBox>(e))
			if (!combo->options.empty() && !combo->open)
			{
				combo->open = true;
				combo->hoverIndex = combo->selectedIndex;
				Grab g;
				g.kind = Grab::Kind::Dropdown;
				g.widget = w.id;
				g.elem   = elemId;
				g.prevFocusWidget = m_focusWidget;
				if (const Instance* pf = find(m_focusWidget)) g.prevFocusElem = pf->focusedElem;
				m_grabs.push_back(g);
				m_visualDirty = true;
			}
		break;
	case HE::UIWidgetType::DatePicker:
		// Which day, asked at the pointer's LAST position — the release just
		// happened there, and the press/release pairing above has already made
		// sure the press was on this element too.
		if (auto* dp = HE::uiCast<HE::UIDatePicker>(e))
		{
			const HE::UIWidgetCanvas canvas =
				resolveCanvas(w.tree, w.windowId,m_lastViewportW, m_lastViewportH);
			const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *dp, &canvas);
			const HE::UIWidgetRect pxr = toPixelRect(r, canvas);
			const int cell = HE::UIDatePicker::cellAt(pxr, m_pointerX, m_pointerY);
			if (cell >= 0)
			{
				int cy = 0, cm = 0, cd = 0;
				dp->dateAtCell(cell, cy, cm, cd);
				// A day from the month before or after PAGES there and picks it.
				// Every calendar does this, and it is the shortest way to the
				// 1st of next month there is.
				const std::string was = dp->isoDate();
				dp->year = cy; dp->month = cm; dp->day = cd;
				if (dp->isoDate() != was)
				{
					m_visualDirty = true;
					rt().fireOnDateChanged(target.scriptId, target.elem, dp->isoDate());
				}
			}
		}
		break;
	case HE::UIWidgetType::Text:
		// A link, and only a link: the rest of a label is not a button. Which one
		// is asked at the pointer's LAST position, which is where the release
		// just happened — a press on a link and a release somewhere else is not
		// a click on it, and the press/release pairing above already sees to that.
		if (const std::string id = linkAtPoint(w, elemId, m_pointerX, m_pointerY); !id.empty())
			rt().fireOnLinkClicked(target.scriptId, target.elem, id);
		break;
	default:
		break;
	}
}

// ── Which link of a rich-text label a point is on ────────────────────────────
// The element's own pixel rect and font scale, worked out the way `extract`
// works them out, and handed to the layout the draw uses. Two callers — the
// cursor and the click — and they must agree with the picture or a link is
// clickable somewhere other than where it is written.
std::string WidgetManager::linkAtPoint(Instance& w, int elemId, float x, float y) const
{
	const auto* t = HE::uiCast<HE::UIText>(w.tree.find(elemId));
	if (!t || !t->richText) return {};
	const HE::UIWidgetCanvas canvas =
		resolveCanvas(w.tree, w.windowId,m_lastViewportW, m_lastViewportH);
	const HE::UIWidgetRect r = HE::uiElementRect(w.tree, *t, &canvas);
	float us = 1.0f, vs = 1.0f;
	HE::uiElementUnitScale(w.tree, *t, us, vs, &canvas);
	const HE::UIWidgetRect px = toPixelRect(r, canvas);
	return t->linkAt(px, canvas.scaleY * vs, x, y, m_fontScale);
}

// May the KEYBOARD walk onto this, as opposed to may it be focused at all? One
// answer for Tab and for the arrow keys, because two would be two, and the one
// that got forgotten would be the one that walks somewhere it cannot walk out
// of again.
//
// Only a selectable label is off the route today. It is a paragraph, not a form
// control: no toolkit puts static text in a tab order, a keyboard user would
// pay one keystroke per paragraph, and the arrow keys are worse than Tab there
// because a focused label swallows them to move its own caret — arriving on one
// with the keyboard would be arriving somewhere only Tab gets you out of. Click
// and setFocus still reach it, which is what "not on the route" means and "not
// focusable" would not. An author who disagrees says so with a positive Tab
// Index.
bool WidgetManager::onKeyboardRoute(const HE::UIElement& e) const
{
	if (e.tabIndex > 0) return true;
	if (const auto* lb = HE::uiCast<HE::UIText>(&e))
		if (lb->selectionEnabled()) return false;
	return true;
}

bool WidgetManager::isFocusable(const Instance& w, const HE::UIElement& e,
                                const HE::UIWidgetCanvas& canvas) const
{
	if (!isInteractive(w, e)) return false;
	if (!HE::uiElementEffectiveVisible(w.tree, e)) return false;
	if (!HE::uiElementEffectiveEnabled(w.tree, e)) return false;
	if (HE::uiElementEffectiveOpacity(w.tree, e) <= 0.001f) return false;
	// Scrolled out of its own list, say: not on screen, so not reachable.
	HE::UIWidgetRect clip{};
	if (HE::uiElementClipRect(w.tree, e, clip, &canvas))
	{
		const HE::UIWidgetRect r = HE::uiElementRect(w.tree, e, &canvas);
		if (r.x + r.w <= clip.x || r.x >= clip.x + clip.w ||
		    r.y + r.h <= clip.y || r.y >= clip.y + clip.h) return false;
	}
	return true;
}

int WidgetManager::focusedElement() const
{
	const Instance* w = find(m_focusWidget);
	return w ? w->focusedElem : 0;
}

bool WidgetManager::setFocus(int widgetId, int elementId)
{
	// The focus ring is four quads in the frame, so moving it is a visual change
	// even when nothing else about the element is.
	m_visualDirty = true;
	Instance* w = find(widgetId);
	if (!w) return false;
	// Moving the focus always leaves editing behind: the keyboard belongs to
	// the field somebody confirmed into, and the moment the focus is somewhere
	// else that is nobody.
	m_focusEditing = false;
	// …and it ends the undo group the field it is leaving was collecting, so
	// coming back to that field and typing does not extend what was typed
	// before somebody went elsewhere.
	sealFocusedUndoRun();
	// Focus events go to whichever script owns the element (see scriptTargetFor).
	auto fireFocus = [&](void (HorizonCode::Runtime::*fn)(HorizonCode::InstanceId, int), int elem)
	{
		const ScriptTarget t = scriptTargetFor(*w, elem);
		(rt().*fn)(t.scriptId, t.elem);
	};
	if (elementId != 0 && !w->tree.find(elementId)) return false;
	if (elementId != 0 && w->focusedElem == elementId)
	{
		// Another widget may have had the keyboard since: take it back, silently,
		// because this one heard no OnUnfocused either.
		m_focusWidget = widgetId;
		return true;
	}
	// The new state before the events, and everything looked up again between them:
	// an OnUnfocused handler may create a widget, which moves m_instances, open a
	// dialog, or put the focus somewhere itself. Then its choice stands, and what
	// was only passed through hears neither event, or two handlers that send the
	// focus back would go round for ever.
	const int  old  = w->focusedElem;
	const bool told = m_focusArriving != std::pair<int, int>{ widgetId, old };
	m_focusArriving = {};
	w->focusedElem  = elementId;
	if (elementId != 0)                 m_focusWidget = widgetId;
	else if (m_focusWidget == widgetId) m_focusWidget = 0;
	if (old != 0 && told)
	{
		m_focusArriving = { widgetId, elementId };
		fireFocus(&HorizonCode::Runtime::fireOnUnfocused, old);
		m_focusArriving = {};
		w = find(widgetId);
		if (!w || w->focusedElem != elementId || (elementId != 0 && m_focusWidget != widgetId)) return false;
	}
	if (elementId == 0) return true;
	playElementSound(*w, elementId, &HE::UIElement::focusSound);
	fireFocus(&HorizonCode::Runtime::fireOnFocused, elementId);   // last, for the same reason
	return true;
}

bool WidgetManager::focusIfUsable(int widgetId, int elementId)
{
	const Instance* w = find(widgetId);
	const HE::UIElement* e = w ? w->tree.find(elementId) : nullptr;
	// Not while a layer above holds the input: a HUD behind an open dialog must
	// not take the focus out of it.
	if (!e || !w->visible || !takesInput(widgetId)) return false;
	if (!isFocusable(*w, *e, resolveCanvas(w->tree, w->windowId, m_lastViewportW, m_lastViewportH)))
		return false;
	return setFocus(widgetId, elementId);
}

bool WidgetManager::isEditingText() const
{
	return m_focusEditing && hasFocusedTextField();
}

bool WidgetManager::isSelectingText() const
{
	const Instance* w = find(m_focusWidget);
	if (!w || !w->visible || w->focusedElem == 0) return false;
	const auto* lb = HE::uiCast<HE::UIText>(w->tree.find(w->focusedElem));
	return lb && lb->selectionEnabled();
}

bool WidgetManager::stopEditingText()
{
	if (!m_focusEditing) return false;
	m_focusEditing = false;
	sealFocusedUndoRun();   // see setFocus
	m_visualDirty = true;   // the caret goes away
	return true;
}

bool WidgetManager::hasFocusedTextField() const
{
	const Instance* w = find(m_focusWidget);
	if (!w || !w->visible || w->focusedElem == 0) return false;
	const auto* ti = HE::uiCast<HE::UITextInput>(w->tree.find(w->focusedElem));
	// Editable OR selectable: a read-only field still takes the arrows to move
	// its selection and Ctrl+C to copy out of it, so it owns the keyboard just
	// as much as one being typed into. A field that is neither is inert and
	// keeps nothing. So is one switched off or hidden while focused (see
	// focusedTextField): the keyboard goes back to the game until it returns.
	return ti && (ti->editable || ti->selectable) &&
	       HE::uiElementEffectiveEnabled(w->tree, *ti) &&
	       HE::uiElementEffectiveVisible(w->tree, *ti);
}

// The entry of an open list that was chosen, by pointer or by Enter. A combo
// keeps it and says so only when it changed; a context menu keeps nothing and
// says so every time — choosing "Copy" twice is two commands.
void WidgetManager::pickDropdownOption(int widgetId, int elemId, int index)
{
	Instance* w = find(widgetId);
	auto* cb = w ? HE::uiCast<HE::UIComboBox>(w->tree.find(elemId)) : nullptr;
	if (!cb || index < 0 || index >= static_cast<int>(cb->options.size())) return;
	const bool menu = cb->type() == HE::UIWidgetType::ContextMenu;
	if (!menu && cb->selectedIndex == index) return;
	if (!menu) cb->selectedIndex = index;
	const ScriptTarget t = scriptTargetFor(*w, cb->id);
	rt().fireOnSelectionChanged(t.scriptId, t.elem, index);
}

// Hangs `menuElem`'s card at a point of the viewport (pixels). The same grab a
// ComboBox's list takes, so everything that closes one closes the other.
bool WidgetManager::openContextMenuAt(Instance& w, int menuElem, float vpWidth, float vpHeight,
                                      float px, float py)
{
	auto* menu = HE::uiCast<HE::UIContextMenu>(w.tree.find(menuElem));
	if (!menu || menu->open || menu->options.empty()) return false;
	if (!HE::uiElementEffectiveEnabled(w.tree, *menu) || !HE::uiElementEffectiveVisible(w.tree, *menu))
		return false;
	const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId, vpWidth, vpHeight);
	if (canvas.scaleX <= 0.0f || canvas.scaleY <= 0.0f) return false;
	menu->anchorX = px / canvas.scaleX;
	menu->anchorY = py / canvas.scaleY;
	menu->open = true;
	menu->hoverIndex = -1;
	Grab g;
	g.kind = Grab::Kind::Dropdown;
	g.widget = w.id;
	g.elem   = menuElem;
	g.prevFocusWidget = m_focusWidget;
	if (const Instance* pf = find(m_focusWidget)) g.prevFocusElem = pf->focusedElem;
	m_grabs.push_back(g);
	m_visualDirty = true;
	return true;
}

bool WidgetManager::turnCarousel(Instance& w, int carouselElem, int page)
{
	auto* car = HE::uiCast<HE::UICarousel>(w.tree.find(carouselElem));
	const int count = car ? HE::uiChildCountOf(w.tree, carouselElem) : 0;
	if (!car || page < 0 || page >= count || page == car->page(count)) return false;
	car->activeTab = page;
	m_visualDirty = true;
	// The focus must not stay on something nobody can see any more.
	if (const HE::UIElement* f = w.tree.find(w.focusedElem);
	    f && f->id != carouselElem && w.tree.isDescendantOf(f->id, carouselElem) &&
	    !HE::uiElementEffectiveVisible(w.tree, *f))
		w.focusedElem = 0;
	// Last: the handler is graph code and may create or destroy widgets, which
	// moves m_instances under `w`.
	const ScriptTarget t = scriptTargetFor(w, carouselElem);
	rt().fireOnValueChanged(t.scriptId, t.elem, static_cast<float>(page));
	return true;
}

bool WidgetManager::showToast(int widgetId, const std::string& toastName, const std::string& text)
{
	Instance* w = find(widgetId);
	const int elem = w ? elementIdByName(widgetId, toastName) : 0;
	auto* toast = elem != 0 ? HE::uiCast<HE::UIToast>(w->tree.find(elem)) : nullptr;
	if (!toast) return false;
	toast->show(text);
	// Said here and not left to the next tick: an application that only draws
	// when something asks would otherwise never get to that tick.
	m_spinning = true;
	m_visualDirty = true;
	return true;
}

bool WidgetManager::openContextMenu(int widgetId, const std::string& menuName)
{
	Instance* w = find(widgetId);
	const int elem = w ? elementIdByName(widgetId, menuName) : 0;
	return elem != 0 && openContextMenuAt(*w, elem, m_lastViewportW, m_lastViewportH, m_pointerX, m_pointerY);
}

bool WidgetManager::hasOpenDropdown() const
{
	return !m_grabs.empty() && m_grabs.back().kind == Grab::Kind::Dropdown;
}

HE::UIComboBox* WidgetManager::openDropdown(Instance** owner)
{
	if (!hasOpenDropdown()) return nullptr;
	Instance* w = find(m_grabs.back().widget);
	if (!w) return nullptr;
	auto* cb = HE::uiCast<HE::UIComboBox>(w->tree.find(m_grabs.back().elem));
	if (cb && owner) *owner = w;
	return cb;
}

bool WidgetManager::activateFocused()
{
	m_visualDirty = true;   // a press changes the element's drawn state

	// With a list open, Enter takes the entry the arrows walked to — the same
	// thing releasing the button over it does, and the only thing the key can
	// mean while it hangs there. Before the focus is even looked at: the focus
	// is on the combo, and activating THAT would try to open a list that is
	// already open.
	if (Instance* dw = nullptr; HE::UIComboBox* cb = openDropdown(&dw))
	{
		const int pick = cb->hoverIndex;
		const int wid = dw->id, elem = cb->id;
		popGrab(/*notify=*/false);
		pickDropdownOption(wid, elem, pick);
		return true;
	}

	Instance* w = find(m_focusWidget);
	if (!w || w->focusedElem == 0) return false;
	// A focused element that has since been disabled or hidden, alone or with its
	// whole widget, does nothing — the same rule the pointer obeys.
	const HE::UIElement* e = w->tree.find(w->focusedElem);
	if (!e || !w->visible || !HE::uiElementEffectiveEnabled(w->tree, *e) ||
	    !HE::uiElementEffectiveVisible(w->tree, *e)) return false;
	// A text field starts being EDITED. Reaching one with Tab does not give it
	// the keyboard — this is the confirmation that does, and until it comes the
	// arrows and Tab still belong to the form, which is what stops the tab order
	// from dying in the first search box it walks into.
	if (const auto* ti = HE::uiCast<HE::UITextInput>(w->tree.find(w->focusedElem));
	    ti && (ti->editable || ti->selectable))
	{
		m_focusEditing = true;
		return true;
	}
	// A range slider switches which of its two handles the arrows move: the
	// only way to the lower one without a mouse.
	if (auto* rs = HE::uiCast<HE::UISlider>(w->tree.find(w->focusedElem)); rs && rs->range)
	{
		rs->lowActive = !rs->lowActive;
		return true;
	}
	// A list opens its picked row rather than clicking itself. Deliberately NOT
	// in activateElement: that one also runs on every pointer release, and a
	// list where a single click both picks and opens is a list you cannot browse.
	if (auto* lv = HE::uiCast<HE::UIListView>(w->tree.find(w->focusedElem)))
	{
		const int item = lv->firstSelected();
		if (item < 0) return false;
		const ScriptTarget t = scriptTargetFor(*w, lv->id);
		rt().fireOnRowActivated(t.scriptId, t.elem, item);
		return true;
	}
	// …and a tree opens its picked NODE, for the same reason.
	if (auto* tv = HE::uiCast<HE::UITreeView>(w->tree.find(w->focusedElem)))
	{
		if (tv->selected < 0 || tv->selected >= tv->nodeCount()) return false;
		const ScriptTarget t = scriptTargetFor(*w, tv->id);
		rt().fireOnRowActivated(t.scriptId, t.elem, tv->selected);
		return true;
	}
	activateElement(*w, w->focusedElem);
	return true;
}

bool WidgetManager::activateAtPointer(float vpWidth, float vpHeight,
                                      float mouseX, float mouseY)
{
	pointerPlace(vpWidth, vpHeight, mouseX, mouseY);
	syncLists();
	// Only the window the pointer is in — this is a gesture aimed at a place,
	// and a place is in exactly one window.
	const auto sorted = widgetsByZ(m_instances, m_pointerWindow, /*topFirst=*/true);

	for (Instance* wp : sorted)
	{
		Instance& w = *wp;
		if (!takesInput(w.id)) continue;
		const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
		for (auto& ep : w.tree.elements)
		{
			auto* lv = HE::uiCast<HE::UIListView>(ep.get());
			auto* tv = HE::uiCast<HE::UITreeView>(ep.get());
			if (!lv && !tv) continue;
			const HE::UIElement& e = *ep;
			if (!HE::uiElementEffectiveVisible(w.tree, e)) continue;
			if (!HE::uiElementEffectiveEnabled(w.tree, e)) continue;
			const HE::UIWidgetRect r = HE::uiElementRect(w.tree, e, &canvas);
			if (mouseX < r.x * canvas.scaleX || mouseX > (r.x + r.w) * canvas.scaleX ||
			    mouseY < r.y * canvas.scaleY || mouseY > (r.y + r.h) * canvas.scaleY)
				continue;
			if (lv)
			{
				const int item = listRowAtPointer(w.tree, *lv, canvas, mouseY);
				if (item < 0) continue;
				const ScriptTarget t = scriptTargetFor(w, lv->id);
				rt().fireOnRowActivated(t.scriptId, t.elem, item);
				return true;
			}
			// A tree: the NODE under the pointer opens. A double-click on a
			// branch also folds it, because that is what every file browser
			// does and a person's hands know it before their eyes do.
			float lx = 0.0f, ly = 0.0f;
			if (!treeLocalPoint(w.tree, *tv, canvas, mouseX, mouseY, lx, ly)) continue;
			const int row = tv->rowAt(ly);
			if (row < 0) continue;
			const int node = tv->visibleRows()[static_cast<std::size_t>(row)];
			const HE::UITreeView::Node& n = tv->nodes()[static_cast<std::size_t>(node)];
			if (n.hasChildren && !tv->onArrow(lx, n.depth)) toggleTreeNode(w, *tv, node);
			const ScriptTarget t = scriptTargetFor(w, tv->id);
			rt().fireOnRowActivated(t.scriptId, t.elem, node);
			return true;
		}
	}
	return false;
}

bool WidgetManager::navigateStick(float x, float y, float vpWidth, float vpHeight)
{
	// Past half the throw is a direction, inside a third is let go, and in
	// between the last answer stands: a stick resting on the edge of the zone
	// does not step again and again.
	const float len = std::sqrt(x * x + y * y);
	// Eight equal sectors, counted clockwise from "right" (y runs down).
	static const NavDir kOctant[8] = { NavDir::Right, NavDir::DownRight, NavDir::Down, NavDir::DownLeft,
	                                   NavDir::Left,  NavDir::UpLeft,    NavDir::Up,   NavDir::UpRight };
	const float angle = std::atan2(y, x) / 0.78539816f;   // in sectors, -4..4
	int dir = m_stickDir;
	if (len < 0.3f) dir = -1;
	else if (dir >= 0)
	{
		// The same for the angle: a sector is left only a fifth of a sector
		// past its border, so a stick held on the line between "right" and
		// "down-right" stays what it was.
		float off = angle - static_cast<float>(dir);
		off -= 8.0f * std::round(off / 8.0f);
		if (std::fabs(off) > 0.7f) dir = static_cast<int>(std::floor(angle + 8.5f)) % 8;
	}
	else if (len > 0.55f) dir = static_cast<int>(std::floor(angle + 8.5f)) % 8;
	if (dir == m_stickDir) return false;
	m_stickDir = dir;
	return dir >= 0 && navigate(kOctant[dir], vpWidth, vpHeight);
}

bool WidgetManager::navigate(NavDir dir, float vpWidth, float vpHeight)
{
	m_visualDirty = true;   // the focus ring moves

	// ── The layer on top decides what the arrows MEAN ────────────────────────
	// A dropdown hanging open takes up and down for its own entries. Moving the
	// focus to the next button instead would be answering a question nobody
	// asked — and that button is not reachable anyway, since takesInput has
	// already given the whole input to this widget. Left and right belong to
	// nobody here, so they are refused rather than falling through to the
	// spatial walk underneath the open list.
	if (Instance* dw = nullptr; HE::UIComboBox* cb = openDropdown(&dw))
	{
		const int count = static_cast<int>(cb->options.size());
		if (count == 0 || (dir != NavDir::Up && dir != NavDir::Down)) return false;
		// Clamped, not wrapped: running off the end of a list and reappearing at
		// the other one is a jump you have to watch to understand.
		const int cur = (cb->hoverIndex >= 0 && cb->hoverIndex < count)
			? std::clamp(cb->hoverIndex + (dir == NavDir::Down ? 1 : -1), 0, count - 1)
			: std::clamp(cb->selectedIndex, 0, count - 1);
		if (cur == cb->hoverIndex) return false;   // already at that end
		cb->hoverIndex = cur;
		return true;
	}
	// The widget the focus is in, else the topmost visible one that has
	// anything focusable at all — and all of it inside ONE window: the arrows
	// end at the window's edge, they do not step across into the next one.
	const uint32_t kwin = keyboardWindow();
	Instance* w = find(m_focusWidget);
	if (!w || !w->visible || !takesInput(w->id))
	{
		// With a layer up there is exactly one candidate, and it is the layer.
		// This is the focus TRAP: without it, Tab and the arrows walk out of an
		// open dialog into the page it is covering.
		if (const Grab* g = topGrabOf(kwin)) { w = find(g->widget); if (!w) return false; }
		else
		{
			// A sign in the world is not where the pad starts: it is pointed at, not walked to.
			const auto sorted = widgetsByZ(m_instances, kwin, /*topFirst=*/true,
				[](const Instance& inst) { return !inst.tree.inWorld; });
			w = sorted.empty() ? nullptr : sorted.front();
			if (!w) return false;
		}
	}
	const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);

	// A focused list takes up/down as a step through its ITEMS. Falling through
	// at either end is the point: Down on the last row hands the focus to
	// whatever is below the list, so a list is not a place the keyboard gets
	// stuck in.
	if (w->focusedElem != 0 && (dir == NavDir::Up || dir == NavDir::Down))
		if (auto* lv = HE::uiCast<HE::UIListView>(w->tree.find(w->focusedElem));
		    lv && lv->itemCount > 0 && lv->selectionMode != 0)
		{
			const int cur  = lv->firstSelected();
			const int next = cur < 0
				? (dir == NavDir::Down ? 0 : lv->itemCount - 1)
				: cur + (dir == NavDir::Down ? 1 : -1);
			if (next >= 0 && next < lv->itemCount)
			{
				lv->clearSelection();
				lv->setSelected(next, true);
				const ScriptTarget t = scriptTargetFor(*w, lv->id);
				rt().fireOnSelectionChanged(t.scriptId, t.elem, next);
				// The row it just picked has to be on screen, or stepping past
				// the bottom edge would move a highlight nobody can see.
				lv->scrollToItem(next);
				syncLists(*w);
				return true;
			}
		}

	// A focused tree takes all four arrows. Up and down step through the
	// VISIBLE rows and fall off at either end like the list does; left folds
	// the picked branch or, on a leaf or a folded branch, climbs to its parent;
	// right unfolds a branch or, on an open one, steps into its first child.
	// That is the keyboard every outliner and file browser has had for thirty
	// years, and a tree that takes only two of the keys is one you have to reach
	// for the mouse to fold.
	if (w->focusedElem != 0)
		if (auto* tv = HE::uiCast<HE::UITreeView>(w->tree.find(w->focusedElem)))
		{
			const std::vector<int> rows = tv->visibleRows();
			const auto& ns = tv->nodes();
			if (!rows.empty())
			{
				int curRow = -1;
				for (std::size_t i = 0; i < rows.size(); ++i)
					if (rows[i] == tv->selected) { curRow = static_cast<int>(i); break; }
				if (dir == NavDir::Up || dir == NavDir::Down)
				{
					const int next = curRow < 0
						? (dir == NavDir::Down ? 0 : static_cast<int>(rows.size()) - 1)
						: curRow + (dir == NavDir::Down ? 1 : -1);
					if (next >= 0 && next < static_cast<int>(rows.size()))
					{
						selectTreeNode(*w, *tv, rows[static_cast<std::size_t>(next)]);
						tv->scrollToRow(next);
						return true;
					}
				}
				else if (curRow >= 0 && (dir == NavDir::Left || dir == NavDir::Right))
				{
					const int node = tv->selected;
					const HE::UITreeView::Node& n = ns[static_cast<std::size_t>(node)];
					if (dir == NavDir::Left)
					{
						if (n.hasChildren && !tv->isCollapsed(node)) { toggleTreeNode(*w, *tv, node); return true; }
						if (n.parent >= 0) { selectTreeNode(*w, *tv, n.parent); return true; }
						return false;
					}
					if (n.hasChildren && tv->isCollapsed(node)) { toggleTreeNode(*w, *tv, node); return true; }
					if (n.hasChildren && curRow + 1 < static_cast<int>(rows.size()))
					{
						selectTreeNode(*w, *tv, rows[static_cast<std::size_t>(curRow + 1)]);
						tv->scrollToRow(curRow + 1);
						return true;
					}
					return false;
				}
			}
		}

	// A focused slider takes left/right as a value step instead of handing the
	// focus on — that is what those keys mean while a slider has the focus.
	// A vertical one takes up/down the same way, and left/right move on.
	if (w->focusedElem != 0)
		if (auto* s = HE::uiCast<HE::UISlider>(w->tree.find(w->focusedElem));
		    s && (s->vertical ? (dir == NavDir::Up || dir == NavDir::Down)
		                      : (dir == NavDir::Left || dir == NavDir::Right)))
		{
			const float span = s->maxValue - s->minValue;
			if (span > 0.0f)
			{
				const float step = s->step > 0.0f ? s->step : span * 0.05f;
				const bool  more = dir == NavDir::Right || dir == NavDir::Up;
				const float from = s->range && s->lowActive ? s->low() : s->value;
				if (float nv = 0.0f; s->moveActive(from + (more ? step : -step), nv))
				{
					const ScriptTarget t = scriptTargetFor(*w, w->focusedElem);
					rt().fireOnValueChanged(t.scriptId, t.elem, nv);
					return true;
				}
			}
			return false;
		}

	// The arrow keys follow the same route Tab does (onKeyboardRoute). Without
	// that a Down from the field above a paragraph lands ON the paragraph, which
	// then swallows every further arrow to move its own caret.
	const auto reachable = [&](const HE::UIElement& e)
	{ return isFocusable(*w, e, canvas) && onKeyboardRoute(e); };
	// Nothing focused yet: the widget's Start Focus if it has a usable one.
	if (w->focusedElem == 0)
		if (const HE::UIElement* s = w->tree.find(w->tree.startFocus); s && reachable(*s))
			return setFocus(w->id, s->id);
	const int best = HE::uiNavTarget(w->tree, &canvas, w->focusedElem, static_cast<int>(dir), reachable);
	// A carousel turns its page on Left/Right once the focus has nowhere
	// further to go INSIDE it: the next thing that way is on the next page, not
	// beside the carousel. At its last page (and no Wrap) the focus moves on.
	if (dir == NavDir::Left || dir == NavDir::Right)
	{
		int carId = 0;
		for (const HE::UIElement* a = w->tree.find(w->focusedElem); a && !carId;
		     a = w->tree.find(a->parentId))
			if (a->type() == HE::UIWidgetType::Carousel) carId = a->id;
		if (carId != 0 && (best == 0 || best == carId || !w->tree.isDescendantOf(best, carId)))
		{
			const int to = static_cast<const HE::UICarousel*>(w->tree.find(carId))->stepped(
				HE::uiChildCountOf(w->tree, carId), dir == NavDir::Right ? +1 : -1);
			if (to >= 0)
			{
				const int wid = w->id;
				turnCarousel(*w, carId, to);
				w = find(wid);            // the page's handler may have moved it
				if (!w) return true;
				// On to the first thing the new page offers; a page with
				// nothing to focus leaves it on the carousel, which turns on.
				int target = carId;
				for (const auto& ep : w->tree.elements)
					if (ep && ep->id != carId && w->tree.isDescendantOf(ep->id, carId) && reachable(*ep))
					{ target = ep->id; break; }
				setFocus(wid, target);
				return true;
			}
		}
	}
	if (best == 0) return false;
	return setFocus(w->id, best);
}

bool WidgetManager::focusNext(bool backwards, float vpWidth, float vpHeight)
{
	m_visualDirty = true;

	// An open list takes Tab too, and steps through its ENTRIES with it. The
	// layer on top decides what a key means, and while a list hangs there the
	// only things a keyboard can reach are its rows: Tab used to close it and
	// move on, which walked out of a list somebody had just opened. Escape is
	// how you leave without choosing and Enter is how you take one; Tab is
	// simply the down arrow of a form.
	if (hasOpenDropdown())
		return navigate(backwards ? NavDir::Up : NavDir::Down, vpWidth, vpHeight);

	// Whose form is being tabbed through: the layer, else the widget that has
	// the focus, else the topmost visible one. Same three answers navigate()
	// gives, and for the same reason — a Tab must not walk out of a dialog.
	// …and all three answers come from ONE window: Tab ends at the window's
	// edge rather than continuing in the tool window next to it.
	const uint32_t kwin = keyboardWindow();
	Instance* w = nullptr;
	if (const Grab* g = topGrabOf(kwin)) w = find(g->widget);
	if (!w) w = find(m_focusWidget);
	if (!w || !w->visible || !takesInput(w->id))
	{
		const auto sorted = widgetsByZ(m_instances, kwin, /*topFirst=*/true,
			[this](const Instance& inst) { return takesInput(inst.id) && !inst.tree.inWorld; });
		w = sorted.empty() ? nullptr : sorted.front();
	}
	if (!w) return false;

	// Depth first through the HIERARCHY, parents before their children — the
	// order the designer's tree shows, which is the order an author arranges
	// and the only one they can predict. Not the element vector: that is keyed
	// by id, so it is creation order, and re-parenting a row would leave the
	// tab order where the row used to be.
	const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);
	std::vector<int> order;
	const std::function<void(int)> walk = [&](int parent)
	{
		for (int child : w->tree.childrenOf(parent))
		{
			if (const HE::UIElement* e = w->tree.find(child))
				if (isFocusable(*w, *e, canvas)) order.push_back(child);
			walk(child);
		}
	};
	walk(0);

	// …and then whatever the author said instead. Tab Index is an override ON TOP
	// of the tree order, not a replacement for it: a positive index comes first
	// in ascending order, everything at 0 keeps the place the walk above gave
	// it, and a stable sort is the whole implementation — "keeps its place" is
	// exactly what stability means.
	//
	// A NEGATIVE index stays in this list on purpose. It is not on the route, but
	// Tab can still be pressed while standing on one (a click and the arrow keys
	// reach it), and the answer to that has to be "the next one along from HERE",
	// not "back to the top of the form". It is skipped when stepping, below.
	const auto key = [&](int id)
	{
		const HE::UIElement* e = w->tree.find(id);
		return (e && e->tabIndex > 0) ? e->tabIndex : (std::numeric_limits<int>::max)();
	};
	std::stable_sort(order.begin(), order.end(),
		[&](int a, int b){ return key(a) < key(b); });

	if (order.empty()) return false;

	// Where we are now. An element that is no longer focusable (hidden, or
	// scrolled out of its list) is not in the list, so Tab starts from the
	// beginning rather than from nowhere.
	int at = -1;
	for (int i = 0; i < static_cast<int>(order.size()); ++i)
		if (order[i] == w->focusedElem) { at = i; break; }

	const int n = static_cast<int>(order.size());
	// Wrapping is right here where it was wrong in the dropdown: a form is a
	// ring you cycle through, a list is a range you run along.
	//
	// One step per turn of the loop, skipping whatever is off the route, and at
	// most n of them: a form in which EVERY element is skipped has no route, and
	// the loop must say so rather than spin.
	const int step = backwards ? -1 : 1;
	int next = at < 0 ? (backwards ? n - 1 : 0) : ((at + step) % n + n) % n;
	// What is on the route, as opposed to what is merely focusable. A negative
	// Tab Index stays in the LIST all the same: Tab can be pressed while
	// standing on one, and the answer to that has to be "the next one along
	// from here" rather than "back to the top of the form".
	for (int guard = 0; guard < n; ++guard)
	{
		const HE::UIElement* e = w->tree.find(order[next]);
		if (!e || (e->tabIndex >= 0 && onKeyboardRoute(*e)))
			return setFocus(w->id, order[next]);
		next = (next + step) % n;
		if (next < 0) next += n;
	}
	return false;
}

int WidgetManager::scrollThumbAtPointer(Instance& w, float vpWidth, float vpHeight,
                                        float mouseX, float mouseY, float& grabDy) const
{
	const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
	int best = 0, bestDepth = -1;
	for (auto& ep : w.tree.elements)
	{
		HE::UIElement& e = *ep;
		if (!e.scrollOffsetPtr()) continue;
		if (!HE::uiElementEffectiveVisible(w.tree, e)) continue;
		if (!HE::uiElementEffectiveEnabled(w.tree, e)) continue;
		const HE::UIWidgetRect r = HE::uiElementRect(w.tree, e, &canvas);
		const HE::UIWidgetRect px = toPixelRect(r, canvas);
		HE::UIWidgetRect th;
		if (!HE::uiScrollThumbRect(e, px, th)) continue;
		if (mouseX < th.x || mouseX > th.x + th.w ||
		    mouseY < th.y || mouseY > th.y + th.h) continue;
		// Deepest wins, the same rule the wheel follows: a list inside a list
		// hands its bar to the one the pointer is actually in.
		const int depth = ancestorDepth(w.tree, e);
		if (depth > bestDepth) { bestDepth = depth; best = e.id; grabDy = mouseY - th.y; }
	}
	return best;
}

bool WidgetManager::processWheel(float vpWidth, float vpHeight,
                                 float mouseX, float mouseY, float wheel)
{
	if (wheel == 0.0f) return false;
	pointerPlace(vpWidth, vpHeight, mouseX, mouseY);
	syncLists();            // a list's rows decide how far it can scroll at all
	m_visualDirty = true;   // a scrolled box moves everything inside it
	// One notch moves this many canvas units — the same order as a text line,
	// so a list of buttons steps rather than jumps.
	constexpr float kUnitsPerNotch = 48.0f;

	// Topmost widget first, and within it the DEEPEST scroll box under the
	// cursor: a list inside a list scrolls the one the pointer is in.
	// Only the window the pointer is in — this is a gesture aimed at a place,
	// and a place is in exactly one window.
	const auto sorted = widgetsByZ(m_instances, m_pointerWindow, /*topFirst=*/true);

	for (Instance* wp : sorted)
	{
		Instance& w = *wp;
		// Same question the pointer asks: while a dialog is up, the list behind
		// it does not scroll either.
		if (!takesInput(w.id)) continue;
		const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
		HE::uiUpdateScrollExtents(w.tree);

		int   best = 0;
		int   bestDepth = -1;
		for (auto& ep : w.tree.elements)
		{
			HE::UIElement& e = *ep;
			// Whatever says it scrolls — a scroll box or a list view. Naming the
			// types here is how the wheel and the layout drift apart.
			if (!e.scrollOffsetPtr()) continue;
			if (!HE::uiElementEffectiveVisible(w.tree, e)) continue;
			if (!HE::uiElementEffectiveEnabled(w.tree, e)) continue;
			const HE::UIWidgetRect r = HE::uiElementRect(w.tree, e, &canvas);
			const float x0 = r.x * canvas.scaleX, y0 = r.y * canvas.scaleY;
			const float x1 = (r.x + r.w) * canvas.scaleX, y1 = (r.y + r.h) * canvas.scaleY;
			if (mouseX < x0 || mouseX > x1 || mouseY < y0 || mouseY > y1) continue;
			// Depth = how far down the tree, so the innermost box wins.
			const int depth = ancestorDepth(w.tree, e);
			if (depth > bestDepth) { bestDepth = depth; best = e.id; }
		}
		if (best != 0 && HE::uiScrollBy(w.tree, best, -wheel * kUnitsPerNotch))
		{
			// …and the notch leaves something behind. The box moves its 48 units
			// NOW — a wheel that only started a glide would feel like lag, and
			// every assertion about the offset in the same call would be wrong —
			// and on top of that it is pushed, which tick() spends over the next
			// tenth of a second. Notches add up, so a fast flick throws further
			// than three separate clicks do.
			constexpr float kFlingPerNotch = 200.0f;  // canvas units per second
			constexpr float kFlingMax      = 3000.0f;
			// Not while the bar is held: a hand on the thumb is an exact
			// instruction, and a glide underneath it would fight the hand.
			if (w.draggingScroll != best)
			{
				float& v = w.scrollVel[best];
				v = std::clamp(v - wheel * kFlingPerNotch, -kFlingMax, kFlingMax);
			}
			return true;
		}
	}
	return false;
}

void WidgetManager::extract(uint32_t windowId, float vpWidth, float vpHeight,
                            std::vector<UIRenderObject>& out)
{
	// Only the main window's size is remembered. The remembered pair answers
	// "where would a popup go" for calls that carry no viewport at all, and a
	// tool window that is 300 pixels wide must not be the answer the main
	// window's context menu is placed against.
	if (windowId == 0) { m_lastViewportW = vpWidth; m_lastViewportH = vpHeight; }
	// Every list's rows, for the size the view has NOW: a window that just grew
	// shows more rows in the frame it grew in, not in the one after it.
	syncLists();

	// Widgets sorted by zOrder (stable: creation order breaks ties).
	const auto sorted = widgetsByZ(m_instances, windowId, /*topFirst=*/false);

	// Which widget the scrim goes under: the LOWEST modal, so a dialog over a
	// dialog dims the world once rather than twice as dark. It is emitted by
	// this class and not by any element, because it belongs to no widget — it is
	// what everything else is behind. Which is also why pointerOverUI has to
	// answer for it by hand: there is no element there to be hit.
	// …and only a modal that is IN THIS WINDOW: grabs are window-modal, so a
	// dialog in a tool window must not dim the main window behind it.
	int lowestModal = 0;
	for (const Grab& g : m_grabs)
		if (g.kind == Grab::Kind::Modal)
		{
			const Instance* mw = find(g.widget);
			if (mw && mw->windowId != windowId) continue;
			lowestModal = g.widget;
			break;
		}

	for (Instance* wp : sorted)
	{
		// Appended immediately before the widget that asked for it, so whatever
		// was drawn earlier is behind the dim and the dialog is in front of it.
		if (lowestModal != 0 && wp->id == lowestModal)
		{
			UIRenderObject dim;
			dim.position = { 0.0f, 0.0f };
			dim.size     = { vpWidth, vpHeight };
			dim.color    = kModalScrim;
			out.push_back(dim);
		}
		Instance& w = *wp;
		// The widget's scale mode decides how the authored canvas meets this
		// viewport — and how many canvas units the screen is worth. Everything
		// below (layout, auto-size wrap column, the pixel conversion) has to go
		// through the SAME resolution, or the picture and the hit test drift.
		const HE::UIWidgetCanvas canvas = resolveCanvas(w.tree, w.windowId,vpWidth, vpHeight);
		const float sx = canvas.scaleX;
		const float sy = canvas.scaleY;

		// One layout pass for this widget this frame (UILayoutScope.h). Opened
		// after syncLists, the last thing that adds or moves elements; from here
		// on every id lookup and child index comes from its tables.
		HE::UILayoutScope layout(w.tree, &canvas);

		// Auto-sizing elements fit themselves BEFORE the rects are resolved, so a
		// text/font change made this frame (script, HorizonCode Set Property) is
		// already reflected in the layout below.
		HE::uiApplyAutoSize(w.tree, &canvas, m_fontScale);
		// Scroll boxes measure their content after auto-size (a text that grew
		// changes it) and before any rect is asked for.
		HE::uiUpdateScrollExtents(w.tree);
		// The last write to the tree this frame. From here the draw only reads,
		// so each rect, visibility and opacity is solved once and remembered —
		// mostly already by auto-size above, which is taken over as it is.
		layout.memoizeValues(/*reuseAutoSize=*/true);

		// Draw elements of this widget, painter-ordered by (layer, depth).
		struct Item { const HE::UIElement* e; int key; HE::UIWidgetRect r; };
		std::vector<Item> items;
		items.reserve(w.tree.elements.size());
		for (const auto& ep : w.tree.elements)
		{
			const HE::UIElement& e = *ep;
			if (!HE::uiElementEffectiveVisible(w.tree, e)) continue;
			items.push_back({ &e, elementSortKey(w.tree, e),
			                  HE::uiElementRect(w.tree, e, &canvas) });
		}
		std::stable_sort(items.begin(), items.end(),
			[](const Item& a, const Item& b){ return a.key < b.key; });

		// Does anything here have a state effect (UIElement::stateEffects)? Asked
		// once, so a widget without any never walks a parent chain for them.
		bool anyStateFx = false;
		for (const Item& it : items)
			for (const HE::UIStateEffect& fx : it.e->stateEffects)
				anyStateFx = anyStateFx || fx.active();

		// Transient interaction state. A function, because an element with a
		// hovered ANCESTOR needs that ancestor's state too (see below).
		const auto stateOf = [&](const HE::UIElement& e)
		{
			HE::UIElementRenderState st;
			st.hovered = (e.id == w.hoveredElem);
			st.pressed = (e.id == w.pressedElem && m_wasDown);
			st.focused = (e.id == w.focusedElem);
			st.editing = st.focused && m_focusEditing && m_focusWidget == w.id;
			st.dropTarget = (e.id == m_dropElem && m_dropWidget == w.id);
			st.dragging   = (m_dragActive && e.id == m_dragElem && m_dragWidget == w.id);
			st.time       = m_uiClock;
			// The reader's text size. One setting, read here, so no element
			// type has to know the setting exists.
			st.fontScale  = m_fontScale;
			// The blend, eased on the way out. Stored linear (see Instance::
			// Blend) so a hover that turns round halfway carries on from where
			// it is; shaped here, because a curve is how it should LOOK and the
			// renderers should only have to mix. Out Quad: quick off the mark
			// and gentle at the end, which is the one every desktop toolkit
			// uses for a state change.
			//
			// The ELEMENT decides whether it blends, not the presence of an
			// entry: the entry is made by the tick, and between the pointer
			// event and that tick there is a frame in which one does not exist
			// yet. Reading the bools there would put the jump back for exactly
			// one frame, which is the flicker at the start of every hover. No
			// entry therefore means the journey has not begun — 0 — and a
			// transition of 0 leaves the two at -1, where the render state
			// answers from the bools and nothing changes at all.
			if (e.transition > 0.0f)
			{
				const auto blendIt = w.blends.find(e.id);
				const Instance::Blend b =
					blendIt != w.blends.end() ? blendIt->second : Instance::Blend{};
				st.hoverT = HE::uiEaseApply(HE::UIEase::OutQuad, b.hover);
				st.pressT = HE::uiEaseApply(HE::UIEase::OutQuad, b.press);
				// Focus and disabled: on a journey while there is an entry,
				// otherwise what the tick last saw — not the bools, or the frame
				// between the change and the tick shows the far end (the same
				// flicker as above). Before the first tick nobody has looked.
				if (blendIt != w.blends.end())
				{
					st.focusT    = HE::uiEaseApply(HE::UIEase::OutQuad, b.focus);
					st.disabledT = HE::uiEaseApply(HE::UIEase::OutQuad, b.disabled);
				}
				else if (w.blendSeeded)
				{
					st.focusT = e.id == w.blendFocusElem ? 1.0f : 0.0f;
					if (e.stateEffects[static_cast<int>(HE::UIEffectState::Disabled)].active())
						st.disabledT = w.blendDisabled.count(e.id) ? 1.0f : 0.0f;
				}
			}
			return st;
		};

		for (const Item& it : items)
		{
			const HE::UIElement& e = *it.e;
			HE::UIElementRenderState st = stateOf(e);

			// What the ancestors' state effects come to: a button that grows on
			// hover takes its label with it. Nearest ancestor first; the guard
			// bounds a chain a hand-edited file could have made cyclic.
			if (anyStateFx)
			{
				int guard = 0;
				const HE::UIElement* cur = &e;
				while (cur->parentId != 0 && guard++ < static_cast<int>(w.tree.elements.size()) + 1)
				{
					const HE::UIElement* p = w.tree.find(cur->parentId);
					if (!p) break;
					st.inherited = st.inherited.then(HE::uiStateEffectXform(
						w.tree, *p, HE::uiElementRect(w.tree, *p, &canvas), canvas, stateOf(*p)));
					cur = p;
				}
			}

			const auto matIt = w.materials.find(e.id);
			const HE::UUID matId = matIt != w.materials.end() ? matIt->second : HE::UUID{};

			// The element's quads: shadow, own render, surface style, opacity, clip
			// and rotation — the one producer the designer canvas draws through too.
			HE::UIEmitted em;
			if (!HE::uiEmitElement(w.tree, e, it.r, canvas, st, matId, out, &em)) continue;
			// Focus ring around the element the keyboard or gamepad is on — or
			// around the FRAME that says it is the control (UIElement::focusFrame) —
			// and the drop zone, in a colour of its own. Both are the manager's to
			// draw, since no widget type should have to know they exist; the ring
			// itself is shared with the designer's state preview (uiEmitRing).
			if (st.focused && m_focusWidget == w.id)
				HE::uiEmitRing(w.tree, HE::uiFocusRingTarget(w.tree, e), canvas,
				               HE::kUIFocusRingColour, out);
			if (st.dropTarget)
				HE::uiEmitRing(w.tree, e, canvas, HE::kUIDropRingColour, out);
		}
	}

	// ── The two things that are drawn OVER everything ────────────────────────
	// An open dropdown and a tooltip both hang outside the element they belong
	// to, and both have to be on top of every widget rather than of their own.
	// That makes them the manager's to draw, exactly like the scrim and the
	// focus ring — appended after the loop, so they land last.
	// Both follow the widget they belong to into ITS window — an open combo
	// drawn over the main window while its list lives in a tool window is a
	// list that cannot be clicked, because the pointer scan looks in the other
	// one.
	{
		Instance* ddOwner = nullptr;
		if (openDropdown(&ddOwner) && (!ddOwner || ddOwner->windowId == windowId))
			drawOpenDropdown(vpWidth, vpHeight, out);
	}
	// The menu bar is above the widgets and below the tooltip: it belongs to the
	// application rather than to any page, and a tooltip still explains it. It
	// stays on the MAIN window — on a Mac there is exactly one bar anyway, and a
	// drawn strip in every tool window is what nobody asked for.
	if (windowId == 0)
		drawMenuBar(vpWidth, vpHeight, out);
	{
		const Instance* tw = m_tooltipWidget != 0 ? find(m_tooltipWidget) : nullptr;
		// A tooltip on the menu bar has no widget (id 0) and belongs to window 0.
		const uint32_t tipWindow = tw ? tw->windowId : 0u;
		if (tipWindow == windowId) drawTooltip(vpWidth, vpHeight, out);
	}
}

// ── Which window a widget hangs in ───────────────────────────────────────────
void WidgetManager::setWidgetWindow(int widgetId, uint32_t windowId)
{
	Instance* w = find(widgetId);
	if (!w)
	{
		HE_LOG_WARN(Widget, "setWidgetWindow(%d): no such widget", widgetId);
		return;
	}
	if (w->windowId == windowId) return;
	// It is leaving, so everything the OLD window still believes about it goes
	// with it: a grab it holds there would keep that window modal forever, and
	// a focus or hover left behind points at a widget that is no longer drawn.
	releaseGrabsOf(widgetId);
	if (m_focusWidget == widgetId) { m_focusWidget = 0; m_focusEditing = false; }
	if (m_tooltipWidget == widgetId)
	{
		m_tooltipWidget = m_tooltipElem = 0;
		m_tooltipHeld = 0.0f; m_tooltipUp = false;
	}
	if (m_dropWidget == widgetId) m_dropWidget = m_dropElem = 0;
	if (m_dragOverWidget == widgetId) m_dragOverWidget = m_dragOverElem = 0;
	if (m_dragWidget == widgetId)
	{
		m_dragWidget = m_dragElem = 0;
		m_dragArmed = m_dragActive = m_dragAteClick = m_dragReported = false;
	}
	w->hoveredElem = w->pressedElem = 0;
	w->windowId = windowId;
	m_visualDirty = true;
}

uint32_t WidgetManager::widgetWindow(int widgetId) const
{
	const Instance* w = find(widgetId);
	return w ? w->windowId : 0u;
}

int WidgetManager::destroyWidgetsOfWindow(uint32_t windowId)
{
	// Ids first: destroyWidget fires Destruct, which is user graph code and may
	// create or destroy widgets — iterating m_instances across that is how the
	// vector moves out from under the loop.
	std::vector<int> ids;
	for (const Instance& w : m_instances)
		if (w.windowId == windowId) ids.push_back(w.id);
	for (const int id : ids) destroyWidget(id);
	return static_cast<int>(ids.size());
}

// The strip and, when one is open, its menu. Every rectangle comes from the same
// four functions the pointer asks, so a title cannot be drawn in one place and
// clicked in another.
void WidgetManager::drawMenuBar(float vpWidth, float vpHeight,
                                std::vector<UIRenderObject>& out)
{
	(void)vpHeight;
	if (m_menuBar.empty() || m_menuNative) return;

	const glm::vec4 barColor  { 0.13f, 0.13f, 0.15f, 1.0f };
	const glm::vec4 textColor { 0.90f, 0.90f, 0.92f, 1.0f };
	const glm::vec4 hotColor  { 0.30f, 0.45f, 0.75f, 1.0f };

	// The same bundle menuTitleRect, menuPopupRect and the two hit tests read.
	const MenuMetrics mm = menuMetricsFor(m_fontScale);

	UIRenderObject bar;
	bar.position = { 0.0f, 0.0f };
	bar.size     = { vpWidth, mm.barH };
	bar.color    = barColor;
	out.push_back(bar);

	for (std::size_t i = 0; i < m_menuBar.size(); ++i)
	{
		float tx = 0.0f, tw = 0.0f;
		if (!menuTitleRect(i, tx, tw)) continue;
		if (static_cast<int>(i) == m_menuOpen)
		{
			UIRenderObject hl;
			hl.position = { tx, 0.0f };
			hl.size     = { tw, mm.barH };
			hl.color    = hotColor;
			out.push_back(hl);
		}
		HE::UITextLayout opts;
		opts.alignH = 1;   // centred in its title box
		opts.alignV = 1;
		HE::emitUITextGlyphs(HE::sharedUIFont(), 0, m_menuBar[i].label,
		                     { tx, 0.0f }, { tw, mm.barH }, mm.fontPx,
		                     textColor, 0, opts, out);
	}

	float px = 0.0f, py = 0.0f, pw = 0.0f, ph = 0.0f;
	if (!menuPopupRect(px, py, pw, ph)) return;
	const HE::AppMenu& m = m_menuBar[static_cast<std::size_t>(m_menuOpen)];

	UIRenderObject card;
	card.position = { px, py };
	card.size     = { pw, ph };
	card.color    = { 0.16f, 0.16f, 0.18f, 0.98f };
	card.cornerRadius = glm::vec4(4.0f);
	card.borderWidth  = 1.0f;
	card.borderColor  = { 0.0f, 0.0f, 0.0f, 0.55f };
	out.push_back(card);

	float row = py;
	for (std::size_t i = 0; i < m.items.size(); ++i)
	{
		const HE::AppMenuItem& it = m.items[i];
		const float hgt = it.separator ? mm.sepH : mm.itemH;
		if (it.separator)
		{
			UIRenderObject line;
			line.position = { px + mm.itemPad * 0.5f, row + hgt * 0.5f };
			line.size     = { pw - mm.itemPad, 1.0f };
			line.color    = { 1.0f, 1.0f, 1.0f, 0.18f };
			out.push_back(line);
		}
		else
		{
			if (static_cast<int>(i) == m_menuHover)
			{
				UIRenderObject hl;
				hl.position = { px, row };
				hl.size     = { pw, hgt };
				hl.color    = hotColor;
				out.push_back(hl);
			}
			// A row that cannot be chosen is drawn dimmer, and that is the whole
			// of it: the mark, the label and the chord all fade together, so
			// there is one thing to read rather than a grey word beside a bright
			// tick.
			const glm::vec4 rowColor =
				it.enabled ? textColor
				           : glm::vec4(textColor.r, textColor.g, textColor.b, 0.38f);
			if (it.checked)
			{
				// A filled square, not a tick: the shipped font has no check
				// glyph — the same reason the title bar's buttons say "X" — and
				// this is the mark UICheckBox already draws, so a menu and a
				// checkbox saying the same thing look alike. It sits in the left
				// padding, which is why the label does not move: a bar whose
				// entries shifted sideways the first time one of them was
				// ticked would be a bar that never stands still.
				const float mk = std::min(8.0f, hgt * 0.34f);
				UIRenderObject tick;
				tick.position = { px + (mm.itemPad - mk) * 0.5f, row + (hgt - mk) * 0.5f };
				tick.size     = { mk, mk };
				tick.color    = rowColor;
				tick.cornerRadius = glm::vec4(2.0f);
				out.push_back(tick);
			}
			HE::UITextLayout opts;
			opts.alignV = 1;
			HE::emitUITextGlyphs(HE::sharedUIFont(), 0, it.label,
			                     { px + mm.itemPad, row }, { pw - 2.0f * mm.itemPad, hgt },
			                     mm.fontPx, rowColor, 0, opts, out);
			// The chord against the right edge, dimmer than the label: it says
			// what this row ALSO answers to, and a reader looking for the entry
			// is looking at the words on the left.
			const std::string chord = menuChordText(it);
			if (!chord.empty())
			{
				HE::UITextLayout ropts;
				ropts.alignH = 2;   // right, in the same box the label got
				ropts.alignV = 1;
				HE::emitUITextGlyphs(HE::sharedUIFont(), 0, chord,
				                     { px + mm.itemPad, row }, { pw - 2.0f * mm.itemPad, hgt },
				                     mm.fontPx,
				                     { rowColor.r, rowColor.g, rowColor.b, rowColor.a * 0.55f },
				                     0, ropts, out);
			}
		}
		row += hgt;
	}
}

// The list a ComboBox drops down. Its rows come from `comboListRect`, the same
// arithmetic the pointer uses to decide which one it is over — one source, or
// the picture and the click disagree by exactly one row and nobody can say why.
void WidgetManager::drawOpenDropdown(float vpWidth, float vpHeight,
                                     std::vector<UIRenderObject>& out)
{
	if (m_grabs.empty() || m_grabs.back().kind != Grab::Kind::Dropdown) return;
	const Grab g = m_grabs.back();
	Instance* w = find(g.widget);
	auto* cb = w ? HE::uiCast<HE::UIComboBox>(w->tree.find(g.elem)) : nullptr;
	if (!w || !cb || cb->options.empty()) return;

	const HE::UIWidgetCanvas canvas = resolveCanvas(w->tree, w->windowId,vpWidth, vpHeight);
	const HE::UIWidgetRect r = comboListRect(w->tree, *cb, &canvas);
	const float sx = canvas.scaleX, sy = canvas.scaleY;
	float eus = 1.0f, evs = 1.0f;
	HE::uiElementUnitScale(w->tree, *cb, eus, evs, &canvas);

	const float x = r.x * sx, y = r.y * sy, wid = r.w * sx, hei = r.h * sy;
	const float rowH = hei / static_cast<float>(cb->options.size());

	// How round the card may be — NOT simply as round as the box. See
	// UIComboBox::listRadius: a corner deeper than half a row is a corner eating
	// a row, and the first and last entries lose their outer half to it.
	const float rad = HE::UIComboBox::listRadius(
		cb->maxCornerRadius() * (sy * evs), rowH, hei);
	// …and the inset follows that rounding, so no label crosses the curve.
	const float pad = HE::UIComboBox::contentInset(rad, rowH);

	UIRenderObject bg;
	bg.position = { x, y };
	bg.size     = { wid, hei };
	bg.color    = cb->backColor;
	bg.cornerRadius = glm::vec4(rad);
	bg.borderWidth  = std::max(1.0f, cb->borderWidth * sy * evs);
	bg.borderColor  = cb->borderWidth > 0.0f ? cb->borderColor
	                                         : glm::vec4(0.0f, 0.0f, 0.0f, 0.5f);
	out.push_back(bg);

	const std::size_t last = cb->options.size() - 1;
	for (std::size_t i = 0; i < cb->options.size(); ++i)
	{
		const float ry = y + rowH * static_cast<float>(i);
		const bool  hot = static_cast<int>(i) == cb->hoverIndex;
		const bool  sel = static_cast<int>(i) == cb->selectedIndex;
		if (hot || sel)
		{
			UIRenderObject row;
			row.position = { x, ry };
			row.size     = { wid, rowH };
			// The first and last rows take the CARD'S corners, each on its own
			// side — that is what the four-radius vocabulary is for. A row
			// rounded uniformly (or not at all) either pokes out of the card at
			// the top and bottom or leaves a square shoulder inside a round one.
			row.cornerRadius = glm::vec4(i == 0    ? rad : 0.0f,
			                             i == 0    ? rad : 0.0f,
			                             i == last ? rad : 0.0f,
			                             i == last ? rad : 0.0f);
			// The one under the pointer is the brighter of the two: it is where
			// the click would go, and that is the more useful thing to see.
			row.color    = hot ? cb->highlightColor
			                   : glm::vec4(glm::vec3(cb->highlightColor), 0.45f);
			out.push_back(row);
		}
		HE::UITextLayout opts;
		opts.alignV = 1;   // centred in its row
		// A Context Menu has no Align H of its own; its rows go by Text Align.
		opts.alignH = std::clamp(cb->textAlign >= 0 ? cb->textAlign : cb->alignH, 0, 2);
		HE::emitUITextGlyphs(HE::sharedUIFont(), 0, cb->options[i],
		                     { x + pad, ry }, { wid - 2.0f * pad, rowH },
		                     cb->fontSize * sy * evs * m_fontScale, cb->textColor,
		                     0, opts, out);
	}
}

// What the element under the pointer says about itself, after the wait. Placed
// beside the pointer and pushed back inside the screen — a hint that runs off
// the edge is the one case where it was needed most.
void WidgetManager::drawTooltip(float vpWidth, float vpHeight,
                                std::vector<UIRenderObject>& out)
{
	if (!m_tooltipUp || m_tooltipElem == 0) return;
	const Instance* w = find(m_tooltipWidget);
	const HE::UIElement* e = w ? w->tree.find(m_tooltipElem) : nullptr;
	if (!e || e->tooltip.empty()) return;
	// A tooltip belongs to something you can still see and still use.
	if (!HE::uiElementEffectiveVisible(w->tree, *e)) return;

	// The reader's text size applies here too, and it costs nothing: the card is
	// measured from the words, so it grows with them by itself.
	const float kFontPx = 14.0f * m_fontScale;
	constexpr float kPad = 6.0f;
	const glm::vec2 text = HE::measureUIText(HE::sharedUIFont(), e->tooltip, kFontPx,
	                                         0.0f, HE::UITextLayout{});
	const float bw = text.x + 2.0f * kPad;
	const float bh = text.y + 2.0f * kPad;
	// Below and to the right of the pointer, which is where it does not sit
	// under the cursor itself; flipped when that would leave the screen.
	float bx = m_pointerX + 14.0f;
	float by = m_pointerY + 18.0f;
	if (bx + bw > vpWidth)  bx = std::max(0.0f, m_pointerX - bw - 6.0f);
	if (by + bh > vpHeight) by = std::max(0.0f, m_pointerY - bh - 6.0f);

	UIRenderObject bg;
	bg.position = { bx, by };
	bg.size     = { bw, bh };
	bg.color    = { 0.08f, 0.08f, 0.10f, 0.96f };
	bg.cornerRadius = glm::vec4(4.0f);
	bg.borderWidth  = 1.0f;
	bg.borderColor  = { 0.45f, 0.45f, 0.52f, 0.9f };
	out.push_back(bg);

	HE::UITextLayout opts;
	opts.alignV = 1;
	HE::emitUITextGlyphs(HE::sharedUIFont(), 0, e->tooltip,
	                     { bx + kPad, by }, { bw - 2.0f * kPad, bh },
	                     kFontPx, glm::vec4(0.95f, 0.95f, 0.97f, 1.0f), 0, opts, out);
}
