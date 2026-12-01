#include "PyScriptBackend.h"
#include <Scripting/PythonPluginAbi.h>
#include <Types/TypeRegistry.h>
#include <functional>
#include <cstdint>
#include <cstring>   // strlen — the engine-enum key prefix
#include <cctype>    // tolower — a handle view's method name
#include <Diagnostics/Log.h>

// This file is the whole of the HorizonPython plugin, and the plugin is only
// built when CPython was found (see HE_Python/CMakeLists.txt). There is no
// "built without Python" branch here any more: that case is now "the plugin is
// not on disk", which ScriptContext handles by running Lua-only. One answer to
// the question instead of two that had to agree.

#include "HorizonScene/ScriptApi.h"
#include "HorizonScene/EngineApi.h"      // HE::api registry (registry-driven groups)
#include "HorizonScene/ScriptContext.h"  // ScriptContext::hostQuitHandler (app.quit)
#define PY_SSIZE_T_CLEAN
// Most Windows Python installs (incl. python.org's) ship release-only libs — no
// python3xx_d.lib. Debug builds define _DEBUG, which makes Python.h demand the
// debug-only refcount-tracking symbols (Py_REF_DEBUG) and fail to link. Hide
// _DEBUG from Python.h only; the rest of this TU still builds as Debug.
#ifdef _DEBUG
#define HE_PY_UNDEF_DEBUG
#undef _DEBUG
#endif
#include <Python.h>
#ifdef HE_PY_UNDEF_DEBUG
#define _DEBUG
#undef HE_PY_UNDEF_DEBUG
#endif
#include <algorithm>
#include <limits>
#include <string>
#include <vector>

