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
#include "HorizonScene/ScriptContext.h"  // ScriptContext::hostQuitHandler (Platform.App.quit)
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
	// that ask (World.Entity.self, World.Entity.selfObject) correctly report "no object".
	c.self          = 0;
	c.createObject  = hs.createObject;
	c.destroyObject = hs.destroyObject;
	c.antiCheat     = hs.antiCheat;
	c.net           = hs.net;
	c.requestQuit   = ScriptContext::hostQuitHandler();
	return c;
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
// asset's path (what Engine.Scripting.HorizonCode.structs.<Name>() emit). Field
// encodings inside the dict: Vec2 = [x, y], Color = [r, g, b, a], Transform =
// {"pos": [x,y,z], "rot": [...], "scl": [...]}, arrays = lists, nested structs
// = nested dicts. Missing fields keep the definition default; unknown keys are
// ignored. Depth-capped against self-referencing dicts. Mirrors the Lua
// boundary exactly (luaToStructValue) — the two MUST stay in sync.
HorizonCode::Value pyObjToStructValue(PyObject* o, int depth, const char* typeHint = nullptr);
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

// An Engine.Vec3 / Engine.Vec2 (the bootstrap's classes), as the public API's
// results and every event's vector argument arrive (backlog B: uniformly).
// Null with the error set when the class is missing.
PyObject* pyEngineVector(const HorizonCode::Value& v, HorizonCode::PinType t)
{
	const bool two = t == HorizonCode::PinType::Vec2;
	PyObject* mod = PyImport_ImportModule("Engine");
	PyObject* cls = mod ? PyObject_GetAttrString(mod, two ? "Vec2" : "Vec3") : nullptr;
	PyObject* o = !cls ? nullptr
	            : two  ? PyObject_CallFunction(cls, "dd", (double)v.v2.x, (double)v.v2.y)
	                   : PyObject_CallFunction(cls, "ddd", (double)v.v3.x, (double)v.v3.y, (double)v.v3.z);
	Py_XDECREF(cls); Py_XDECREF(mod);
	return o;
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
	// A handle the engine hands a script (typeName "handle:<Name>", e.g. an
	// event's Player or WidgetElement) arrives as its object, Engine.<Name>(id),
	// the same one the public API's functions answer.
	if ((v.type == P::Int || v.type == P::Ref) && v.typeName.rfind("handle:", 0) == 0)
	{
		const long id = v.type == P::Ref ? static_cast<long>(v.ref) : static_cast<long>(v.i);
		PyObject* mod = PyImport_ImportModule("Engine");
		PyObject* cls = mod ? PyObject_GetAttrString(mod, v.typeName.c_str() + 7) : nullptr;
		PyObject* obj = cls ? PyObject_CallFunction(cls, "l", id) : nullptr;
		Py_XDECREF(cls); Py_XDECREF(mod);
		if (obj) return obj;
		PyErr_Clear();   // no such handle class: the number, below
	}
	switch (v.type)
	{
	case P::Bool:   return PyBool_FromLong(v.b);
	case P::Double: return PyFloat_FromDouble(v.d);
	case P::Int:
	case P::Enum:   return PyLong_FromLong(v.i);
	case P::Ref:    return PyLong_FromUnsignedLong(v.ref);   // an object reference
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

HorizonCode::Value pyObjToStructValue(PyObject* o, int depth, const char* typeHint)
{
	using P = HorizonCode::PinType;
	HorizonCode::Value v; v.type = P::Struct;
	if (depth > 16 || !o || !PyDict_Check(o)) return v;
	PyObject* t = PyDict_GetItemString(o, "__type");   // borrowed
	if (t && PyUnicode_Check(t)) v.typeName = PyUnicode_AsUTF8(t);
	// A typed pin (Settings.Display.setResolution) names its struct: a plain dict will do.
	else if (typeHint) v.typeName = typeHint;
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
	const bool engineRow = HE::api::isEngineApiId(fn->id);
	for (const auto& p : fn->params)
	{
		// The public API's trailing parameters may be left off; the row answers
		// with its default (Physics.Query's layerMask = every channel, not 0).
		if (engineRow && idx >= n) break;
		// A list of ids (Physics.Query's excluded): handles are ints, so any sequence of them.
		if (engineRow && p.isArray && p.type == HorizonCode::PinType::Int)
		{
			HorizonCode::Value list = HorizonCode::Value::ofArray(HorizonCode::PinType::Int);
			PyObject* o = PyTuple_GetItem(args, idx++);                 // borrowed
			if (o && o != Py_None)
				if (PyObject* seq = PySequence_Fast(o, "a list of entities"))
				{
					for (Py_ssize_t k = 0; k < PySequence_Fast_GET_SIZE(seq); ++k)
						list.items.push_back(HorizonCode::Value::ofInt(
							static_cast<int>(PyLong_AsLong(PySequence_Fast_GET_ITEM(seq, k)))));
					Py_DECREF(seq);
				}
			in.push_back(std::move(list));
			continue;
		}
		// A list of strings (Platform.Process.run's args): any sequence of str.
		if (engineRow && p.isArray && p.type == HorizonCode::PinType::String)
		{
			HorizonCode::Value list = HorizonCode::Value::ofArray(HorizonCode::PinType::String);
			PyObject* o = PyTuple_GetItem(args, idx++);                 // borrowed
			if (o && o != Py_None)
				if (PyObject* seq = PySequence_Fast(o, "a list of strings"))
				{
					for (Py_ssize_t k = 0; k < PySequence_Fast_GET_SIZE(seq); ++k)
					{
						const char* s = PyUnicode_AsUTF8(PySequence_Fast_GET_ITEM(seq, k));
						if (!s) PyErr_Clear();
						list.items.push_back(HorizonCode::Value::ofString(s ? s : ""));
					}
					Py_DECREF(seq);
				}
			in.push_back(std::move(list));
			continue;
		}
		// A Color: a sequence ((r, g, b[, a])), or, as the row's LAST parameter,
		// 1..4 numbers (Material.setParam(e, "Roughness", 0.7), the flat
		// setMaterialParam's form). Missing components are 0, as they were.
		if (engineRow && p.type == HorizonCode::PinType::Color && !p.isArray)
		{
			PyObject* o = PyTuple_GetItem(args, idx);                   // borrowed
			const bool seq = o && PySequence_Check(o) && !PyUnicode_Check(o);
			if (seq || &p == &fn->params.back())
			{
				float rgba[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				if (seq)
				{
					const Py_ssize_t m = PySequence_Size(o);
					for (Py_ssize_t k = 0; k < 4 && k < m; ++k)
						if (PyObject* x = PySequence_GetItem(o, k)) { rgba[k] = (float)PyFloat_AsDouble(x); Py_DECREF(x); }
					++idx;
				}
				else
					for (int k = 0; k < 4 && idx < n && PyNumber_Check(PyTuple_GetItem(args, idx)); ++k)
						rgba[k] = (float)PyFloat_AsDouble(PyTuple_GetItem(args, idx++));
				in.push_back(HorizonCode::Value::ofColor({ rgba[0], rgba[1], rgba[2], rgba[3] }));
				continue;
			}
		}
		// An Engine.Entity for an Object pin stays the entity (an Int): the row
		// takes it as that entity's object (C++'s Entity → Object).
		if (engineRow && p.type == HorizonCode::PinType::Ref && p.handle && std::strcmp(p.handle, "Object") == 0)
			if (PyObject* o = PyTuple_GetItem(args, idx); o && std::strcmp(Py_TYPE(o)->tp_name, "Entity") == 0)
			{
				in.push_back(HorizonCode::Value::ofInt(static_cast<int>(PyLong_AsLong(o))));
				++idx;
				continue;
			}
		if (p.type == HorizonCode::PinType::Struct && !p.isArray && p.typeName && *p.typeName)
			in.push_back(pyObjToStructValue(PyTuple_GetItem(args, idx++), 0, p.typeName));
		else
			in.push_back(pyReadValue(args, idx, p.type));
	}
	if (PyErr_Occurred()) return nullptr;

	const std::vector<HorizonCode::Value> res = fn->invoke(c, in);
	PyObject* out = PyList_New(0);
	for (size_t i = 0; i < fn->results.size(); ++i)
	{
		if (fn->results[i].isArray)
		{
			// A LIST result (Physics.Query.raycastAll…) is ONE
			// Python list, whatever the element type. pyAppendValue goes by the declared TYPE
			// alone, so without this a list of ints came back as the number 0 and the row was
			// unusable from Python. A row that returned nothing for a list result is [].
			HorizonCode::Value list = i < res.size() ? res[i] : HorizonCode::Value{};
			list.isArray = true;
			PyObject* l = pyFieldValueToObj(list, 0);
			PyList_Append(out, l);
			Py_XDECREF(l);
		}
		else if (engineRow && fn->results.size() > 1 && (fn->results[i].type == HorizonCode::PinType::Vec3 ||
		                                                 fn->results[i].type == HorizonCode::PinType::Vec2))
		{
			// One Engine.Vec3 / Engine.Vec2 per vector pin (a hit's point and
			// normal), as Lua gets them, not loose numbers. A single one is
			// wrapped by the bootstrap.
			PyObject* o = pyEngineVector(i < res.size() ? res[i] : HorizonCode::Value{}, fn->results[i].type);
			if (o) { PyList_Append(out, o); Py_DECREF(o); }
			else { Py_DECREF(out); return nullptr; }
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
	// An Engine.Vec2 (x and y, no z).
	if (PyObject_HasAttrString(o, "x") && PyObject_HasAttrString(o, "y") && !PyObject_HasAttrString(o, "z"))
	{
		PyObject* fx = PyObject_GetAttrString(o, "x");
		PyObject* fy = PyObject_GetAttrString(o, "y");
		const float x = fx ? (float)PyFloat_AsDouble(fx) : 0.0f, y = fy ? (float)PyFloat_AsDouble(fy) : 0.0f;
		Py_XDECREF(fx); Py_XDECREF(fy);
		PyErr_Clear();
		return V::ofVec2({ x, y });
	}
	// An Engine.Vec3 (anything with x, y and z that is not a container).
	if (PyObject_HasAttrString(o, "x") && PyObject_HasAttrString(o, "y") && PyObject_HasAttrString(o, "z"))
	{
		float xyz[3] = { 0.0f, 0.0f, 0.0f };
		const char* names[3] = { "x", "y", "z" };
		for (int k = 0; k < 3; ++k)
		{
			PyObject* f = PyObject_GetAttrString(o, names[k]);
			xyz[k] = f ? (float)PyFloat_AsDouble(f) : 0.0f;
			Py_XDECREF(f);
		}
		PyErr_Clear();
		return V::ofVec3({ xyz[0], xyz[1], xyz[2] });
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
	const long player = PyLong_AsLong(PyTuple_GetItem(args, 0));   // the Player handle
	const long entity = PyLong_AsLong(PyTuple_GetItem(args, 1));
	const char* fn    = PyUnicode_AsUTF8(PyTuple_GetItem(args, 2));
	if (PyErr_Occurred() || !fn) return nullptr;
	HE::api::Ctx c = apiCtx();
	const bool ok = HE::api::net::callClient(c, HE::api::net::rosterOf(c, static_cast<uint32_t>(player)),
	                                         (int)entity, fn, pyVarargs(args, 3));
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

// Engine.Net.Replication's dynamic forms (declareVariable / setVariable /
// variable): the type is the value's (bool before int: a bool IS an int).
PyObject* py_netDeclareVariable(PyObject*, PyObject* args)
{
	PyObject *e = nullptr, *v = nullptr; const char* name = nullptr; int notify = 0;
	if (!PyArg_ParseTuple(args, "OsO|p", &e, &name, &v, &notify)) return nullptr;
	const long entity = PyLong_AsLong(e);
	if (PyErr_Occurred()) return nullptr;
	HE::api::Ctx c = apiCtx();
	return PyBool_FromLong(HE::api::net::declareVarValue(c, (int)entity, name, pyGuessValue(v, 0), notify != 0) ? 1 : 0);
}

PyObject* py_netSetVariable(PyObject*, PyObject* args)
{
	PyObject *e = nullptr, *v = nullptr; const char* name = nullptr;
	if (!PyArg_ParseTuple(args, "OsO", &e, &name, &v)) return nullptr;
	const long entity = PyLong_AsLong(e);
	if (PyErr_Occurred()) return nullptr;
	HE::api::Ctx c = apiCtx();
	return PyBool_FromLong(HE::api::net::setVarValue(c, (int)entity, name, pyGuessValue(v, 0)) ? 1 : 0);
}

PyObject* py_netVariable(PyObject*, PyObject* args)
{
	PyObject* e = nullptr; const char* name = nullptr;
	if (!PyArg_ParseTuple(args, "Os", &e, &name)) return nullptr;
	const long entity = PyLong_AsLong(e);
	if (PyErr_Occurred()) return nullptr;
	HE::api::Ctx c = apiCtx();
	const HorizonCode::Value v = HE::api::net::varValue(c, (int)entity, name);
	switch (v.type)
	{
		case HorizonCode::PinType::Bool:   return PyBool_FromLong(v.b ? 1 : 0);
		case HorizonCode::PinType::Int:    return PyLong_FromLong(v.i);
		case HorizonCode::PinType::Float:  return PyFloat_FromDouble(v.f);
		case HorizonCode::PinType::String: return PyUnicode_FromString(v.s.c_str());
		case HorizonCode::PinType::Vec3:
		{
			// An Engine.Vec3, as every Vec3 the public API hands out.
			PyObject* mod = PyImport_ImportModule("Engine");
			PyObject* cls = mod ? PyObject_GetAttrString(mod, "Vec3") : nullptr;
			PyObject* r = cls ? PyObject_CallFunction(cls, "ddd", (double)v.v3.x, (double)v.v3.y, (double)v.v3.z) : nullptr;
			Py_XDECREF(cls); Py_XDECREF(mod);
			return r;
		}
		default: Py_RETURN_NONE;
	}
}

PyMethodDef kHorizonMethods[] = {
	{"_netCallServer",     py_netCallServer,     METH_VARARGS,
	 "_netCallServer(entity, name, *args) -> bool"},
	{"_netCallClient",     py_netCallClient,     METH_VARARGS,
	 "_netCallClient(player, entity, name, *args) -> bool"},
	{"_netCallAllClients", py_netCallAllClients, METH_VARARGS,
	 "_netCallAllClients(entity, name, *args) -> bool"},
	{"_netDeclareVariable", py_netDeclareVariable, METH_VARARGS,
	 "_netDeclareVariable(entity, name, initial, notify) -> bool"},
	{"_netSetVariable",     py_netSetVariable,     METH_VARARGS,
	 "_netSetVariable(entity, name, value) -> bool"},
	{"_netVariable",        py_netVariable,        METH_VARARGS,
	 "_netVariable(entity, name) -> value or None"},
	{"_engineCall", py_engineCall,  METH_VARARGS, "_engineCall(id, *args) — dispatch through the HE::api registry"},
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
	       // Engine.Vec2: a horizontal position (World.Water's x, z) or a screen
	       // point. A sequence of two like Vec3 is of three, so x, y = v works.
	       "class Vec2:\n"
	       "    __slots__ = ('x', 'y')\n"
	       "    def __init__(self, x=0.0, y=0.0): self.x, self.y = float(x), float(y)\n"
	       "    def __iter__(self): return iter((self.x, self.y))\n"
	       "    def __len__(self): return 2\n"
	       "    def __getitem__(self, i): return (self.x, self.y)[i]\n"
	       "    def __add__(self, o): return Vec2(self.x + o[0], self.y + o[1])\n"
	       "    def __sub__(self, o): return Vec2(self.x - o[0], self.y - o[1])\n"
	       "    def __mul__(self, k):\n"
	       "        if isinstance(k, (int, float)): return Vec2(self.x * k, self.y * k)\n"
	       "        return Vec2(self.x * k[0], self.y * k[1])\n"
	       "    __rmul__ = __mul__\n"
	       "    def __truediv__(self, k): return Vec2(self.x / k, self.y / k)\n"
	       "    def __neg__(self): return Vec2(-self.x, -self.y)\n"
	       "    def __eq__(self, o): return tuple(self) == tuple(o)\n"
	       "    def __repr__(self): return 'Vec2(%g, %g)' % (self.x, self.y)\n"
	       "    def length(self): return (self.x * self.x + self.y * self.y) ** 0.5\n"
	       "    def dot(self, o): return self.x * o[0] + self.y * o[1]\n"
	       "    def normalized(self):\n"
	       "        l = self.length()\n"
	       "        return self / l if l else Vec2()\n"
	       "_he_engine.Vec2 = Vec2\n"
	       "def _he_flat(a):\n"
	       "    out = []\n"
	       "    for v in a:\n"
	       "        if isinstance(v, Vec3): out.extend((v.x, v.y, v.z))\n"
	       "        elif isinstance(v, Vec2): out.extend((v.x, v.y))\n"
	       "        else: out.append(v)\n"
	       "    return out\n";
	// One view may span several submodules (e.net() = Net.Replication + Net.Rpc).
	src += "class _HeView:\n"
	       "    def __init__(self, owner, *modules):\n"
	       "        self._owner, self._modules = owner, modules\n"
	       "    def __getattr__(self, name):\n"
	       "        for m in self._modules:\n"
	       "            f = getattr(m, name, None)\n"
	       "            if f is not None: return lambda *a: f(self._owner, *a)\n"
	       "        raise AttributeError(name)\n"
	       "def _he_handle(name):\n"
	       "    cls = type(name, (int,), {'__repr__': lambda self: '%s(%d)' % (name, int(self))})\n"
	       "    setattr(_he_engine, name, cls)\n"
	       "    return cls\n";
	for (const HE::api::EngineHandle& h : HE::api::engineHandles())
		src += std::string("_he_handle('") + h.name + "')\n";
	std::vector<std::pair<std::string, std::vector<std::string>>> views;
	for (const HE::api::ApiFn& fn : HE::api::registry())
	{
		if (!HE::api::isEngineApiId(fn.id)) continue;
		const std::string id = fn.id;
		const auto dot = id.rfind('.');
		if (dot == std::string::npos) continue;
		const std::string path = id.substr(0, dot), name = id.substr(dot + 1);
		// A single handle result comes back as its object.
		const bool wrap = fn.results.size() == 1 && !fn.results[0].isArray &&
		                  fn.results[0].handle && *fn.results[0].handle;
		const bool vec3 = fn.results.size() == 1 && !fn.results[0].isArray &&
		                  fn.results[0].type == HorizonCode::PinType::Vec3;
		const bool vec2 = fn.results.size() == 1 && !fn.results[0].isArray &&
		                  fn.results[0].type == HorizonCode::PinType::Vec2;
		const std::string callExpr = "horizon._engineCall(_id, *_he_flat(a))";
		src += "setattr(_he_path('" + path + "'), '" + name + "', lambda *a, _id='" + id + "': " +
		       (wrap   ? "_he_engine." + std::string(fn.results[0].handle) + "(" + callExpr + ")"
		        : vec3 ? "Vec3(*" + callExpr + ")"
		        : vec2 ? "Vec2(*" + callExpr + ")"
		               : callExpr) + ")\n";
		const HE::api::HandleRole role = HE::api::handleRoleOf(fn);
		if (role.form == HE::api::HandleForm::None) continue;
		const HE::api::EngineHandle* h = role.handle;
		const std::string cls = std::string("_he_engine.") + h->name;
		if (role.form == HE::api::HandleForm::Method)
			src += "setattr(" + cls + ", '" + role.name + "', lambda self, *a, _p='" + path + "', _n='" + name +
			       "': getattr(_he_path(_p), _n)(self, *a))\n";
		else
		{
			const std::string key = cls + "." + role.name;
			auto v = std::find_if(views.begin(), views.end(), [&](const auto& x){ return x.first == key; });
			if (v == views.end()) v = views.insert(views.end(), { key, {} });
			if (std::find(v->second.begin(), v->second.end(), path) == v->second.end()) v->second.push_back(path);
		}
	}
	// handle.view → the submodules it holds, in registry order.
	for (const auto& [key, paths] : views)
	{
		const size_t dot = key.rfind('.');
		src += "setattr(" + key.substr(0, dot) + ", '" + key.substr(dot + 1) + "', lambda self: _HeView(self";
		for (const std::string& p : paths) src += ", _he_path('" + p + "')";
		src += "))\n";
	}
	// The second doors (EngineHandle::aliases), the handle as the row's argument
	// handleArg: body.wetCellCount(terrain), spline.lake().setLevel(31).
	src += "class _HeAliasView:\n"
	       "    def __init__(self, owner, fns): self._owner, self._fns = owner, fns\n"
	       "    def __getattr__(self, name):\n"
	       "        if name not in self._fns: raise AttributeError(name)\n"
	       "        return lambda *a: self._fns[name](self._owner, *a)\n"
	       "def _he_alias(row, k):\n"
	       "    p, n = row.rsplit('.', 1)\n"
	       "    return lambda self, *a: getattr(_he_path(p), n)(*(a[:k] + (self,) + a[k:]))\n";
	for (const HE::api::EngineHandle& h : HE::api::engineHandles())
	{
		std::vector<std::pair<std::string, std::string>> aliasViews;   // view -> dict entries
		const std::string cls = std::string("_he_engine.") + h.name;
		for (const HE::api::EngineHandleAlias& a : h.aliases)
		{
			const std::string fn = "_he_alias('" + std::string(a.rowId) + "', " + std::to_string(a.handleArg) + ")";
			if (!*a.view) { src += "setattr(" + cls + ", '" + a.name + "', " + fn + ")\n"; continue; }
			auto v = std::find_if(aliasViews.begin(), aliasViews.end(), [&](const auto& x){ return x.first == a.view; });
			if (v == aliasViews.end()) v = aliasViews.insert(aliasViews.end(), { a.view, {} });
			v->second += "'" + std::string(a.name) + "': " + fn + ", ";
		}
		for (const auto& [view, entries] : aliasViews)
			src += "setattr(" + cls + ", '" + view + "', (lambda d: lambda self: _HeAliasView(self, d))({" + entries + "}))\n";
	}
	for (const auto& d : HE::TypeRegistry::instance().enums())
	{
		if (!HE::TypeRegistry::isBuiltin(d.assetPath)) continue;
		const std::string key = d.assetPath.substr(std::strlen(HE::kBuiltinTypePrefix));
		if (key.find('.') == std::string::npos) continue;   // a pre-360 engine enum: Scripting.HorizonCode.enums only
		src += "_he_path('" + key + "').__dict__.update({";
		for (const auto& e : d.entries) src += "'" + e.name + "': " + std::to_string(e.value) + ", ";
		src += "})\n";
	}
	// AFTER the rows, replacing their generated functions: a remote call's
	// arguments are whatever the called function takes (the rows declare none),
	// and a script's replicated variable has the one dynamic form C++'s overloads
	// are. The typed rows stay, for graphs and for explicit typing.
	src += "_he_rpc = _he_path('Net.Rpc')\n"
	       "_he_rpc.callServer = lambda e, n, *a: horizon._netCallServer(e, n, *a)\n"
	       "_he_rpc.callClient = lambda p, e, n, *a: horizon._netCallClient(p, e, n, *a)\n"
	       "_he_rpc.callAllClients = lambda e, n, *a: horizon._netCallAllClients(e, n, *a)\n"
	       "_he_rep = _he_path('Net.Replication')\n"
	       "_he_rep.declareVariable = lambda e, n, v, notify=False: horizon._netDeclareVariable(e, n, v, notify)\n"
	       "_he_rep.setVariable = lambda e, n, v: horizon._netSetVariable(e, n, v)\n"
	       "_he_rep.variable = lambda e, n: horizon._netVariable(e, n)\n"
	       // e.net().callClient(player, fn, ...): the one view call whose entity is
	       // not the first argument (Rpc.callClient takes the player first).
	       "class _HeNetView(_HeView):\n"
	       "    def callClient(self, player, n, *a): return _he_rpc.callClient(player, self._owner, n, *a)\n"
	       "if hasattr(_he_engine.Entity, 'net'):\n"
	       "    _he_engine.Entity.net = lambda self: _HeNetView(self, _he_rep, _he_rpc, _he_path('Net.AntiCheat'))\n"
	       // A query's rows and params are lists and dicts in Python (Storage.md);
	       // C++ and HorizonCode keep the JSON text. A str still passes through.
	       "import json as _he_json\n"
	       "_he_dbc = _he_path('Storage.Database.Connection')\n"
	       "def _he_params(p): return '[]' if p is None else (p if isinstance(p, str) else _he_json.dumps(p))\n"
	       "_he_dbc.execute = (lambda f: lambda db, sql, params=None: f(db, sql, _he_params(params)))(_he_dbc.execute)\n"
	       "_he_dbc.query = (lambda f: lambda db, sql, params=None: _he_json.loads(f(db, sql, _he_params(params)) or '[]'))(_he_dbc.query)\n"
	       // Engine.Audio.AudioBus("Music") (Audio.md): the bus is its name, so it is
	       // a str wherever one is taken, with the handle's members.
	       "class AudioBus(str):\n"
	       "    def __new__(cls, name='Master'):\n"
	       "        return str.__new__(cls, horizon._engineCall('Audio.AudioBus.AudioBus', name))\n"
	       "    def name(self): return str(self)\n"
	       "    def isValid(self): return horizon._engineCall('Audio.AudioBus.isValid', self)\n"
	       "    def setVolume(self, v): return horizon._engineCall('Audio.Mixer.setVolume', self, v)\n"
	       "    def volume(self): return horizon._engineCall('Audio.Mixer.volume', self)\n"
	       "AudioBus.AudioBus = staticmethod(lambda name: AudioBus(name))\n"
	       "_he_path('Audio').AudioBus = AudioBus\n"
	       "sys.modules['Engine.Audio.AudioBus'] = AudioBus\n"
	       // A query's hit is ONE Engine.Physics.Query.RaycastHit, fields as in C++
	       // (Physics.md), hit=False on a miss; raycastAll a list of them. The rows
	       // keep their six pins (five lists) for HorizonCode.
	       "class RaycastHit:\n"
	       "    __slots__ = ('hit', 'entity', 'point', 'normal', 'distance', 'layer')\n"
	       "    def __init__(self, hit=False, entity=0, point=None, normal=None, distance=0.0, layer=0):\n"
	       "        self.hit, self.entity = bool(hit), _he_engine.Entity(int(entity))\n"
	       "        self.point = Vec3(*point) if point is not None else Vec3()\n"
	       "        self.normal = Vec3(*normal) if normal is not None else Vec3()\n"
	       "        self.distance, self.layer = float(distance), int(layer)\n"
	       "    def __repr__(self):\n"
	       "        return 'RaycastHit(hit=%s, entity=%d, point=%r, distance=%g)' % (self.hit, self.entity, self.point, self.distance)\n"
	       "_he_q = _he_path('Physics.Query')\n"
	       "_he_q.RaycastHit = RaycastHit\n"
	       "def _he_hit(f): return lambda *a: RaycastHit(*f(*a))\n"
	       "for _n in ('raycast', 'sphereCast', 'boxCast', 'capsuleCast'):\n"
	       "    if hasattr(_he_q, _n): setattr(_he_q, _n, _he_hit(getattr(_he_q, _n)))\n"
	       "if hasattr(_he_q, 'raycastAll'):\n"
	       "    _he_q.raycastAll = (lambda f: lambda *a: [RaycastHit(True, *h) for h in zip(*f(*a))])(_he_q.raycastAll)\n"
	       // Process.run answers ONE Engine.Platform.Process.ProcessResult, fields as
	       // in C++ (Platform.md); the row keeps its four pins for HorizonCode.
	       "class ProcessResult:\n"
	       "    __slots__ = ('ok', 'exitCode', 'out', 'err')\n"
	       "    def __init__(self, ok=False, exitCode=-1, out='', err=''):\n"
	       "        self.ok, self.exitCode, self.out, self.err = bool(ok), int(exitCode), str(out), str(err)\n"
	       "    def __repr__(self):\n"
	       "        return 'ProcessResult(ok=%s, exitCode=%d)' % (self.ok, self.exitCode)\n"
	       "_he_pp = _he_path('Platform.Process')\n"
	       "_he_pp.ProcessResult = ProcessResult\n"
	       "if hasattr(_he_pp, 'run'):\n"
	       "    _he_pp.run = (lambda f: lambda *a: ProcessResult(*f(*a)))(_he_pp.run)\n"
	       // Scripting.md: the base class of a script, and Object.as. `as` is a
	       // Python keyword, so obj.as_(cls) is the spelling (getattr(obj, 'as') too).
	       "_he_path('Scripting').Behavior = horizon.Behavior\n"
	       "_he_engine.Object.as_ = _he_engine.Object.__dict__['as']\n"
	       // A JSON document (Core.md "Handles"): the text (a str wherever one is
	       // taken) with Core.Json's functions as methods; Object.variable answers one.
	       "_he_cj = _he_path('Core.Json')\n"
	       "class Json(str):\n"
	       "    def text(self): return str(self)\n"
	       "    def isNull(self): return str(self) in ('', 'null')\n"
	       "    def string(self, path, fallback=''): return _he_cj.string(self, path, fallback)\n"
	       "    def number(self, path, fallback=0.0): return _he_cj.number(self, path, fallback)\n"
	       "    def boolean(self, path, fallback=False): return _he_cj.boolean(self, path, fallback)\n"
	       "    def has(self, path): return _he_cj.has(self, path)\n"
	       "    def count(self, path): return _he_cj.count(self, path)\n"
	       "    def withString(self, path, v): return Json(_he_cj.withString(self, path, v))\n"
	       "    def withNumber(self, path, v): return Json(_he_cj.withNumber(self, path, v))\n"
	       "    def withBoolean(self, path, v): return Json(_he_cj.withBoolean(self, path, v))\n"
	       "_he_engine.Json = Json\n"
	       "_he_shc = _he_path('Scripting.HorizonCode')\n"
	       "_he_shc.variable = (lambda f: lambda *a: Json(f(*a)))(_he_shc.variable)\n"
	       // Core.Value (Core.md): a watched variable's old/new value with a
	       // fallback for another type, as C++'s Engine::Core::Value reads it.
	       "_he_cv = _he_path('Core.Value')\n"
	       "_he_cv.number = lambda v, fallback=0.0: float(v) if isinstance(v, (int, float)) and not isinstance(v, bool) else fallback\n"
	       "_he_cv.string = lambda v, fallback='': v if isinstance(v, str) else fallback\n"
	       "_he_cv.boolean = lambda v, fallback=False: v if isinstance(v, bool) else fallback\n";
	PyRun_SimpleString(src.c_str());
	PyErr_Clear();
}

// Engine.Scripting.HorizonCode.enums.<Name>.<Entry> constants + .structs.<Name>() constructors,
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

	// Engine.Scripting.HorizonCode.enums / .structs (Scripting.md); _he_path is
	// the Engine bootstrap's, which ran first.
	std::string src = "import types\n"
	                  "_he_hc = _he_path('Scripting.HorizonCode')\n"
	                  "_he_hc.enums = types.SimpleNamespace()\n"
	                  "_he_hc.structs = types.SimpleNamespace()\n";
	for (const auto& d : reg.enums())
	{
		src += "setattr(_he_hc.enums, " + pyStr(d.name) + ", types.SimpleNamespace(**{";
		for (const auto& e : d.entries)
			src += pyStr(e.name) + ": " + std::to_string(e.value) + ",";
		src += "}))\n";
	}
	for (const auto& d : reg.structs())
		src += "setattr(_he_hc.structs, " + pyStr(d.name) + ", lambda _l=(lambda: "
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

	// Define the required base class once: Engine.Scripting.Behavior (the
	// bootstrap below publishes it there; horizon.Behavior is the same class
	// until the horizon root goes, queue item 13). `entity` is set per instance.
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
			Py_XDECREF(PyRun_String("class Behavior:\n    entity = 0\n",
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
	// self.entity: the entity it sits on, an Engine.Entity (Scripting.md "Behavior").
	HorizonCode::Value ev = HorizonCode::Value::ofInt(static_cast<int>(entityId));
	ev.typeName = "handle:Entity";
	PyObject* eid = pyFieldValueToObj(ev, 0);
	if (!eid) { PyErr_Clear(); eid = PyLong_FromUnsignedLong(entityId); }
	PyObject_SetAttrString(obj, "entity", eid);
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
// The lifecycle hooks of Scripting::Events, named as in Lua, C++ and HorizonCode.
bool PyScriptBackend::callOnStart(InstanceId id)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "onBeginPlay")) return true;
	PyObject* r = PyObject_CallMethod(obj, "onBeginPlay", nullptr);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnUpdate(InstanceId id, float dt)
{
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, "onTick")) return true;
	PyObject* r = PyObject_CallMethod(obj, "onTick", "f", dt);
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
{ return callNotifyMethod(id, "onAnimationNotify", name); }

bool PyScriptBackend::callOnAnimationNotifyBegin(InstanceId id, const std::string& name)
{ return callNotifyMethod(id, "onAnimationNotifyBegin", name); }

bool PyScriptBackend::callOnAnimationNotifyEnd(InstanceId id, const std::string& name)
{ return callNotifyMethod(id, "onAnimationNotifyEnd", name); }

bool PyScriptBackend::callOnNetEvent(InstanceId id, NetScriptEvent ev, int arg)
{
	// Spelled like C++ (Engine::Scripting::Object::onPlayerJoined); the name is
	// the whole difference between the seven (ScriptTypes.h).
	// A handle argument arrives as its object (Engine.Player, Engine.HttpRequest).
	const char* fn = nullptr;
	const char* handle = nullptr;
	bool carriesArg = true;
	switch (ev)
	{
		case NetScriptEvent::PlayerJoined:   fn = "onPlayerJoined";   handle = "Player"; break;
		case NetScriptEvent::PlayerLeft:     fn = "onPlayerLeft";     handle = "Player"; break;
		case NetScriptEvent::HttpResponse:   fn = "onHttpResponse";   handle = "HttpRequest"; break;
		case NetScriptEvent::Connected:      fn = "onConnected";      carriesArg = false; break;
		case NetScriptEvent::Disconnected:   fn = "onDisconnected";   break;
		case NetScriptEvent::SessionStarted: fn = "onSessionStarted"; carriesArg = false; break;
		case NetScriptEvent::SessionEnded:   fn = "onSessionEnded";   carriesArg = false; break;
		case NetScriptEvent::LanSessionsChanged: fn = "onLanSessionsChanged"; carriesArg = false; break;
	}
	if (!fn) return true;

	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn)) return true;
	PyObject* value = nullptr;
	if (carriesArg && handle)
	{
		PyObject* mod = PyImport_ImportModule("Engine");
		PyObject* cls = mod ? PyObject_GetAttrString(mod, handle) : nullptr;
		value = cls ? PyObject_CallFunction(cls, "i", arg) : nullptr;
		Py_XDECREF(cls); Py_XDECREF(mod);
		PyErr_Clear();
	}
	if (carriesArg && !value) value = PyLong_FromLong(arg);
	PyObject* r = carriesArg ? PyObject_CallMethod(obj, fn, "O", value)
	                         : PyObject_CallMethod(obj, fn, nullptr);
	Py_XDECREF(value);
	if (!r) { m_lastError = takePyError(); return false; }
	Py_DECREF(r); return true;
}

bool PyScriptBackend::callOnRep(InstanceId id, const std::string& varName,
                                const HorizonCode::Value& oldValue)
{
	// onRep_<name>, spelled like Lua's and C++'s (Net.Replication). The
	// variable's own name is used VERBATIM after the prefix — it is whatever the
	// script passed to declareVariable, so "health" gives onRep_health and a
	// variable somebody called "Health" gives onRep_Health. Case-folding it
	// would make two different declarations collide on one handler.
	const std::string fn = "onRep_" + varName;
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
	// onChanged_<name>(self, source, old, new), spelled like Lua's (Scripting.md:
	// one name per hook in every language), the name VERBATIM after the prefix
	// for onRep_'s reason: it is the HorizonCode variable's own name, Score gives
	// onChanged_Score. Four parameters, always — Python, unlike Lua, refuses a
	// call with more arguments than the handler takes, so the arity is the contract.
	const std::string fn = "onChanged_" + varName;
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn.c_str())) return true;

	PyObject* oldObj = pyFieldValueToObj(oldValue, 0);
	if (!oldObj) { m_lastError = takePyError(); return false; }
	PyObject* newObj = pyFieldValueToObj(newValue, 0);
	if (!newObj) { Py_DECREF(oldObj); m_lastError = takePyError(); return false; }
	// The source is an entity, so an Engine.Entity like every event's entity.
	HorizonCode::Value src = HorizonCode::Value::ofInt(static_cast<int>(source));
	src.typeName = "handle:Entity";
	PyObject* srcObj = pyFieldValueToObj(src, 0);
	if (!srcObj) { Py_DECREF(oldObj); Py_DECREF(newObj); m_lastError = takePyError(); return false; }
	PyObject* r = PyObject_CallMethod(obj, fn.c_str(), "OOO", srcObj, oldObj, newObj);
	Py_DECREF(srcObj);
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
	// Cleared first: the call answers true either way (claimed), so lastError()
	// is how ScriptContext::callRpc tells a raise from a success.
	m_lastError.clear();
	PyObject* obj = m_impl->findInstance(id);
	if (!obj || !PyObject_HasAttrString(obj, fn.c_str())) return false;

	PyObject* tuple = PyTuple_New(static_cast<Py_ssize_t>(args.size()));
	if (!tuple) { m_lastError = takePyError(); return false; }
	for (std::size_t i = 0; i < args.size(); ++i)
	{
		// An event's vector argument is an Engine.Vec3 / Engine.Vec2 (both are
		// sequences, so v[0] and x, y, z = v still work); inside a list or a
		// struct (a Contact) a vector keeps the list form.
		const bool vec = !args[i].isArray && (args[i].type == HorizonCode::PinType::Vec3 ||
		                                      args[i].type == HorizonCode::PinType::Vec2);
		PyObject* a = vec ? pyEngineVector(args[i], args[i].type) : pyFieldValueToObj(args[i], 0);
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
	// A handler that ran fine says so, even when one it triggered (a widget
	// event fired by what it did) raised in between.
	m_lastError.clear();
	return true;
}

bool PyScriptBackend::callOnUIEvent(InstanceId id, UIScriptEvent ev)
{
	// UI.Hud's entity-UI events, spelled like Lua's (Scripting.md).
	const char* fn = ev == UIScriptEvent::Click      ? "onClick" :
	                 ev == UIScriptEvent::HoverEnter ? "onHoverEnter" : "onHoverExit";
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