// The interpreter is a process singleton driven from the main thread. A single
// active backend feeds the module functions the current world/physics through
// these file-statics (set by the backend; the `horizon` C functions read them).
namespace {
HorizonWorld*   g_world   = nullptr;
PhysicsWorld*   g_physics = nullptr;
ContentManager* g_content = nullptr;

// THE one place in this backend that builds a Ctx. Every Python call goes
// through it, because the alternative is what this file used to do: each call
// site assembled its own from the three file-statics above, and everything else
// — audio, the entity host, the HorizonCode runtime — silently stayed null. The
// HE::api rows reading those then returned their neutral default, so
// horizon.audio.* was a no-op in every Python script ever written. One builder
// means the next row added to HE::api works from Python on the day it lands.
//
// The services are NOT file-statics here: this plugin has no channel through
// which the host could hand it any (IScriptBackend carries the world/physics/
// content pointers, nothing else). They are read from the engine module
// instead, which is the same set the Lua side gets — see ScriptContext.
HE::api::Ctx apiCtx()
{
	const ScriptContext::HostServices& hs = ScriptContext::hostServices();
	// Assigned member by member rather than built as an aggregate: Ctx grows,
	// and a positional list silently mis-assigns when a field is inserted.
	HE::api::Ctx c{};
	c.world    = g_world;
	c.physics  = g_physics;
	c.content  = g_content;
	c.audio    = hs.audio;
	c.entities = hs.entities;
	c.runtime  = hs.runtime;
	// `self` stays 0, and that is the answer, not an omission: a Python script
	// is not a HorizonCode instance, so there is no object id to name. The rows
	// that ask (entity.self, entity.selfObject) correctly report "no object".
	c.self          = 0;
	c.createObject  = hs.createObject;
	c.destroyObject = hs.destroyObject;
	c.antiCheat     = hs.antiCheat;
	c.net           = hs.net;
	c.requestQuit   = ScriptContext::hostQuitHandler();
	return c;
}

// ── horizon.* native functions (thin shims over ScriptApi) ──────────────────
PyObject* py_log(PyObject*, PyObject* args)
{
	const char* msg = nullptr;
	if (!PyArg_ParseTuple(args, "s", &msg)) return nullptr;
	ScriptApi::log(msg);
	Py_RETURN_NONE;
}
PyObject* py_getName(PyObject*, PyObject* args)
{
	long id; if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	return PyUnicode_FromString(ScriptApi::getName(*g_world, (uint32_t)id).c_str());
}
PyObject* py_getVec(PyObject* args, glm::vec3 (*fn)(HorizonWorld&, uint32_t))
{
	long id; if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	const glm::vec3 v = fn(*g_world, (uint32_t)id);
	return Py_BuildValue("(fff)", v.x, v.y, v.z);
}
PyObject* py_setVec(PyObject* args, void (*fn)(HorizonWorld&, uint32_t, const glm::vec3&))
{
	long id; float x, y, z;
	if (!PyArg_ParseTuple(args, "lfff", &id, &x, &y, &z)) return nullptr;
	fn(*g_world, (uint32_t)id, {x, y, z});
	Py_RETURN_NONE;
}
// The transform WRITES take the HE::api route instead, which turns a write on an
// entity with a body or a character into a teleport. Straight to ScriptApi the
// physics step overwrote the transform in the same frame, so horizon.setPosition
// and horizon.setRotation were silent no-ops on exactly the entities a script
// moves most — a Python respawn never arrived. Same signature to the script; the
// Ctx comes from the shared builder, so it is the one _engineCall uses.
PyObject* py_setVecApi(PyObject* args, void (*fn)(HE::api::Ctx&, uint32_t, const glm::vec3&))
{
	long id; float x, y, z;
	if (!PyArg_ParseTuple(args, "lfff", &id, &x, &y, &z)) return nullptr;
	HE::api::Ctx c = apiCtx();
	fn(c, (uint32_t)id, {x, y, z});
	Py_RETURN_NONE;
}
PyObject* py_getPosition(PyObject*, PyObject* a) { return py_getVec(a, ScriptApi::getPosition); }
PyObject* py_setPosition(PyObject*, PyObject* a) { return py_setVecApi(a, HE::api::transform::setPosition); }
PyObject* py_getRotation(PyObject*, PyObject* a) { return py_getVec(a, ScriptApi::getRotation); }
PyObject* py_setRotation(PyObject*, PyObject* a) { return py_setVecApi(a, HE::api::transform::setRotation); }
PyObject* py_getScale(PyObject*, PyObject* a)    { return py_getVec(a, ScriptApi::getScale); }
PyObject* py_setScale(PyObject*, PyObject* a)    { return py_setVec(a, ScriptApi::setScale); }

PyObject* py_spawn(PyObject*, PyObject* args)
{
	long parent; const char* name = "Entity";
	if (!PyArg_ParseTuple(args, "l|s", &parent, &name)) return nullptr;
	return PyLong_FromUnsignedLong(ScriptApi::spawn(*g_world, (uint32_t)parent, name));
}
PyObject* py_destroy(PyObject*, PyObject* args)
{
	long id; if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	ScriptApi::destroy(*g_world, (uint32_t)id);
	Py_RETURN_NONE;
}
PyObject* py_raycast(PyObject*, PyObject* args)
{
	float ox, oy, oz, dx, dy, dz, maxd = 1000.0f;
	if (!PyArg_ParseTuple(args, "ffffff|f", &ox, &oy, &oz, &dx, &dy, &dz, &maxd)) return nullptr;
	const auto hit = ScriptApi::raycast(g_physics, {ox, oy, oz}, {dx, dy, dz}, maxd);
	if (!hit.hit) Py_RETURN_NONE;
	return Py_BuildValue("{s:k,s:f,s:f,s:f,s:f,s:f,s:f,s:f}",
		"entity", (unsigned long)hit.entityId,
		"x", hit.point.x, "y", hit.point.y, "z", hit.point.z,
		"nx", hit.normal.x, "ny", hit.normal.y, "nz", hit.normal.z,
		"distance", hit.distance);
}
PyObject* py_setVelocity(PyObject*, PyObject* args)
{
	long id; float vx, vy, vz;
	if (!PyArg_ParseTuple(args, "lfff", &id, &vx, &vy, &vz)) return nullptr;
	ScriptApi::setVelocity(g_physics, (uint32_t)id, {vx, vy, vz});
	Py_RETURN_NONE;
}
PyObject* py_isGrounded(PyObject*, PyObject* args)
{
	long id; if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	if (ScriptApi::isGrounded(g_physics, (uint32_t)id)) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}
// setMaterialParam(entity, name, x [, y, z, w]) — 1..4 components; missing → 0.
PyObject* py_setMaterialParam(PyObject*, PyObject* args)
{
	long id; const char* name = nullptr; float x = 0, y = 0, z = 0, w = 0;
	if (!PyArg_ParseTuple(args, "lsf|fff", &id, &name, &x, &y, &z, &w)) return nullptr;
	const bool ok = ScriptApi::setMaterialParam(*g_world, g_content, (uint32_t)id, name, {x, y, z, w});
	if (ok) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}
// getMaterialParam(entity, name) -> (x, y, z, w)
PyObject* py_getMaterialParam(PyObject*, PyObject* args)
{
	long id; const char* name = nullptr;
	if (!PyArg_ParseTuple(args, "ls", &id, &name)) return nullptr;
	const glm::vec4 v = ScriptApi::getMaterialParam(*g_world, g_content, (uint32_t)id, name);
	return Py_BuildValue("(ffff)", v.x, v.y, v.z, v.w);
}

// ── In-game UI ────────────────────────────────────────────────────────────────
PyObject* py_setUIText(PyObject*, PyObject* args)
{
	long id; const char* text = nullptr;
	if (!PyArg_ParseTuple(args, "ls", &id, &text)) return nullptr;
	ScriptApi::setUIText(*g_world, (uint32_t)id, text);
	Py_RETURN_NONE;
}
PyObject* py_getUIText(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	return PyUnicode_FromString(ScriptApi::getUIText(*g_world, (uint32_t)id).c_str());
}
PyObject* py_setUIColor(PyObject*, PyObject* args)
{
	long id; float r = 0, g = 0, b = 0, a = 1.0f;
	if (!PyArg_ParseTuple(args, "lfff|f", &id, &r, &g, &b, &a)) return nullptr;
	ScriptApi::setUIColor(*g_world, (uint32_t)id, {r, g, b, a});
	Py_RETURN_NONE;
}
PyObject* py_getUIColor(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	const glm::vec4 c = ScriptApi::getUIColor(*g_world, (uint32_t)id);
	return Py_BuildValue("(ffff)", c.r, c.g, c.b, c.a);
}
PyObject* py_setUIVisible(PyObject*, PyObject* args)
{
	long id; int vis = 1;
	if (!PyArg_ParseTuple(args, "lp", &id, &vis)) return nullptr;
	ScriptApi::setUIVisible(*g_world, (uint32_t)id, vis != 0);
	Py_RETURN_NONE;
}
PyObject* py_isUIVisible(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	if (ScriptApi::isUIVisible(*g_world, (uint32_t)id)) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}
PyObject* py_setUIPosition(PyObject*, PyObject* args)
{
	long id; float x = 0, y = 0;
	if (!PyArg_ParseTuple(args, "lff", &id, &x, &y)) return nullptr;
	ScriptApi::setUIPosition(*g_world, (uint32_t)id, {x, y});
	Py_RETURN_NONE;
}
PyObject* py_getUIPosition(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	const glm::vec2 v = ScriptApi::getUIPosition(*g_world, (uint32_t)id);
	return Py_BuildValue("(ff)", v.x, v.y);
}
PyObject* py_setUISize(PyObject*, PyObject* args)
{
	long id; float w = 0, h = 0;
	if (!PyArg_ParseTuple(args, "lff", &id, &w, &h)) return nullptr;
	ScriptApi::setUISize(*g_world, (uint32_t)id, {w, h});
	Py_RETURN_NONE;
}
PyObject* py_getUISize(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	const glm::vec2 v = ScriptApi::getUISize(*g_world, (uint32_t)id);
	return Py_BuildValue("(ff)", v.x, v.y);
}
PyObject* py_setUIMaterialParam(PyObject*, PyObject* args)
{
	long id; const char* name = nullptr; float x = 0, y = 0, z = 0, w = 0;
	if (!PyArg_ParseTuple(args, "lsf|fff", &id, &name, &x, &y, &z, &w)) return nullptr;
	const bool ok = ScriptApi::setUIMaterialParam(*g_world, g_content, (uint32_t)id, name, {x, y, z, w});
	if (ok) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}

// ── Live widgets + cursor ─────────────────────────────────────────────────────
PyObject* py_createWidget(PyObject*, PyObject* args)
{
	const char* path = nullptr;
	if (!PyArg_ParseTuple(args, "s", &path)) return nullptr;
	return PyLong_FromLong(ScriptApi::createWidget(*g_world, g_content, path));
}
PyObject* py_destroyWidget(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	ScriptApi::destroyWidget(*g_world, (int)id);
	Py_RETURN_NONE;
}
PyObject* py_showWidget(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	ScriptApi::showWidget(*g_world, (int)id);
	Py_RETURN_NONE;
}
PyObject* py_hideWidget(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	ScriptApi::hideWidget(*g_world, (int)id);
	Py_RETURN_NONE;
}
PyObject* py_setWidgetZOrder(PyObject*, PyObject* args)
{
	long id, z;
	if (!PyArg_ParseTuple(args, "ll", &id, &z)) return nullptr;
	ScriptApi::setWidgetZOrder(*g_world, (int)id, (int)z);
	Py_RETURN_NONE;
}
PyObject* py_isWidgetVisible(PyObject*, PyObject* args)
{
	long id;
	if (!PyArg_ParseTuple(args, "l", &id)) return nullptr;
	if (ScriptApi::isWidgetVisible(*g_world, (int)id)) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}
PyObject* py_callWidgetFunction(PyObject*, PyObject* args)
{
	long id; const char* name = nullptr;
	if (!PyArg_ParseTuple(args, "ls", &id, &name)) return nullptr;
	if (ScriptApi::callWidgetFunction(*g_world, (int)id, name)) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}
PyObject* py_showCursor(PyObject*, PyObject*)
{
	ScriptApi::setCursorVisible(true);
	Py_RETURN_NONE;
}
PyObject* py_hideCursor(PyObject*, PyObject*)
{
	ScriptApi::setCursorVisible(false);
	Py_RETURN_NONE;
}

// ── Registry-driven engine API (HE::api) ────────────────────────────────────
// A single generic dispatcher marshals HorizonCode Values by pin type, so a whole
// group of engine functions is exposed by iterating the registry — no per-function
// C shim. Args after the id are read per the entry's param types (a vec2 = 2
// numbers, a Color = 4 — the same spread as the hand-written bindings); results
// spread the same way (1 → scalar, more → tuple). A Python bootstrap (built from
// the registry) wraps each entry as horizon.<group>.<fn>. WHICH namespaces arrive
// here is decided by HE::api::isScriptGroup, not by this file — it started as math
// only and has grown since; read that list, not this comment, for the current
// surface (Lua and Python MUST expose the identical set).
// The FLAT gameplay functions above keep their ergonomic hand-written shims.
// Routing them through here instead would change their script-visible arity (a
// packed vec3 spreads as 4 numbers on this path), i.e. it breaks existing user
// scripts — a migration, not a cleanup, deliberately deferred:
// docs/rework-2026-07-deferrals.md §1.
// ── Struct values on the Python boundary ─────────────────────────────────────
// A struct crosses as a plain dict: named fields plus "__type" = the definition
// asset's path (what horizon.structs.<Name>() constructors emit). Field
// encodings inside the dict: Vec2 = [x, y], Color = [r, g, b, a], Transform =
// {"pos": [x,y,z], "rot": [...], "scl": [...]}, arrays = lists, nested structs
// = nested dicts. Missing fields keep the definition default; unknown keys are
// ignored. Depth-capped against self-referencing dicts. Mirrors the Lua
// boundary exactly (luaToStructValue) — the two MUST stay in sync.
HorizonCode::Value pyObjToStructValue(PyObject* o, int depth);
PyObject* pyStructValueToDict(const HorizonCode::Value& v, int depth);

glm::vec3 pyToVec3(PyObject* o, const glm::vec3& def)
{
	glm::vec3 r = def;
	if (o && PySequence_Check(o))
		for (int i = 0; i < 3 && i < (int)PySequence_Size(o); ++i)
		{
			PyObject* it = PySequence_GetItem(o, i);
			if (it && PyNumber_Check(it)) r[i] = (float)PyFloat_AsDouble(it);
			Py_XDECREF(it);
		}
	return r;
}
PyObject* pyVec3List(const glm::vec3& v)
{
	PyObject* l = PyList_New(3);
	PyList_SetItem(l, 0, PyFloat_FromDouble(v.x));
	PyList_SetItem(l, 1, PyFloat_FromDouble(v.y));
	PyList_SetItem(l, 2, PyFloat_FromDouble(v.z));
	return l;
}

// One field value as ONE Python object (inside the dict nothing spreads).
PyObject* pyFieldValueToObj(const HorizonCode::Value& v, int depth)
{
	using P = HorizonCode::PinType;
	// A MAP crosses as a plain dict: Python dicts are INSERTION-ORDERED by the
	// language, so the map's order survives exactly, with no sidecar of the kind
	// the Lua boundary needs.
	if (v.kind() == HorizonCode::ContainerKind::Map)
	{
		PyObject* d = PyDict_New();
		const size_t n = std::min(v.keys.size(), v.items.size());
		for (size_t i = 0; i < n; ++i)
		{
			HorizonCode::Value key = v.keys[i];
			key.isArray = false; key.container = HorizonCode::ContainerKind::None;
			HorizonCode::Value val = v.items[i];
			val.isArray = false; val.container = HorizonCode::ContainerKind::None;
			PyObject* k = pyFieldValueToObj(key, depth + 1);
			PyObject* x = pyFieldValueToObj(val, depth + 1);
			PyDict_SetItem(d, k, x);
			Py_XDECREF(k); Py_XDECREF(x);
		}
		return d;
	}
	// Array AND Set: an ordered list. A `set` would lose the order the container
	// exists to keep — the declared type says which it is, and a list coming
	// back into a set is de-duplicated there.
	if (v.isArray)
	{
		PyObject* l = PyList_New((Py_ssize_t)v.items.size());
		for (size_t i = 0; i < v.items.size(); ++i)
		{
			HorizonCode::Value item = v.items[i];
			item.isArray = false;
			item.container = HorizonCode::ContainerKind::None;
			PyList_SetItem(l, (Py_ssize_t)i, pyFieldValueToObj(item, depth + 1));
		}
		return l;
	}
	switch (v.type)
	{
	case P::Bool:   return PyBool_FromLong(v.b);
	case P::Double: return PyFloat_FromDouble(v.d);
	case P::Int:
	case P::Enum:   return PyLong_FromLong(v.i);
	case P::String: return PyUnicode_FromString(v.s.c_str());
	case P::Vec2:
	{
		PyObject* l = PyList_New(2);
		PyList_SetItem(l, 0, PyFloat_FromDouble(v.v2.x));
		PyList_SetItem(l, 1, PyFloat_FromDouble(v.v2.y));
		return l;
	}
	case P::Vec3:
	{
		PyObject* l = PyList_New(3);
		PyList_SetItem(l, 0, PyFloat_FromDouble(v.v3.x));
		PyList_SetItem(l, 1, PyFloat_FromDouble(v.v3.y));
		PyList_SetItem(l, 2, PyFloat_FromDouble(v.v3.z));
		return l;
	}
	case P::Vec4:
	{
		PyObject* l = PyList_New(4);
		PyList_SetItem(l, 0, PyFloat_FromDouble(v.v4.x));
		PyList_SetItem(l, 1, PyFloat_FromDouble(v.v4.y));
		PyList_SetItem(l, 2, PyFloat_FromDouble(v.v4.z));
		PyList_SetItem(l, 3, PyFloat_FromDouble(v.v4.w));
		return l;
	}
	case P::Color:
	{
		PyObject* l = PyList_New(4);
		PyList_SetItem(l, 0, PyFloat_FromDouble(v.col.x));
		PyList_SetItem(l, 1, PyFloat_FromDouble(v.col.y));
		PyList_SetItem(l, 2, PyFloat_FromDouble(v.col.z));
		PyList_SetItem(l, 3, PyFloat_FromDouble(v.col.w));
		return l;
	}
	case P::Transform:
	{
		PyObject* d = PyDict_New();
		PyObject* o;
		o = pyVec3List(v.tpos); PyDict_SetItemString(d, "pos", o); Py_DECREF(o);
		o = pyVec3List(v.trot); PyDict_SetItemString(d, "rot", o); Py_DECREF(o);
		o = pyVec3List(v.tscl); PyDict_SetItemString(d, "scl", o); Py_DECREF(o);
		return d;
	}
	case P::Struct: return pyStructValueToDict(v, depth + 1);
	case P::Float:
	default:        return PyFloat_FromDouble(v.f);
	}
}

PyObject* pyStructValueToDict(const HorizonCode::Value& v, int depth)
{
	HE::StructDef def;
	if (depth > 16 || !HE::TypeRegistry::instance().getStruct(v.typeName, def))
		Py_RETURN_NONE;
	PyObject* d = PyDict_New();
	PyObject* t = PyUnicode_FromString(v.typeName.c_str());
	PyDict_SetItemString(d, "__type", t); Py_DECREF(t);
	for (size_t i = 0; i < def.fields.size(); ++i)
	{
		PyObject* fv = i < v.items.size() ? pyFieldValueToObj(v.items[i], depth)
		                                  : pyFieldValueToObj(HorizonCode::Value{}, depth);
		PyDict_SetItemString(d, def.fields[i].name.c_str(), fv);
		Py_DECREF(fv);
	}
	return d;
}

// One field value from ONE Python object (borrowed reference).
HorizonCode::Value pyObjToFieldValue(PyObject* o, const HE::StructField& f, int depth)
{
	using P = HorizonCode::PinType; using V = HorizonCode::Value;
	using CK = HorizonCode::ContainerKind;
	// A SCALAR view of the field, for decoding one element or one key.
	auto scalarField = [&f](P t, const std::string& tn)
	{
		HE::StructField e = f;
		e.isArray = false; e.container = CK::None;
		e.type = t; e.typeName = tn;
		return e;
	};
	if (f.kind() == CK::Map)
	{
		V map; map.isArray = true; map.container = CK::Map;
		map.type = f.type; map.typeName = f.typeName;
		map.keyType = f.keyType; map.keyTypeName = f.keyTypeName;
		if (o && PyDict_Check(o) && depth <= 16)
		{
			// PyDict_Next walks in INSERTION order, which is the map's order —
			// so the round trip through Python is exact, not merely
			// content-preserving.
			const HE::StructField kf = scalarField(f.keyType, f.keyTypeName);
			const HE::StructField vf = scalarField(f.type, f.typeName);
			PyObject *k = nullptr, *x = nullptr;
			Py_ssize_t pos = 0;
			while (PyDict_Next(o, &pos, &k, &x))
			{
				V key = pyObjToFieldValue(k, kf, depth + 1);
				bool dup = false;
				for (const V& have : map.keys)
					if (HorizonCode::scalarValueEquals(have, key, f.keyType)) { dup = true; break; }
				if (dup) continue;   // two Python keys collapsing onto one engine key
				map.keys.push_back(std::move(key));
				map.items.push_back(pyObjToFieldValue(x, vf, depth + 1));
			}
		}
		return map;
	}
	if (f.isArray)
	{
		V arr; arr.isArray = true; arr.container = f.kind();
		arr.type = f.type; arr.typeName = f.typeName;
		if (o && PySequence_Check(o) && !PyUnicode_Check(o) && depth <= 16)
		{
			const HE::StructField elem = scalarField(f.type, f.typeName);
			const Py_ssize_t n = PySequence_Size(o);
			for (Py_ssize_t i = 0; i < n; ++i)
			{
				PyObject* it = PySequence_GetItem(o, i);
				V item = pyObjToFieldValue(it, elem, depth + 1);
				Py_XDECREF(it);
				if (arr.container == CK::Set)
				{
					// A list from a script may repeat; a set keeps the FIRST
					// occurrence, exactly like Set Add.
					bool dup = false;
					for (const V& have : arr.items)
						if (HorizonCode::scalarValueEquals(have, item, f.type)) { dup = true; break; }
					if (dup) continue;
				}
				arr.items.push_back(std::move(item));
			}
		}
		return arr;
	}
	switch (f.type)
	{
	case P::Bool:   return V::ofBool(o && PyObject_IsTrue(o));
	case P::Double:
	{
		const double d2 = o && PyNumber_Check(o) ? PyFloat_AsDouble(o) : 0.0;
		PyErr_Clear();
		return V::ofDouble(d2);
	}
	case P::Int:    { const int i2 = o ? (int)PyLong_AsLong(o) : 0; PyErr_Clear(); return V::ofInt(i2); }
	case P::Enum:
	{
		V v; v.type = P::Enum; v.typeName = f.typeName;
		v.i = o ? (int)PyLong_AsLong(o) : 0;
		PyErr_Clear();
		return v;
	}
	case P::String:
	{
		const char* s2 = o && PyUnicode_Check(o) ? PyUnicode_AsUTF8(o) : nullptr;
		return V::ofString(s2 ? s2 : "");
	}
	case P::Vec2:
	{
		glm::vec2 r{ 0.0f };
		if (o && PySequence_Check(o))
			for (int i = 0; i < 2 && i < (int)PySequence_Size(o); ++i)
			{
				PyObject* it = PySequence_GetItem(o, i);
				if (it && PyNumber_Check(it)) r[i] = (float)PyFloat_AsDouble(it);
				Py_XDECREF(it);
			}
		return V::ofVec2(r);
	}
	case P::Vec3:
	{
		glm::vec3 r{ 0.0f };
		if (o && PySequence_Check(o))
			for (int i = 0; i < 3 && i < (int)PySequence_Size(o); ++i)
			{
				PyObject* it = PySequence_GetItem(o, i);
				if (it && PyNumber_Check(it)) r[i] = (float)PyFloat_AsDouble(it);
				Py_XDECREF(it);
			}
		return V::ofVec3(r);
	}
	case P::Vec4:
	{
		glm::vec4 r{ 0.0f };
		if (o && PySequence_Check(o))
			for (int i = 0; i < 4 && i < (int)PySequence_Size(o); ++i)
			{
				PyObject* it = PySequence_GetItem(o, i);
				if (it && PyNumber_Check(it)) r[i] = (float)PyFloat_AsDouble(it);
				Py_XDECREF(it);
			}
		return V::ofVec4(r);
	}
	case P::Color:
	{
		glm::vec4 r{ 0.0f, 0.0f, 0.0f, 1.0f };
		if (o && PySequence_Check(o))
			for (int i = 0; i < 4 && i < (int)PySequence_Size(o); ++i)
			{
				PyObject* it = PySequence_GetItem(o, i);
				if (it && PyNumber_Check(it)) r[i] = (float)PyFloat_AsDouble(it);
				Py_XDECREF(it);
			}
		return V::ofColor(r);
	}
	case P::Transform:
	{
		glm::vec3 p2{ 0.0f }, rot{ 0.0f }, scl{ 1.0f };
		if (o && PyDict_Check(o))
		{
			p2  = pyToVec3(PyDict_GetItemString(o, "pos"), p2);
			rot = pyToVec3(PyDict_GetItemString(o, "rot"), rot);
			scl = pyToVec3(PyDict_GetItemString(o, "scl"), scl);
		}
		return V::ofTransform(p2, rot, scl);
	}
	case P::Struct: return pyObjToStructValue(o, depth + 1);
	case P::Float:
	default:
	{
		const float f2 = o && PyNumber_Check(o) ? (float)PyFloat_AsDouble(o) : 0.0f;
		PyErr_Clear();
		return V::ofFloat(f2);
	}
	}
}

HorizonCode::Value pyObjToStructValue(PyObject* o, int depth)
{
	using P = HorizonCode::PinType;
	HorizonCode::Value v; v.type = P::Struct;
	if (depth > 16 || !o || !PyDict_Check(o)) return v;
	PyObject* t = PyDict_GetItemString(o, "__type");   // borrowed
	if (t && PyUnicode_Check(t)) v.typeName = PyUnicode_AsUTF8(t);
	HE::StructDef def;
	if (!HE::TypeRegistry::instance().getStruct(v.typeName, def)) return v;
	v = HE::TypeRegistry::instance().makeDefaultValue(v.typeName);
	for (size_t i = 0; i < def.fields.size(); ++i)
	{
		PyObject* fv = PyDict_GetItemString(o, def.fields[i].name.c_str()); // borrowed
		if (fv && i < v.items.size())
			v.items[i] = pyObjToFieldValue(fv, def.fields[i], depth);
	}
	return v;
}

HorizonCode::Value pyReadValue(PyObject* args, Py_ssize_t& idx, HorizonCode::PinType t)
{
	using P = HorizonCode::PinType; using V = HorizonCode::Value;
	auto num = [&](){ PyObject* o = PyTuple_GetItem(args, idx++); return o ? (float)PyFloat_AsDouble(o) : 0.0f; };
	switch (t)
	{
	case P::Bool:   { PyObject* o = PyTuple_GetItem(args, idx++); return V::ofBool(o && PyObject_IsTrue(o)); }
	// time.time() and friends are Python floats, i.e. doubles — keep them whole.
	case P::Double: { PyObject* o = PyTuple_GetItem(args, idx++); return V::ofDouble(o ? PyFloat_AsDouble(o) : 0.0); }
	case P::Int:    { PyObject* o = PyTuple_GetItem(args, idx++); return V::ofInt(o ? (int)PyLong_AsLong(o) : 0); }
	case P::Enum:   { PyObject* o = PyTuple_GetItem(args, idx++); return V::ofInt(o ? (int)PyLong_AsLong(o) : 0); }
	case P::String: { PyObject* o = PyTuple_GetItem(args, idx++); const char* s = o ? PyUnicode_AsUTF8(o) : nullptr; return V::ofString(s ? s : ""); }
	case P::Vec2:   { float x = num(), y = num(); return V::ofVec2({ x, y }); }
	case P::Color:  { float r = num(), g = num(), b = num(), a = num(); return V::ofColor({ r, g, b, a }); }
	// Three numbers for a Vec3, four for a Vec4 — a vec3 parameter used to be a
	// Color and therefore demanded a fourth number that meant nothing.
	case P::Vec3:   { float x = num(), y = num(), z = num(); return V::ofVec3({ x, y, z }); }
	case P::Vec4:   { float x = num(), y = num(), z = num(), w = num(); return V::ofVec4({ x, y, z, w }); }
	case P::Ref:    { PyObject* o = PyTuple_GetItem(args, idx++); return V::ofRef(o ? (uint32_t)PyLong_AsUnsignedLong(o) : 0u); }
	case P::Struct: { PyObject* o = PyTuple_GetItem(args, idx++); return pyObjToStructValue(o, 0); }
	case P::Float:
	default:        return V::ofFloat(num());
	}
}

// Append a Value's Python representation(s) to `out` (a list), spreading vecs.
void pyAppendValue(PyObject* out, const HorizonCode::Value& v, HorizonCode::PinType t)
{
	using P = HorizonCode::PinType;
	auto add = [&](PyObject* o){ PyList_Append(out, o); Py_XDECREF(o); };
	switch (t)
	{
	case P::Bool:   add(PyBool_FromLong(v.b)); break;
	case P::Double: add(PyFloat_FromDouble(v.d)); break;
	case P::Int:    add(PyLong_FromLong(v.i)); break;
	case P::String: add(PyUnicode_FromString(v.s.c_str())); break;
	case P::Vec2:   add(PyFloat_FromDouble(v.v2.x)); add(PyFloat_FromDouble(v.v2.y)); break;
	case P::Color:  add(PyFloat_FromDouble(v.col.x)); add(PyFloat_FromDouble(v.col.y));
	                add(PyFloat_FromDouble(v.col.z)); add(PyFloat_FromDouble(v.col.w)); break;
	case P::Vec3:   add(PyFloat_FromDouble(v.v3.x)); add(PyFloat_FromDouble(v.v3.y));
	                add(PyFloat_FromDouble(v.v3.z)); break;
	case P::Vec4:   add(PyFloat_FromDouble(v.v4.x)); add(PyFloat_FromDouble(v.v4.y));
	                add(PyFloat_FromDouble(v.v4.z)); add(PyFloat_FromDouble(v.v4.w)); break;
	case P::Ref:    add(PyLong_FromUnsignedLong(v.ref)); break;
	case P::Enum:   add(PyLong_FromLong(v.i)); break;
	case P::Struct: add(pyStructValueToDict(v, 0)); break;
	case P::Float:
	default:        add(PyFloat_FromDouble(v.f)); break;
	}
}

// _engineCall(id, *args) → scalar | tuple | None. The Python bootstrap wraps this.
PyObject* py_engineCall(PyObject*, PyObject* args)
{
	const Py_ssize_t n = PyTuple_Size(args);
	if (n < 1) { PyErr_SetString(PyExc_TypeError, "_engineCall(id, ...) needs an id"); return nullptr; }
	PyObject* idObj = PyTuple_GetItem(args, 0);
	const char* id = idObj ? PyUnicode_AsUTF8(idObj) : nullptr;
	const HE::api::ApiFn* fn = id ? HE::api::find(id) : nullptr;
	if (!fn)
	{
		const std::string hint = HE::api::replacementHint(id ? id : "");
		PyErr_Format(PyExc_KeyError, "unknown engine function '%s'%s%s%s", id ? id : "?",
		             hint.empty() ? "" : " (", hint.c_str(), hint.empty() ? "" : ")");
		return nullptr;
	}

	HE::api::Ctx c = apiCtx();
	std::vector<HorizonCode::Value> in; in.reserve(fn->params.size());
	Py_ssize_t idx = 1;                                   // arg 0 is the id
	for (const auto& p : fn->params) in.push_back(pyReadValue(args, idx, p.type));
	if (PyErr_Occurred()) return nullptr;

	const std::vector<HorizonCode::Value> res = fn->invoke(c, in);
	PyObject* out = PyList_New(0);
	for (size_t i = 0; i < fn->results.size(); ++i)
	{
		if (fn->results[i].isArray)
		{
			// A LIST result (physics.raycastAll, pollJointBroken, water.pollImmersion…) is ONE
			// Python list, whatever the element type. pyAppendValue goes by the declared TYPE
			// alone, so without this a list of ints came back as the number 0 and the row was
			// unusable from Python. A row that returned nothing for a list result is [].
			HorizonCode::Value list = i < res.size() ? res[i] : HorizonCode::Value{};
			list.isArray = true;
			PyObject* l = pyFieldValueToObj(list, 0);
			PyList_Append(out, l);
			Py_XDECREF(l);
		}
		else
			pyAppendValue(out, i < res.size() ? res[i] : HorizonCode::Value{}, fn->results[i].type);
	}
	const Py_ssize_t outN = PyList_Size(out);
	if (outN == 0) { Py_DECREF(out); Py_RETURN_NONE; }
	if (outN == 1) { PyObject* only = PyList_GetItem(out, 0); Py_INCREF(only); Py_DECREF(out); return only; }
	PyObject* tup = PyList_AsTuple(out); Py_DECREF(out); return tup;
}

// ── The three rows the registry dispatcher cannot express (plan §7.2) ────────
// _engineCall reads exactly the row's declared parameters, which is right for
// every other row and wrong for a remote call: its arguments are whatever the
// CALLED function takes, and the registry has no pin for them. So these three
// read their tail variadically and infer each type from the Python value —
// there is no declared pin to read it from.
//
// bool is checked BEFORE int, because in Python a bool IS an int and checking
// the other way round would turn every True into 1.
HorizonCode::Value pyGuessValue(PyObject* o, int depth);

std::vector<HorizonCode::Value> pyVarargs(PyObject* args, Py_ssize_t from)
{
	std::vector<HorizonCode::Value> out;
	const Py_ssize_t n = PyTuple_Size(args);
	for (Py_ssize_t i = from; i < n; ++i)
		out.push_back(pyGuessValue(PyTuple_GetItem(args, i), 0));
	return out;
}

HorizonCode::Value pyGuessValue(PyObject* o, int depth)
{
	using P = HorizonCode::PinType;
	using V = HorizonCode::Value;
	if (!o || depth > 8) return V{};
	if (PyBool_Check(o))    return V::ofBool(o == Py_True);
	if (PyLong_Check(o))    return V::ofInt((int)PyLong_AsLong(o));
	if (PyFloat_Check(o))   return V::ofFloat((float)PyFloat_AsDouble(o));
	if (PyUnicode_Check(o))
	{
		const char* str = PyUnicode_AsUTF8(o);
		return V::ofString(str ? str : "");
	}
	if (PyDict_Check(o))
	{
		// A dict is a MAP, in insertion order — Python keeps it, which is the
		// whole reason a map survives this boundary unsorted.
		V map;
		map.isArray   = true;
		map.container = HorizonCode::ContainerKind::Map;
		PyObject *k = nullptr, *v = nullptr;
		Py_ssize_t pos = 0;
		while (PyDict_Next(o, &pos, &k, &v))
		{
			V key = pyGuessValue(k, depth + 1);
			map.keyType = key.type;
			map.keys.push_back(std::move(key));
			map.items.push_back(pyGuessValue(v, depth + 1));
		}
		if (!map.items.empty()) map.type = map.items.front().type;
		return map;
	}
	if (PyList_Check(o) || PyTuple_Check(o))
	{
		V arr;
		arr.isArray   = true;
		arr.container = HorizonCode::ContainerKind::Array;
		const Py_ssize_t n = PySequence_Size(o);
		for (Py_ssize_t i = 0; i < n; ++i)
		{
			PyObject* item = PySequence_GetItem(o, i);
			arr.items.push_back(pyGuessValue(item, depth + 1));
			Py_XDECREF(item);
		}
		// An EMPTY sequence has no element to read a type off; Float is the
		// engine's default wherever a type is missing.
		arr.type = arr.items.empty() ? P::Float : arr.items.front().type;
		return arr;
	}
	return V{};
}

PyObject* py_netCallServer(PyObject*, PyObject* args)
{
	const Py_ssize_t n = PyTuple_Size(args);
	if (n < 2) { PyErr_SetString(PyExc_TypeError,
		"call_server(entity, name, *args)"); return nullptr; }
	const long entity = PyLong_AsLong(PyTuple_GetItem(args, 0));
	const char* fn    = PyUnicode_AsUTF8(PyTuple_GetItem(args, 1));
	if (PyErr_Occurred() || !fn) return nullptr;
	HE::api::Ctx c = apiCtx();
	const bool ok = HE::api::net::callServer(c, (int)entity, fn, pyVarargs(args, 2));
	return PyBool_FromLong(ok ? 1 : 0);
}

PyObject* py_netCallClient(PyObject*, PyObject* args)
{
	const Py_ssize_t n = PyTuple_Size(args);
	if (n < 3) { PyErr_SetString(PyExc_TypeError,
		"call_client(player, entity, name, *args)"); return nullptr; }
	const long player = PyLong_AsLong(PyTuple_GetItem(args, 0));
	const long entity = PyLong_AsLong(PyTuple_GetItem(args, 1));
	const char* fn    = PyUnicode_AsUTF8(PyTuple_GetItem(args, 2));
	if (PyErr_Occurred() || !fn) return nullptr;
	HE::api::Ctx c = apiCtx();
	const bool ok = HE::api::net::callClient(c, (int)player, (int)entity, fn,
	                                         pyVarargs(args, 3));
	return PyBool_FromLong(ok ? 1 : 0);
}

PyObject* py_netCallAllClients(PyObject*, PyObject* args)
{
	const Py_ssize_t n = PyTuple_Size(args);
	if (n < 2) { PyErr_SetString(PyExc_TypeError,
		"call_all_clients(entity, name, *args)"); return nullptr; }
	const long entity = PyLong_AsLong(PyTuple_GetItem(args, 0));
	const char* fn    = PyUnicode_AsUTF8(PyTuple_GetItem(args, 1));
	if (PyErr_Occurred() || !fn) return nullptr;
	HE::api::Ctx c = apiCtx();
	const bool ok = HE::api::net::callAllClients(c, (int)entity, fn, pyVarargs(args, 2));
	return PyBool_FromLong(ok ? 1 : 0);
}

PyMethodDef kHorizonMethods[] = {
	{"log",         py_log,         METH_VARARGS, "log(message)"},
	{"_netCallServer",     py_netCallServer,     METH_VARARGS,
	 "_netCallServer(entity, name, *args) -> bool"},
	{"_netCallClient",     py_netCallClient,     METH_VARARGS,
	 "_netCallClient(player, entity, name, *args) -> bool"},
	{"_netCallAllClients", py_netCallAllClients, METH_VARARGS,
	 "_netCallAllClients(entity, name, *args) -> bool"},
	{"_engineCall", py_engineCall,  METH_VARARGS, "_engineCall(id, *args) — dispatch through the HE::api registry"},
	{"getName",     py_getName,     METH_VARARGS, "getName(entity) -> str"},
	{"getPosition", py_getPosition, METH_VARARGS, "getPosition(entity) -> (x,y,z)"},
	{"setPosition", py_setPosition, METH_VARARGS, "setPosition(entity, x, y, z)"},
	{"getRotation", py_getRotation, METH_VARARGS, "getRotation(entity) -> (x,y,z)"},
	{"setRotation", py_setRotation, METH_VARARGS, "setRotation(entity, x, y, z)"},
	{"getScale",    py_getScale,    METH_VARARGS, "getScale(entity) -> (x,y,z)"},
	{"setScale",    py_setScale,    METH_VARARGS, "setScale(entity, x, y, z)"},
	{"spawn",       py_spawn,       METH_VARARGS, "spawn(parent, name) -> entity"},
	{"destroy",     py_destroy,     METH_VARARGS, "destroy(entity)"},
	{"raycast",     py_raycast,     METH_VARARGS, "raycast(ox,oy,oz,dx,dy,dz,maxDist) -> dict|None"},
	{"setVelocity", py_setVelocity, METH_VARARGS, "setVelocity(entity, vx, vy, vz)"},
	{"isGrounded",  py_isGrounded,  METH_VARARGS, "isGrounded(entity) -> bool"},
	{"setMaterialParam", py_setMaterialParam, METH_VARARGS, "setMaterialParam(entity, name, x[,y,z,w]) -> bool"},
	{"getMaterialParam", py_getMaterialParam, METH_VARARGS, "getMaterialParam(entity, name) -> (x,y,z,w)"},
	{"setUIText",     py_setUIText,     METH_VARARGS, "setUIText(entity, text)"},
	{"getUIText",     py_getUIText,     METH_VARARGS, "getUIText(entity) -> str"},
	{"setUIColor",    py_setUIColor,    METH_VARARGS, "setUIColor(entity, r, g, b[, a])"},
	{"getUIColor",    py_getUIColor,    METH_VARARGS, "getUIColor(entity) -> (r,g,b,a)"},
	{"setUIVisible",  py_setUIVisible,  METH_VARARGS, "setUIVisible(entity, visible)"},
	{"isUIVisible",   py_isUIVisible,   METH_VARARGS, "isUIVisible(entity) -> bool"},
	{"setUIPosition", py_setUIPosition, METH_VARARGS, "setUIPosition(entity, x, y)"},
	{"getUIPosition", py_getUIPosition, METH_VARARGS, "getUIPosition(entity) -> (x,y)"},
	{"setUISize",     py_setUISize,     METH_VARARGS, "setUISize(entity, w, h)"},
	{"getUISize",     py_getUISize,     METH_VARARGS, "getUISize(entity) -> (w,h)"},
	{"setUIMaterialParam", py_setUIMaterialParam, METH_VARARGS, "setUIMaterialParam(entity, name, x[,y,z,w]) -> bool"},
	{"createWidget",       py_createWidget,       METH_VARARGS, "createWidget(assetPath) -> widgetId"},
	{"destroyWidget",      py_destroyWidget,      METH_VARARGS, "destroyWidget(widgetId)"},
	{"showWidget",         py_showWidget,         METH_VARARGS, "showWidget(widgetId)"},
	{"hideWidget",         py_hideWidget,         METH_VARARGS, "hideWidget(widgetId)"},
	{"setWidgetZOrder",    py_setWidgetZOrder,    METH_VARARGS, "setWidgetZOrder(widgetId, z)"},
	{"isWidgetVisible",    py_isWidgetVisible,    METH_VARARGS, "isWidgetVisible(widgetId) -> bool"},
	{"callWidgetFunction", py_callWidgetFunction, METH_VARARGS, "callWidgetFunction(widgetId, name) -> bool"},
	{"showCursor",         py_showCursor,         METH_NOARGS,  "showCursor() — release the mouse for UI"},
	{"hideCursor",         py_hideCursor,         METH_NOARGS,  "hideCursor() — capture the mouse for look"},
	{nullptr, nullptr, 0, nullptr}
};
PyModuleDef kHorizonModule = {
	PyModuleDef_HEAD_INIT, "horizon", "HorizonEngine gameplay API", -1, kHorizonMethods,
	nullptr, nullptr, nullptr, nullptr
};
PyObject* PyInit_horizon() { return PyModule_Create(&kHorizonModule); }

// Build horizon.<group>.<fn> wrappers from the registry (each forwards to
// _engineCall). Run once, after the horizon module exists. Registry-driven:
// adding an entry to a registered group exposes it here for free.
void bootstrapEngineApiGroups()
{
	std::string src = "import horizon, types\n";
	std::string lastGroup;
	for (const HE::api::ApiFn& fn : HE::api::registry())
	{
		const std::string id = fn.id;
		const auto dot = id.find('.');
		if (dot == std::string::npos) continue;       // only namespaced ("math.clamp")
		const std::string group = id.substr(0, dot), name = id.substr(dot + 1);
		// Registry-driven groups exposed as horizon.<group>.<fn> — one shared list
		// (HE::api::isScriptGroup) so Python and Lua expose the same surface.
		if (!HE::api::isScriptGroup(group)) continue;
		if (group != lastGroup)
		{
			src += "if not isinstance(getattr(horizon, '" + group + "', None), types.SimpleNamespace):\n"
			       "    horizon." + group + " = types.SimpleNamespace()\n";
			lastGroup = group;
		}
		src += "horizon." + group + "." + name +
		       " = lambda *a, _id='" + id + "': horizon._engineCall(_id, *a)\n";
	}
	// AFTER the loop, so these replace the generated lambdas: a remote call's
	// arguments are whatever the called function takes, and the row-derived
	// lambda would hand the registry only the two the row declares. The rows
	// still exist and still work — a graph uses them — but from Python the
	// variadic form is the only one worth having.
	// The public engine API (Thema 360): `import Engine`, spelled like C++ —
	// Engine.Rendering.DLSS.Upscaling.setMode(...). Every level is a real module
	// in sys.modules, so `import Engine` and `from Engine.Rendering import DLSS`
	// both work. Engine enums (key "engine:<path>.<Name>")
	// land at Engine.<path>.<Name>.<Entry>.
	src += "import sys\n"
	       "if 'Engine' not in sys.modules:\n"
	       "    sys.modules['Engine'] = types.ModuleType('Engine')\n"
	       "_he_engine = sys.modules['Engine']\n"
	       "def _he_path(path):\n"
	       "    node, full = _he_engine, 'Engine'\n"
	       "    for seg in path.split('.'):\n"
	       "        full += '.' + seg\n"
	       "        nxt = getattr(node, seg, None)\n"
	       "        if nxt is None:\n"
	       "            nxt = types.ModuleType(full)\n"
	       "            setattr(node, seg, nxt)\n"
	       "            sys.modules[full] = nxt\n"
	       "        node = nxt\n"
	       "    return node\n";
	// Handles: Engine.Entity is an int (it passes wherever an id does) with the
	// handle's methods. Its own submodule's rows are methods; every other
	// submodule whose rows take the entity first is a view, as in C++:
	// e.transform().forward() == Engine.World.Transform.forward(e).
	// Engine.Vec3: what the public API hands out and takes for a Vec3 pin. A
	// sequence of three, so v[2] and x, y, z = v work too.
	src += "class Vec3:\n"
	       "    __slots__ = ('x', 'y', 'z')\n"
	       "    def __init__(self, x=0.0, y=0.0, z=0.0): self.x, self.y, self.z = float(x), float(y), float(z)\n"
	       "    def __iter__(self): return iter((self.x, self.y, self.z))\n"
	       "    def __len__(self): return 3\n"
	       "    def __getitem__(self, i): return (self.x, self.y, self.z)[i]\n"
	       "    def __add__(self, o): return Vec3(self.x + o[0], self.y + o[1], self.z + o[2])\n"
	       "    def __sub__(self, o): return Vec3(self.x - o[0], self.y - o[1], self.z - o[2])\n"
	       "    def __mul__(self, k):\n"
	       "        if isinstance(k, (int, float)): return Vec3(self.x * k, self.y * k, self.z * k)\n"
	       "        return Vec3(self.x * k[0], self.y * k[1], self.z * k[2])\n"
	       "    __rmul__ = __mul__\n"
	       "    def __truediv__(self, k): return Vec3(self.x / k, self.y / k, self.z / k)\n"
	       "    def __neg__(self): return Vec3(-self.x, -self.y, -self.z)\n"
	       "    def __eq__(self, o): return tuple(self) == tuple(o)\n"
	       "    def __repr__(self): return 'Vec3(%g, %g, %g)' % (self.x, self.y, self.z)\n"
	       "    def length(self): return (self.x * self.x + self.y * self.y + self.z * self.z) ** 0.5\n"
	       "    def dot(self, o): return self.x * o[0] + self.y * o[1] + self.z * o[2]\n"
	       "    def cross(self, o): return Vec3(self.y * o[2] - self.z * o[1], self.z * o[0] - self.x * o[2], self.x * o[1] - self.y * o[0])\n"
	       "    def normalized(self):\n"
	       "        l = self.length()\n"
	       "        return self / l if l else Vec3()\n"
	       "_he_engine.Vec3 = Vec3\n"
	       "def _he_flat(a):\n"
	       "    out = []\n"
	       "    for v in a:\n"
	       "        if isinstance(v, Vec3): out.extend((v.x, v.y, v.z))\n"
	       "        else: out.append(v)\n"
	       "    return out\n";
	src += "class _HeView:\n"
	       "    def __init__(self, owner, module):\n"
	       "        self._owner, self._module = owner, module\n"
	       "    def __getattr__(self, name):\n"
	       "        f = getattr(self._module, name)\n"
	       "        return lambda *a: f(self._owner, *a)\n"
	       "def _he_handle(name):\n"
	       "    cls = type(name, (int,), {'__repr__': lambda self: '%s(%d)' % (name, int(self))})\n"
	       "    setattr(_he_engine, name, cls)\n"
	       "    return cls\n";
	for (const HE::api::EngineHandle& h : HE::api::engineHandles())
		src += std::string("_he_handle('") + h.name + "')\n";
	std::vector<std::string> views;
	for (const HE::api::ApiFn& fn : HE::api::registry())
	{
		if (!HE::api::isEngineApiId(fn.id)) continue;
		const std::string id = fn.id;
		const auto dot = id.rfind('.');
		if (dot == std::string::npos) continue;
		const std::string path = id.substr(0, dot), name = id.substr(dot + 1);
		// A single handle result comes back as its object.
		const bool wrap = fn.results.size() == 1 && fn.results[0].handle && *fn.results[0].handle;
		const bool vec3 = fn.results.size() == 1 && !fn.results[0].isArray &&
		                  fn.results[0].type == HorizonCode::PinType::Vec3;
		const std::string callExpr = "horizon._engineCall(_id, *_he_flat(a))";
		src += "setattr(_he_path('" + path + "'), '" + name + "', lambda *a, _id='" + id + "': " +
		       (wrap   ? "_he_engine." + std::string(fn.results[0].handle) + "(" + callExpr + ")"
		        : vec3 ? "Vec3(*" + callExpr + ")"
		               : callExpr) + ")\n";
		if (fn.params.empty() || !fn.params[0].handle || !*fn.params[0].handle) continue;
		const HE::api::EngineHandle* h = nullptr;
		for (const HE::api::EngineHandle& e : HE::api::engineHandles())
			if (std::string(e.name) == fn.params[0].handle) h = &e;
		if (!h) continue;
		const std::string cls = std::string("_he_engine.") + h->name;
		if (path == h->ownPath)
			src += "setattr(" + cls + ", '" + name + "', lambda self, *a, _p='" + path + "', _n='" + name +
			       "': getattr(_he_path(_p), _n)(self, *a))\n";
		else if (std::find(views.begin(), views.end(), h->name + std::string(":") + path) == views.end())
		{
			views.push_back(h->name + std::string(":") + path);
			std::string method = path.substr(path.rfind('.') + 1);
			method[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(method[0])));
			src += "setattr(" + cls + ", '" + method + "', lambda self, _p='" + path +
			       "': _HeView(self, _he_path(_p)))\n";
		}
	}
	for (const auto& d : HE::TypeRegistry::instance().enums())
	{
		if (!HE::TypeRegistry::isBuiltin(d.assetPath)) continue;
		const std::string key = d.assetPath.substr(std::strlen(HE::kBuiltinTypePrefix));
		if (key.find('.') == std::string::npos) continue;   // a pre-360 engine enum: horizon.enums only
		src += "_he_path('" + key + "').__dict__.update({";
		for (const auto& e : d.entries) src += "'" + e.name + "': " + std::to_string(e.value) + ", ";
		src += "})\n";
	}
	src += "horizon.net.callServer = lambda e, n, *a: horizon._netCallServer(e, n, *a)\n"
	       "horizon.net.callClient = lambda p, e, n, *a: horizon._netCallClient(p, e, n, *a)\n"
	       "horizon.net.callAllClients = lambda e, n, *a: horizon._netCallAllClients(e, n, *a)\n";
	PyRun_SimpleString(src.c_str());
	PyErr_Clear();
}

// horizon.enums.<Name>.<Entry> constants + horizon.structs.<Name>() constructors,
// generated from the TypeRegistry (complete by now: editor = project open, game
// = the pak's type index). Constructors return the boundary-dict form documented
// at pyObjToStructValue. Runs on every backend construction — the registry may
// have changed with the project — and simply reassigns the namespaces.
void bootstrapUserTypes()
{
	auto& reg = HE::TypeRegistry::instance();
	auto pyStr = [](const std::string& in) {
		std::string out = "\"";
		for (char c : in)
		{
			if (c == '\\' || c == '\"') { out += '\\'; out += c; }
			else if (c == '\n') out += "\\n";
			else out += c;
		}
		out += "\"";
		return out;
	};
	std::function<std::string(const HorizonCode::Value&)> lit =
		[&](const HorizonCode::Value& v) -> std::string {
		using P = HorizonCode::PinType;
		// A MAP is a dict literal, in the AUTHORED key order — Python keeps it.
		if (v.kind() == HorizonCode::ContainerKind::Map)
		{
			const size_t n = std::min(v.keys.size(), v.items.size());
			if (n == 0) return "{}";
			auto scalar = [](HorizonCode::Value x)
			{ x.isArray = false; x.container = HorizonCode::ContainerKind::None; return x; };
			std::string t = "{";
			for (size_t i = 0; i < n; ++i)
			{
				if (i) t += ",";
				t += lit(scalar(v.keys[i])) + ":" + lit(scalar(v.items[i]));
			}
			return t + "}";
		}
		if (v.isArray)
		{
			// The authored slots (see the Lua twin in ScriptContext.cpp — the
			// two generators MUST agree on what a fresh struct looks like).
			// A Set is a LIST here too: `set` would drop the order.
			if (v.items.empty()) return "[]";
			std::string t = "[";
			for (size_t i = 0; i < v.items.size(); ++i)
			{
				if (i) t += ",";
				HorizonCode::Value item = v.items[i];
				item.isArray = false;
				item.container = HorizonCode::ContainerKind::None;
				t += lit(item);
			}
			return t + "]";
		}
		switch (v.type)
		{
		case P::Bool:   return v.b ? "True" : "False";
		case P::Int:
		case P::Enum:   return std::to_string(v.i);
		case P::Double: { char b[32]; std::snprintf(b, sizeof b, "%.17g", v.d); return std::string(b); }
		case P::String: return pyStr(v.s);
		case P::Vec2:   return "[" + std::to_string(v.v2.x) + "," + std::to_string(v.v2.y) + "]";
		case P::Color:  return "[" + std::to_string(v.col.x) + "," + std::to_string(v.col.y) + ","
		                     + std::to_string(v.col.z) + "," + std::to_string(v.col.w) + "]";
		case P::Vec3:   return "[" + std::to_string(v.v3.x) + "," + std::to_string(v.v3.y) + ","
		                     + std::to_string(v.v3.z) + "]";
		case P::Vec4:   return "[" + std::to_string(v.v4.x) + "," + std::to_string(v.v4.y) + ","
		                     + std::to_string(v.v4.z) + "," + std::to_string(v.v4.w) + "]";
		case P::Transform:
			return "{\"pos\":[" + std::to_string(v.tpos.x) + "," + std::to_string(v.tpos.y) + "," + std::to_string(v.tpos.z)
			     + "],\"rot\":[" + std::to_string(v.trot.x) + "," + std::to_string(v.trot.y) + "," + std::to_string(v.trot.z)
			     + "],\"scl\":[" + std::to_string(v.tscl.x) + "," + std::to_string(v.tscl.y) + "," + std::to_string(v.tscl.z) + "]}";
		case P::Struct:
		{
			HE::StructDef def;
			if (!HE::TypeRegistry::instance().getStruct(v.typeName, def)) return "None";
			std::string d = "{\"__type\":" + pyStr(v.typeName);
			for (size_t i = 0; i < def.fields.size() && i < v.items.size(); ++i)
				d += "," + pyStr(def.fields[i].name) + ":" + lit(v.items[i]);
			d += "}";
			return d;
		}
		case P::Float:
		default:        return std::to_string(v.f);
		}
	};

	std::string src = "import horizon, types\n"
	                  "horizon.enums = types.SimpleNamespace()\n"
	                  "horizon.structs = types.SimpleNamespace()\n";
	for (const auto& d : reg.enums())
	{
		src += "setattr(horizon.enums, " + pyStr(d.name) + ", types.SimpleNamespace(**{";
		for (const auto& e : d.entries)
			src += pyStr(e.name) + ": " + std::to_string(e.value) + ",";
		src += "}))\n";
	}
	for (const auto& d : reg.structs())
		src += "setattr(horizon.structs, " + pyStr(d.name) + ", lambda _l=(lambda: "
		     + lit(reg.makeDefaultValue(d.assetPath)) + "): _l())\n";
	PyRun_SimpleString(src.c_str());
	PyErr_Clear();
}

bool g_pyInited = false;

// str(obj), or "" when it has none. Borrows `obj`.
std::string pyStr(PyObject* obj)
{
	std::string out;
	if (!obj) return out;
	if (PyObject* s = PyObject_Str(obj))
	{
		if (const char* c = PyUnicode_AsUTF8(s)) out = c;
		Py_DECREF(s);
	}
	return out;
}

// The line a raised exception points at, as `<script>:<line>` — the spelling
// HE::parseScriptErrorLocation reads and the console turns into a jump.
//
// A script is compiled under its own name (extractBehaviorClass), so the
// traceback's frames carry it as co_filename. The innermost frame whose file is
// NOT a "<...>" pseudo-name wins: the horizon glue that PyRun_SimpleString
// compiles lives in "<string>", and an error raised inside one of its wrappers
// still belongs to the script line that called it. A SyntaxError has no
// traceback into the script at all (it never ran); it carries filename/lineno
// as attributes instead. Empty when nothing points at a script.
std::string pyErrorSite(PyObject* exc, PyObject* tb)
{
	auto attrStr = [](PyObject* o, const char* name) -> std::string
	{
		PyObject* v = PyObject_GetAttrString(o, name);
		if (!v) { PyErr_Clear(); return {}; }
		std::string s = (v == Py_None) ? std::string() : pyStr(v);
		Py_DECREF(v);
		return s;
	};
	auto attrLong = [](PyObject* o, const char* name) -> long
	{
		PyObject* v = PyObject_GetAttrString(o, name);
		if (!v) { PyErr_Clear(); return 0; }
		const long l = PyLong_Check(v) ? PyLong_AsLong(v) : 0;
		Py_DECREF(v);
		PyErr_Clear();
		return l;
	};
	auto isPseudo = [](const std::string& file) { return file.empty() || file.front() == '<'; };

	if (exc && PyObject_IsInstance(exc, PyExc_SyntaxError) == 1)
	{
		const std::string file = attrStr(exc, "filename");
		const long        line = attrLong(exc, "lineno");
		if (!isPseudo(file) && line > 0) return file + ":" + std::to_string(line);
		return {};
	}

	std::string site;
	for (PyObject* t = tb; t && t != Py_None; )
	{
		std::string file;
		if (PyObject* frame = PyObject_GetAttrString(t, "tb_frame"))
		{
			if (PyObject* code = PyObject_GetAttrString(frame, "f_code"))
			{
				file = attrStr(code, "co_filename");
				Py_DECREF(code);
			}
			Py_DECREF(frame);
		}
		PyErr_Clear();
		if (!isPseudo(file))
		{
			const long line = attrLong(t, "tb_lineno");
			if (line > 0) site = file + ":" + std::to_string(line);   // deeper frames overwrite
		}
		PyObject* next = PyObject_GetAttrString(t, "tb_next");
		if (t != tb) Py_DECREF(t);
		if (!next) { PyErr_Clear(); break; }
		t = next;
		if (t == Py_None) { Py_DECREF(t); break; }
	}
	return site;
}

// Fetch the current Python error into a string and clear it. Shaped
// `<script>:<line>: <Type>: <message>` when the traceback reaches into a
// script, `<Type>: <message>` otherwise — the type because "kaboom" alone does
// not say whether it was raised or an attribute that was missing.
std::string takePyError()
{
	if (!PyErr_Occurred()) return {};
	PyObject* exc = nullptr;
	PyObject* tb  = nullptr;
#if PY_VERSION_HEX >= 0x030C0000
	exc = PyErr_GetRaisedException();   // 3.12+: single exception object
	if (exc) tb = PyException_GetTraceback(exc);   // new ref or nullptr
#else
	PyObject* type = nullptr;
	PyErr_Fetch(&type, &exc, &tb);
	PyErr_NormalizeException(&type, &exc, &tb);
	Py_XDECREF(type);
#endif
	std::string out;
	if (exc)
	{
		const std::string site = pyErrorSite(exc, tb);
		const char*       type = Py_TYPE(exc)->tp_name;
		std::string       msg  = pyStr(exc);
		// A SyntaxError's own text repeats the position ("invalid syntax (bad,
		// line 3)"); with the site in front that is said twice.
		if (!site.empty() && !msg.empty() && msg.back() == ')')
			if (const std::size_t paren = msg.rfind(" ("); paren != std::string::npos)
				if (msg.find(", line ", paren) != std::string::npos) msg.erase(paren);
		if (!site.empty()) out = site + ": ";
		if (type && *type) out += std::string(type) + ": ";
		out += msg;
	}
	Py_XDECREF(tb);
	Py_XDECREF(exc);
	if (out.empty()) out = "python error";
	return out;
}
} // namespace

// ── Impl ────────────────────────────────────────────────────────────────────
struct PyScriptBackend::Impl {
	HorizonWorld*   world   = nullptr;
	PhysicsWorld*   physics = nullptr;
	ContentManager* content = nullptr;
	PyObject*     behaviorBase = nullptr;                 // horizon.Behavior
	std::unordered_map<std::string, PyObject*> classes;  // script name → class object
	struct Inst { PyObject* obj = nullptr; std::string script; };
	std::unordered_map<InstanceId, Inst> instances;
	InstanceId nextId = 1;

	PyObject* findInstance(InstanceId id)
	{
		auto it = instances.find(id);
		return it == instances.end() ? nullptr : it->second.obj;
	}
};

PyScriptBackend::PyScriptBackend(HorizonWorld& world)
	: m_impl(std::make_unique<Impl>())
{
	m_impl->world = &world;
	g_world = &world;

	if (!g_pyInited)
	{
		PyImport_AppendInittab("horizon", &PyInit_horizon);
		Py_Initialize();
		g_pyInited = true;
		// The interpreter version and prefix are the first things to check when a
		// packaged build fails to bootstrap Python (bundled stdlib mismatch).
		HE_LOG_INFO(Python, "CPython initialised: %s", Py_GetVersion());
	}

	// Define horizon.Behavior (the required base class) once.
	PyObject* mod = PyImport_ImportModule("horizon");
	if (!mod)
	{
		// Without the module every Python script fails to load, one by one, with
		// a confusing per-script error. Report the real cause once, here.
		HE_LOG_ERROR(Python, "Failed to import the built-in 'horizon' module: %s — "
		                     "no Python script will be able to run", takePyError().c_str());
	}
	if (mod)
	{
		if (!PyObject_HasAttrString(mod, "Behavior"))
		{
			PyObject* dict = PyModule_GetDict(mod);
			Py_XDECREF(PyRun_String("class Behavior:\n    entity_id = 0\n",
			                        Py_file_input, dict, dict));
			PyErr_Clear();
		}
		m_impl->behaviorBase = PyObject_GetAttrString(mod, "Behavior"); // new ref
		Py_DECREF(mod);
	}

	// Layer the registry-driven groups (horizon.math.*, …) onto the module once.
	static bool s_engineApiBootstrapped = false;
	if (!s_engineApiBootstrapped) { bootstrapEngineApiGroups(); s_engineApiBootstrapped = true; }
	// User types re-bootstrap every time — the project's defs may have changed.
	bootstrapUserTypes();
}

PyScriptBackend::~PyScriptBackend()
{
	if (m_impl)
	{
		// Dropping the last ref to an instance runs its Python finalizer (__del__)
		// synchronously here, and a finalizer may call horizon.setVelocity/raycast/
		// isGrounded. The owner often frees the PhysicsWorld *before* destroying this
		// backend (e.g. editor play-mode stop resets physics, then the script
		// context), leaving g_physics dangling. Null it first so those calls hit the
		// null-guard in ScriptApi instead of dereferencing freed memory. g_world
		// outlives the backend on every teardown path, so it stays valid here.
		g_physics = nullptr;
		g_content = nullptr; // same dangling concern as g_physics (freed before backend)
		for (auto& [id, inst] : m_impl->instances) Py_XDECREF(inst.obj);
		for (auto& [name, cls] : m_impl->classes)  Py_XDECREF(cls);
		Py_XDECREF(m_impl->behaviorBase);
	}
	if (g_world == (m_impl ? m_impl->world : nullptr)) { g_world = nullptr; g_physics = nullptr; g_content = nullptr; }
	// Py_Finalize is intentionally NOT called: the interpreter is a process
	// singleton and may be reused by another backend instance.
}

void PyScriptBackend::setPhysicsWorld(PhysicsWorld* pw)
{
	m_impl->physics = pw;
	g_physics = pw;
}

void PyScriptBackend::setContentManager(ContentManager* cm)
{
	m_impl->content = cm;
	g_content = cm;
}

// Exec `source`, find the single horizon.Behavior subclass, return it (new ref).
// Compiled under `name` rather than PyRun_String's "<string>": the name is what
// every traceback frame of the script then carries as its file, and what a
// SyntaxError reports as filename — so takePyError can say `name:line:` and the
// console can lead back to the script (HE::parseScriptErrorLocation).
static PyObject* extractBehaviorClass(PyObject* base, const std::string& name,
                                      const std::string& source, std::string& err)
{
	PyObject* globals = PyDict_New();
	PyDict_SetItemString(globals, "__builtins__", PyEval_GetBuiltins());
	PyObject* code = Py_CompileString(source.c_str(), name.c_str(), Py_file_input);
	if (!code) { err = takePyError(); Py_DECREF(globals); return nullptr; }
	PyObject* result = PyEval_EvalCode(code, globals, globals);
	Py_DECREF(code);
	if (!result) { err = takePyError(); Py_DECREF(globals); return nullptr; }
	Py_DECREF(result);

	PyObject *key, *val, *found = nullptr; Py_ssize_t pos = 0; int count = 0;
	while (PyDict_Next(globals, &pos, &key, &val))
	{
		if (PyType_Check(val) && val != base &&
		    PyObject_IsSubclass(val, base) == 1)
		{
			found = val; ++count;
		}
	}
	if (count != 1)
	{
		err = count == 0 ? "no horizon.Behavior subclass found in script"
		                 : "more than one horizon.Behavior subclass in script";
		Py_DECREF(globals);
		return nullptr;
	}
	Py_INCREF(found);
	Py_DECREF(globals);
	return found;
}

bool PyScriptBackend::loadScript(const std::string& name, const std::string& source)
{
	if (!m_impl->behaviorBase) { m_lastError = "python backend not initialized"; return false; }
	std::string err;
	PyObject* cls = extractBehaviorClass(m_impl->behaviorBase, name, source, err);
	if (!cls) { m_lastError = err; return false; }

	if (auto it = m_impl->classes.find(name); it != m_impl->classes.end())
		Py_DECREF(it->second);
	m_impl->classes[name] = cls;
	return true;
}

void PyScriptBackend::unloadScript(const std::string& name)
{
	for (auto it = m_impl->instances.begin(); it != m_impl->instances.end();)
	{
		if (it->second.script == name) { Py_XDECREF(it->second.obj); it = m_impl->instances.erase(it); }
		else ++it;
	}
	if (auto it = m_impl->classes.find(name); it != m_impl->classes.end())
	{
		Py_DECREF(it->second);
		m_impl->classes.erase(it);
	}
}

bool   PyScriptBackend::isScriptLoaded(const std::string& name) const { return m_impl->classes.count(name) > 0; }
size_t PyScriptBackend::loadedScriptCount() const { return m_impl->classes.size(); }
size_t PyScriptBackend::instanceCount() const { return m_impl->instances.size(); }

IScriptBackend::InstanceId PyScriptBackend::createInstance(const std::string& scriptName, uint32_t entityId)
{
	auto it = m_impl->classes.find(scriptName);
	if (it == m_impl->classes.end()) { m_lastError = "script '" + scriptName + "' not loaded"; return kInvalidInstance; }

	PyObject* obj = PyObject_CallNoArgs(it->second);
	if (!obj) { m_lastError = takePyError(); return kInvalidInstance; }
	PyObject* eid = PyLong_FromUnsignedLong(entityId);
	PyObject_SetAttrString(obj, "entity_id", eid);
	Py_DECREF(eid);

	const InstanceId id = m_impl->nextId++;
	m_impl->instances[id] = { obj, scriptName };
	return id;
}

void PyScriptBackend::destroyInstance(InstanceId id)
{
	auto it = m_impl->instances.find(id);
	if (it == m_impl->instances.end()) return;
	Py_XDECREF(it->second.obj);
	m_impl->instances.erase(it);
}

// Call an optional method; missing method = success no-op, exception = false+err.
bool PyScriptBackend::callOnStart(InstanceId id)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_start")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_start", nullptr);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnUpdate(InstanceId id, float dt)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_update")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_update", "f", dt);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnCollisionEnter(InstanceId id, uint32_t other)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_collision_enter")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_collision_enter", "k", (unsigned long)other);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnCollisionExit(InstanceId id, uint32_t other)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_collision_exit")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_collision_exit", "k", (unsigned long)other);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnBeginOverlap(InstanceId id, uint32_t other)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_begin_overlap")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_begin_overlap", "k", (unsigned long)other);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnEndOverlap(InstanceId id, uint32_t other)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_end_overlap")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_end_overlap", "k", (unsigned long)other);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

// The three notify handlers differ only in the Python method name, so they share
// one body. "s" marshals the name as a str.
bool PyScriptBackend::callNotifyMethod(InstanceId id, const char* method, const std::string& name)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, method)) return true;
	PyObject* r = PyObject_CallMethod(obj, method, "s", name.c_str());
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnAnimationNotify(InstanceId id, const std::string& name)
{ return callNotifyMethod(id, "on_animation_notify", name); }

bool PyScriptBackend::callOnAnimationNotifyBegin(InstanceId id, const std::string& name)
{ return callNotifyMethod(id, "on_animation_notify_begin", name); }

bool PyScriptBackend::callOnAnimationNotifyEnd(InstanceId id, const std::string& name)
{ return callNotifyMethod(id, "on_animation_notify_end", name); }

// The input handlers share the notify body where a string is the whole
// payload; the axis forms marshal their numbers behind it ("sf" / "sff").
bool PyScriptBackend::callOnInputPressed(InstanceId id, const std::string& action)
{ return callNotifyMethod(id, "on_input_pressed", action); }

bool PyScriptBackend::callOnInputReleased(InstanceId id, const std::string& action)
{ return callNotifyMethod(id, "on_input_released", action); }

bool PyScriptBackend::callOnInputAxis(InstanceId id, const std::string& action, float value)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_input_axis")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_input_axis", "sf", action.c_str(), value);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnInputAxis2D(InstanceId id, const std::string& action, float x, float y)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_input_axis2d")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_input_axis2d", "sff", action.c_str(), x, y);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnTimer(InstanceId id, int handle)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_timer")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_timer", "i", handle);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnCheatDetected(InstanceId id, int reportId)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "on_cheat_detected")) return true;
	PyObject* r = PyObject_CallMethod(obj, "on_cheat_detected", "i", reportId);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnNetEvent(InstanceId id, NetScriptEvent ev, int arg)
{
	// snake_case, like every other Python hook; the name is the whole
	// difference between the six (ScriptTypes.h).
	const char* fn = nullptr;
	bool carriesArg = true;
	switch (ev)
	{
		case NetScriptEvent::PlayerJoined:   fn = "on_player_joined";   break;
		case NetScriptEvent::PlayerLeft:     fn = "on_player_left";     break;
		case NetScriptEvent::Connected:      fn = "on_connected";       carriesArg = false; break;
		case NetScriptEvent::Disconnected:   fn = "on_disconnected";    break;
		case NetScriptEvent::SessionStarted: fn = "on_session_started"; carriesArg = false; break;
		case NetScriptEvent::SessionEnded:   fn = "on_session_ended";   carriesArg = false; break;
	}
	if (!fn) return true;

	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn)) return true;
	PyObject* r = carriesArg ? PyObject_CallMethod(obj, fn, "i", arg)
	                         : PyObject_CallMethod(obj, fn, nullptr);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnRep(InstanceId id, const std::string& varName,
                                const HorizonCode::Value& oldValue)
{
	// on_rep_<name>, the snake_case twin of Lua's onRep_<name>. The variable's
	// own name is used VERBATIM after the prefix — it is whatever the script
	// passed to horizon.net.declareVar, so "health" gives on_rep_health and a
	// variable somebody called "Health" gives on_rep_Health. Case-folding it
	// would make two different declarations collide on one handler.
	const std::string fn = "on_rep_" + varName;
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn.c_str())) return true;

	// The same object shape any struct/map/enum takes across this boundary
	// (pyFieldValueToObj) — a replicated variable is an ordinary value, and a
	// handler must be able to read it the way it reads every other one.
	PyObject* arg = pyFieldValueToObj(oldValue, 0);
	if (!arg) { m_lastError = takePyError(); return false; }
	PyObject* r = PyObject_CallMethod(obj, fn.c_str(), "O", arg);
	Py_DECREF(arg);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnChanged(InstanceId id, const std::string& varName, uint32_t source,
                                    const HorizonCode::Value& oldValue,
                                    const HorizonCode::Value& newValue)
{
	// on_changed_<name>(self, source, old, new), the snake_case twin of Lua's
	// onChanged_<name>, the name VERBATIM after the prefix for on_rep_'s reason:
	// it is the HorizonCode variable's own name, Score gives on_changed_Score.
	// Four parameters, always — Python, unlike Lua, refuses a call with more
	// arguments than the handler takes, so the arity is the contract.
	const std::string fn = "on_changed_" + varName;
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn.c_str())) return true;

	PyObject* oldObj = pyFieldValueToObj(oldValue, 0);
	if (!oldObj) { m_lastError = takePyError(); return false; }
	PyObject* newObj = pyFieldValueToObj(newValue, 0);
	if (!newObj) { Py_DECREF(oldObj); m_lastError = takePyError(); return false; }
	PyObject* r = PyObject_CallMethod(obj, fn.c_str(), "IOO", (unsigned int)source, oldObj, newObj);
	Py_DECREF(oldObj);
	Py_DECREF(newObj);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callRpc(InstanceId id, const std::string& fn,
                              const std::vector<HorizonCode::Value>& args)
{
	// The name VERBATIM — a graph's `Open` is a script's `Open`. No snake_case
	// twin here, unlike on_rep_<name>: that prefix is the engine's own and this
	// name is the caller's, and translating it would mean a Lua script calling
	// `takeDamage` could not reach a Python `takeDamage`.
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn.c_str())) return false;

	PyObject* tuple = PyTuple_New(static_cast<Py_ssize_t>(args.size()));
	if (!tuple) { m_lastError = takePyError(); return false; }
	for (std::size_t i = 0; i < args.size(); ++i)
	{
		PyObject* a = pyFieldValueToObj(args[i], 0);
		if (!a) { Py_DECREF(tuple); m_lastError = takePyError(); return true; }
		// Steals the reference, which is why `a` is not released here.
		PyTuple_SET_ITEM(tuple, static_cast<Py_ssize_t>(i), a);
	}
	PyObject* method = PyObject_GetAttrString(obj, fn.c_str());
	if (!method) { Py_DECREF(tuple); m_lastError = takePyError(); return true; }
	PyObject* r = PyObject_CallObject(method, tuple);
	Py_DECREF(method);
	Py_DECREF(tuple);
	// TRUE either way from here on: the instance HAD the method, so the call is
	// claimed. Passing it to the next frontend after a Python error would run
	// the same intent twice.
	if (!r) { m_lastError = takePyError(); return true; }
	Py_DECREF(r);
	return true;
}

bool PyScriptBackend::callOnUIEvent(InstanceId id, UIScriptEvent ev)
{
	const char* fn = ev == UIScriptEvent::Click      ? "on_click" :
	                 ev == UIScriptEvent::HoverEnter ? "on_hover_enter" : "on_hover_exit";
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn)) return true;
	PyObject* r = PyObject_CallMethod(obj, fn, nullptr);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

std::vector<ScriptPropDef> PyScriptBackend::getScriptProperties(const std::string& name) const
{
	std::vector<ScriptPropDef> out;
	auto it = m_impl->classes.find(name);
	if (it == m_impl->classes.end()) return out;

	PyObject* dict = PyObject_GetAttrString(it->second, "__dict__");
	if (!dict) { PyErr_Clear(); return out; }
	PyObject* items = PyMapping_Items(dict); // list of (key, value)
	Py_DECREF(dict);
	if (!items) { PyErr_Clear(); return out; }

	const Py_ssize_t n = PyList_Size(items);
	for (Py_ssize_t i = 0; i < n; ++i)
	{
		PyObject* pair = PyList_GetItem(items, i); // borrowed
		PyObject* key  = PyTuple_GetItem(pair, 0);
		PyObject* val  = PyTuple_GetItem(pair, 1);
		const char* kname = PyUnicode_AsUTF8(key);
		if (!kname || kname[0] == '_') continue;     // skip dunders/privates

		ScriptPropDef def; def.name = kname;
		if (PyBool_Check(val))        { def.defaultVal.type = ScriptPropType::Bool;   def.defaultVal.b = (val == Py_True); }
		else if (PyLong_Check(val))
		{
			// ScriptPropValue::i is int32. Clamp rather than let the C cast turn an
			// out-of-range positive (e.g. 0xFFFFFFFF) into a negative, and treat a
			// too-big-for-long-long value (10**40) as 0 without leaking the error.
			def.defaultVal.type = ScriptPropType::Int;
			long long lv = PyLong_AsLongLong(val);
			if (PyErr_Occurred()) { PyErr_Clear(); lv = 0; }
			lv = std::max<long long>(std::numeric_limits<int>::min(),
			         std::min<long long>(std::numeric_limits<int>::max(), lv));
			def.defaultVal.i = static_cast<int>(lv);
		}
		else if (PyFloat_Check(val))  { def.defaultVal.type = ScriptPropType::Float;  def.defaultVal.f = (float)PyFloat_AsDouble(val); }
		else if (PyUnicode_Check(val))
		{
			// A valid str can still fail strict-UTF-8 encoding (lone surrogate) and
			// return NULL; assigning NULL to std::string is a strlen(NULL) crash.
			const char* sv = PyUnicode_AsUTF8(val);
			if (!sv) { PyErr_Clear(); continue; }
			def.defaultVal.type = ScriptPropType::String; def.defaultVal.s = sv;
		}
		else continue;                                // skip methods/other types
		out.push_back(std::move(def));
	}
	Py_DECREF(items);
	PyErr_Clear();  // never leave a pending error for the next C-API call
	return out;
}

void PyScriptBackend::injectProperties(InstanceId id,
                                       const std::unordered_map<std::string, ScriptPropValue>& props)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj) return;
	for (const auto& [key, v] : props)
	{
		PyObject* pv = nullptr;
		switch (v.type)
		{
		case ScriptPropType::Float:  pv = PyFloat_FromDouble(v.f); break;
		case ScriptPropType::Int:    pv = PyLong_FromLong(v.i); break;
		case ScriptPropType::Bool:   pv = PyBool_FromLong(v.b ? 1 : 0); break;
		case ScriptPropType::String: pv = PyUnicode_FromString(v.s.c_str()); break;
		}
		if (pv) { PyObject_SetAttrString(obj, key.c_str(), pv); Py_DECREF(pv); }
	}
	PyErr_Clear();
}

bool PyScriptBackend::hotReloadScript(const std::string& name, const std::string& source)
{
	if (!m_impl->behaviorBase) return false;
	std::string err;
	PyObject* newCls = extractBehaviorClass(m_impl->behaviorBase, name, source, err);
	if (!newCls) { m_lastError = err; return false; }   // keep old state on failure

	if (auto it = m_impl->classes.find(name); it != m_impl->classes.end())
		Py_DECREF(it->second);
	m_impl->classes[name] = newCls;

	// Rebind live instances to the new class — data in __dict__ is preserved.
	for (auto& [id, inst] : m_impl->instances)
		if (inst.script == name)
		{
			Py_INCREF(newCls);
			if (PyObject_SetAttrString(inst.obj, "__class__", newCls) != 0) PyErr_Clear();
			Py_DECREF(newCls);
		}
	return true;
}

// ── Plugin entry points ──────────────────────────────────────────────────────
// The only two symbols this library exports. Everything else the host needs
// travels over the IScriptBackend vtable. See Scripting/PythonPluginAbi.h for
// why it is a destroy function rather than `delete` on the caller's side.
//
// HE_PYTHON_EXPORT rather than the engine's HE_API: HE_API is HorizonCore's
// macro and would expand to dllimport here, which is precisely the mistake the
// old header carried a warning about.
#if defined(_WIN32)
#define HE_PYTHON_EXPORT extern "C" __declspec(dllexport)
#else
#define HE_PYTHON_EXPORT extern "C" __attribute__((visibility("default")))
#endif

HE_PYTHON_EXPORT IScriptBackend* heCreatePythonBackend(HorizonWorld* world)
{
	if (!world) return nullptr;
	auto backend = std::make_unique<PyScriptBackend>(*world);
	// Report "no Python" as an absent backend rather than as one that fails
	// every call: the host runs Lua-only in that case, and one dead branch is
	// better than a live object that says no to everything.
	if (!Py_IsInitialized())
	{
		HE_LOG_ERROR(Python, "%s", "CPython did not initialise — Python scripting stays off");
		return nullptr;
	}
	return backend.release();
}

HE_PYTHON_EXPORT void heDestroyPythonBackend(IScriptBackend* backend)
{
	delete backend;
}

