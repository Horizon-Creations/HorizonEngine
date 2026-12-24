// The HorizonCode → C++ parity harness (plan §10.1): every fixture graph runs
// TWICE — interpreted (Runtime + Graph) and compiled (the class hc_codegen
// emitted at build time) — against identical mock hosts. After every driven
// step the harness asserts the two runs are indistinguishable: identical
// host-call traces (order AND count — the re-evaluation clauses live here),
// identical variable snapshots, identical function results.
#include "doctest.h"
#include "fixtures.h"      // tests/fixtures/hcodegen — the shared graphs
#include "hc_registry.h"   // generated at build time by hc_codegen
#include <HorizonCode/HorizonCodeCompiled.h>
// hc:: itself — the runtime support library generated classes are built on. The
// container helpers are function TEMPLATES, so a clause of one is only ever type
// checked where it is INSTANTIATED: the fixtures below do that by being compiled,
// and a dedicated case beside the container parity tests reaches the one clause
// no fixture graph can build (see "hc::setUnion keeps its OUTPUT a set").
#include <HorizonCode/HorizonCodeGenSupport.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <HorizonScene/EngineApi.h>
#include <Engine/Platform/Hardware.h>   // hardware_rows: the GraphicsApi enum
#include <Diagnostics/Log.h>   // addSink — the divide-by-zero case reads what reached the log
#include <Diagnostics/HardwareInfo.h>   // the hardware parity case installs a fake machine
#include <memory>
#include <algorithm>
#include <cmath>
#include <climits>   // INT_MIN: the bitwise rows' edge operand
#include <cstdio>
#include <ctime>     // localtime_r: what datetime_double's second must be
#include <map>
#include <string>
#include <vector>

using namespace HorizonCode;

namespace
{
	std::string valueStr(const Value& v)
	{
		char buf[256];
		if (v.isArray)
		{
			// Kind-tagged so a failing diff names WHAT diverged: "[…]" array,
			// "set[…]", "map[k→v, …]" in iteration order.
			if (v.kind() == HorizonCode::ContainerKind::Map)
			{
				std::string s = "map[";
				const size_t n = std::min(v.keys.size(), v.items.size());
				for (size_t i = 0; i < n; ++i)
				{
					if (i) s += ", ";
					s += valueStr(v.keys[i]) + "->" + valueStr(v.items[i]);
				}
				return s + "]";
			}
			std::string s = v.kind() == HorizonCode::ContainerKind::Set ? "set[" : "[";
			for (size_t i = 0; i < v.items.size(); ++i)
			{
				if (i) s += ", ";
				s += valueStr(v.items[i]);
			}
			return s + "]";
		}
		switch (v.type)
		{
			case PinType::Float:  std::snprintf(buf, sizeof buf, "f:%g", v.f); return buf;
			// %.17g: a trace that printed a Double with %g would call two
			// timestamps a minute apart the same value.
			case PinType::Double: std::snprintf(buf, sizeof buf, "d:%.17g", v.d); return buf;
			case PinType::Bool:   return v.b ? "b:true" : "b:false";
			case PinType::Int:    return "i:" + std::to_string(v.i);
			case PinType::String: return "s:\"" + v.s + "\"";
			case PinType::Vec2:   std::snprintf(buf, sizeof buf, "v2:(%g,%g)", v.v2.x, v.v2.y); return buf;
			case PinType::Color:  std::snprintf(buf, sizeof buf, "col:(%g,%g,%g,%g)", v.col.x, v.col.y, v.col.z, v.col.w); return buf;
			case PinType::Vec3:   std::snprintf(buf, sizeof buf, "v3:(%g,%g,%g)", v.v3.x, v.v3.y, v.v3.z); return buf;
			case PinType::Vec4:   std::snprintf(buf, sizeof buf, "v4:(%g,%g,%g,%g)", v.v4.x, v.v4.y, v.v4.z, v.v4.w); return buf;
			case PinType::Ref:    return "ref:" + std::to_string(v.ref);
			case PinType::Transform:
				std::snprintf(buf, sizeof buf, "xf:(%g,%g,%g|%g,%g,%g|%g,%g,%g)",
				              v.tpos.x, v.tpos.y, v.tpos.z, v.trot.x, v.trot.y, v.trot.z,
				              v.tscl.x, v.tscl.y, v.tscl.z);
				return buf;
			case PinType::Enum:   return "e:" + std::to_string(v.i) + "@" + v.typeName;
			case PinType::Struct:
			{
				std::string s = "st{" + v.typeName;
				for (const Value& it : v.items) s += ", " + valueStr(it);
				return s + "}";
			}
			default: return "?";
		}
	}

	// `inArray`: element Values are compared WITHOUT their typeName. The
	// interpreter fills that field inconsistently for array payloads (an enum
	// array seeded from a struct definition tags its items, one built by
	// ArrayAdd does not), so it carries no meaning there — the declared element
	// type lives on the pin. For scalars the typeName IS meaningful and is
	// compared: it is how a consumer knows WHICH enum/struct it received.
	bool valueEq(const Value& a, const Value& b, bool inArray = false)
	{
		if (a.type != b.type || a.isArray != b.isArray) return false;
		if (!a.isArray && !inArray && a.type == PinType::Struct && a.typeName != b.typeName)
			return false;
		// Enums: compared only when BOTH sides name a definition. An enum Value
		// that reaches the interpreter through a dynamic boundary (an Int event
		// arg landing on an enum pin) keeps the EMPTY typeName `coerce` gives
		// it, while generated code stamps the pin's DECLARED definition — it is
		// the one place the compiled backend knows more than the interpreter,
		// and the extra information is the correct one (a consumer needs to
		// know which enum it holds). Values, which is what anything acts on,
		// are still compared exactly.
		if (!a.isArray && !inArray && a.type == PinType::Enum &&
		    !a.typeName.empty() && !b.typeName.empty() && a.typeName != b.typeName)
			return false;
		if (a.isArray)
		{
			// The container KIND is part of the value: a set and an array with
			// the same elements are different things, and without this two
			// divergent containers would compare equal and the parity claim
			// would be fiction.
			if (a.kind() != b.kind()) return false;
			if (a.items.size() != b.items.size()) return false;
			for (size_t i = 0; i < a.items.size(); ++i)
				if (!valueEq(a.items[i], b.items[i], /*inArray=*/true)) return false;
			if (a.kind() == HorizonCode::ContainerKind::Map)
			{
				// Keys compared IN ORDER — that order IS the map's iteration
				// order, which is exactly what the two backends promise to
				// agree on. A set-comparison here would hide the divergence
				// this fixture family exists to catch.
				if (a.keyType != b.keyType) return false;
				if (a.keys.size() != b.keys.size()) return false;
				for (size_t i = 0; i < a.keys.size(); ++i)
					if (!valueEq(a.keys[i], b.keys[i], /*inArray=*/true)) return false;
			}
			return true;
		}
		if (a.type == PinType::Struct)
		{
			// Fields are matched positionally, which IS the layout contract:
			// a struct Value's items are in definition order (§3.4).
			if (a.items.size() != b.items.size()) return false;
			for (size_t i = 0; i < a.items.size(); ++i)
				if (!valueEq(a.items[i], b.items[i])) return false;
			return true;
		}
		switch (a.type)
		{
			case PinType::Float:  return a.f == b.f;   // bit-exact parity
			case PinType::Double: return a.d == b.d;
			case PinType::Bool:   return a.b == b.b;
			case PinType::Int:    return a.i == b.i;
			case PinType::String: return a.s == b.s;
			case PinType::Vec2:   return a.v2 == b.v2;
			case PinType::Color:  return a.col == b.col;
			case PinType::Vec3:   return a.v3 == b.v3;
			case PinType::Vec4:   return a.v4 == b.v4;
			case PinType::Ref:    return a.ref == b.ref;
			case PinType::Transform:
				return a.tpos == b.tpos && a.trot == b.trot && a.tscl == b.tscl;
			case PinType::Enum:   return a.i == b.i;   // int-backed on both sides
			default: return false;
		}
	}

	// One backend's world: a Runtime + recording mock host. Both backends get an
	// identical twin so their traces must line up call for call.
	const CompiledClassEntry* findCompiled(const std::string& key);

	struct World
	{
		Runtime rt;
		InstanceId id = 0;
		std::vector<std::string> trace;
		std::map<std::pair<int, std::string>, Value> props;
		int widgetCounter = 0;
		bool useCompiled = false;   // this world instantiates classes compiled

		HostBindings host()
		{
			HostBindings h;
			h.getProperty = [this](InstanceId, int elem, const std::string& prop) -> Value
			{
				trace.push_back("getProp " + std::to_string(elem) + " " + prop);
				auto it = props.find({ elem, prop });
				return it != props.end() ? it->second : Value{};
			};
			h.setProperty = [this](InstanceId, int elem, const std::string& prop, const Value& v)
			{
				trace.push_back("setProp " + std::to_string(elem) + " " + prop + " = " + valueStr(v));
				props[{ elem, prop }] = v;
			};
			h.showSelf = [this](InstanceId) { trace.push_back("showSelf"); };
			h.hideSelf = [this](InstanceId) { trace.push_back("hideSelf"); };
			return h;
		}

		void bindServices()
		{
			Runtime::Services s;
			s.createWidget = [this](const std::string& path, const SpawnValues& spawn) -> int
			{
				const int wid = 100 + ++widgetCounter;
				// The Expose on Spawn values are part of what the call means,
				// so both paths have to hand over the same ones (§6.6).
				std::string sv;
				for (const SpawnValue& v : spawn) sv += " " + v.name + "=" + valueStr(v.value);
				trace.push_back("createWidget " + path + sv + " -> " + std::to_string(wid));
				return wid;
			};
			s.showWidget    = [this](int wid) { trace.push_back("showWidget " + std::to_string(wid)); };
			s.hideWidget    = [this](int wid) { trace.push_back("hideWidget " + std::to_string(wid)); };
			s.destroyWidget = [this](int wid) { trace.push_back("destroyWidget " + std::to_string(wid)); };
			// Create Object instantiates the class in THIS world's backend and
			// fires "Construct" — the same shape as the app's svc.createObject.
			s.createObject  = [this](const std::string& path,
			                         const float* pos, const float* rot) -> uint32_t
			{
				InstanceId nid = 0;
				// The class identity travels with the instance in BOTH worlds,
				// exactly as the apps' svc.createObject does it. Without it the
				// interpreted side would have no class to compare a Cast
				// against while the compiled side reads its own classKey() —
				// and the two would disagree for reasons the fixture never
				// intended to test.
				ClassIdentity cls;
				for (const auto& src : hcfix::all())
					if (src.key == path) { cls = { src.key, src.baseClass }; break; }
				if (useCompiled)
				{
					if (const CompiledClassEntry* e = findCompiled(path))
						nid = rt.addCompiled(CompiledPtr(e->create(), CompiledDeleter{ e->destroy }),
						                     {}, cls);
				}
				else
				{
					for (auto& src : hcfix::all())
						if (src.key == path) { nid = rt.add(std::move(src.graph), {}, cls); break; }
				}
				// Placement joins the traced text only when a pin is actually
				// wired, so the two backends have to agree on WHICH pins were
				// wired as well as on the values. Every fixture leaves them
				// unwired, so this line is unchanged for all of them.
				std::string place;
				auto vec = [](const float* v)
				{ return "(" + std::to_string(v[0]) + "," + std::to_string(v[1]) + ","
				         + std::to_string(v[2]) + ")"; };
				if (pos) place += " at " + vec(pos);
				if (rot) place += " rot " + vec(rot);
				trace.push_back("createObject " + path + place + " -> " + std::to_string(nid));
				if (nid) rt.fireEvent(nid, "Construct");
				return nid;
			};
			s.destroyObject = [this](uint32_t ref)
			{
				trace.push_back("destroyObject " + std::to_string(ref));
				rt.destroy(ref);
			};
			s.callApi = [this](InstanceId, const std::string& id_,
			                   const std::vector<Value>& args) -> std::vector<Value>
			{
				// The REAL registry against a null-world Ctx (its null tolerance
				// makes every call well-defined and deterministic) — args AND
				// results are recorded, so dispatch counts, coerced argument
				// values and returned values must all match across backends.
				std::string t = "callApi " + id_ + "(";
				for (size_t i = 0; i < args.size(); ++i)
				{
					if (i) t += ", ";
					t += valueStr(args[i]);
				}
				std::vector<Value> r;
				if (const HE::impl::ApiFn* fn = HE::impl::find(id_))
				{
					HE::impl::Ctx ctx;
					r = fn->invoke(ctx, args);
				}
				t += ") -> (";
				for (size_t i = 0; i < r.size(); ++i)
				{
					if (i) t += ", ";
					t += valueStr(r[i]);
				}
				trace.push_back(t + ")");
				return r;
			};
			rt.setServices(std::move(s));
		}
	};

	const CompiledClassEntry* findCompiled(const std::string& key)
	{
		int count = 0;
		const CompiledClassEntry* entries = hcgen::classes(&count);
		for (int i = 0; i < count; ++i)
			if (key == entries[i].key) return &entries[i];
		return nullptr;
	}

	// Both backends of one fixture, driven in lockstep.
	struct ParityPair
	{
		World interp, comp;
		CompiledInstance* compInst = nullptr;   // the compiled side, by pointer

		explicit ParityPair(const std::string& key)
		{
			HE::hccg::ClassSource src;
			bool found = false;
			for (auto& s : hcfix::all())
				if (s.key == key) { src = std::move(s); found = true; break; }
			REQUIRE(found);

			comp.useCompiled = true;
			interp.bindServices();
			comp.bindServices();
			// Both worlds get the GameInstance, each in its own backend: it is
			// the one reference generated code resolves without a lookup, so it
			// has to be present for that path to be exercised at all.
			{
				for (auto& s : hcfix::all())
					if (s.key == "__game_instance__")
					{ interp.rt.setGameInstance(std::move(s.graph)); break; }
				if (const CompiledClassEntry* gi = findCompiled("__game_instance__"))
					comp.rt.setGameInstanceCompiled(
						CompiledPtr(gi->create(), CompiledDeleter{ gi->destroy }));
			}
			const ClassIdentity cls{ src.key, src.baseClass, src.chain };
			// The interpreted side gets the CHAIN as levels, root first — the
			// fixture's `graph` is one class's own level now, exactly like the
			// compiled side, where the ancestry is C++ inheritance. Building it
			// here is what makes the two comparable at all for a derived class.
			{
				std::vector<Graph> levels;
				for (auto a = src.chain.rbegin(); a != src.chain.rend(); ++a)
				{
					bool have = false;
					for (auto& s : hcfix::all())
						if (s.key == *a) { levels.push_back(std::move(s.graph)); have = true; break; }
					REQUIRE(have);   // a fixture chain must be complete
				}
				levels.push_back(std::move(src.graph));
				interp.id = interp.rt.addLevels(std::move(levels), interp.host(), cls);
			}

			const CompiledClassEntry* entry = findCompiled(key);
			REQUIRE(entry != nullptr);
			CompiledPtr owned(entry->create(), CompiledDeleter{ entry->destroy });
			compInst = owned.get();   // kept so a test can call its hooks directly
			comp.id = comp.rt.addCompiled(std::move(owned), comp.host(), cls);
			REQUIRE(comp.id != 0);
		}

		// A trace without the rows generated code calls DIRECTLY: those never
		// pass Services::callApi on the compiled side (HE::impl::<group>::<fn>
		// through HorizonEngineApi.h), so only the interpreter would record
		// them. What they did is compared through their effects instead (the
		// variables below, and test_hc_codegen_world.cpp against a real world).
		// Rows still dispatched (Thunk rows) stay in, on both sides.
		static std::vector<std::string> dispatchedOnly(const std::vector<std::string>& trace)
		{
			std::vector<std::string> out;
			for (const std::string& t : trace)
			{
				if (t.rfind("callApi ", 0) == 0)
				{
					const size_t open = t.find('(');
					if (HE::hccg::callsDirectly(t.substr(8, open == std::string::npos
					                                            ? std::string::npos : open - 8)))
						continue;
				}
				out.push_back(t);
			}
			return out;
		}

		void checkParity()
		{
			// Host-call traces: order and count must match exactly.
			const std::vector<std::string> ti = dispatchedOnly(interp.trace);
			const std::vector<std::string> tc = dispatchedOnly(comp.trace);
			REQUIRE(ti.size() == tc.size());
			for (size_t i = 0; i < ti.size(); ++i)
			{
				INFO("trace entry ", i);
				CHECK(ti[i] == tc[i]);
			}
			// Variable stores.
			const auto si = interp.rt.variablesSnapshot(interp.id);
			const auto sc = comp.rt.variablesSnapshot(comp.id);
			REQUIRE(si.size() == sc.size());
			for (const auto& [name, vi] : si)
			{
				INFO("variable ", name, ": interp=", valueStr(vi),
				     " compiled=", sc.count(name) ? valueStr(sc.at(name)) : "<missing>");
				REQUIRE(sc.count(name) == 1);
				CHECK(valueEq(vi, sc.at(name)));
			}
			// Property end states.
			REQUIRE(interp.props.size() == comp.props.size());
			for (const auto& [k, vi] : interp.props)
			{
				INFO("property ", k.first, ".", k.second);
				REQUIRE(comp.props.count(k) == 1);
				CHECK(valueEq(vi, comp.props.at(k)));
			}
		}

		void fire(const std::string& ev, int elem = 0, const Value& arg = {}, bool compare = true)
		{
			interp.rt.fireEvent(interp.id, ev, elem, arg);
			comp.rt.fireEvent(comp.id, ev, elem, arg);
			if (compare) checkParity();
		}

		// Advance latent flow (Delay) on both backends in lockstep.
		// `unscaledDt` < 0 means "one clock for both kinds of Delay", which is
		// what a caller with no time scale (most of these tests) means.
		void update(float dt, bool compare = true, float unscaledDt = -1.0f)
		{
			interp.rt.update(dt, unscaledDt);
			comp.rt.update(dt, unscaledDt);
			if (compare) checkParity();
		}

		void reseed()
		{
			interp.rt.reseedVariables(interp.id);
			comp.rt.reseedVariables(comp.id);
			checkParity();
		}

		// Returns the interpreted result row (after asserting it equals the
		// compiled one, incl. the success flag).
		std::pair<bool, std::vector<Value>> call(const std::string& fn, bool requirePublic,
		                                         const std::vector<Value>& args = {})
		{
			std::vector<Value> ri, rc;
			const bool bi = interp.rt.callFunction(interp.id, fn, requirePublic, args, &ri);
			const bool bc = comp.rt.callFunction(comp.id, fn, requirePublic, args, &rc);
			CHECK(bi == bc);
			REQUIRE(ri.size() == rc.size());
			for (size_t i = 0; i < ri.size(); ++i)
			{
				INFO("result ", i, ": interp=", valueStr(ri[i]), " compiled=", valueStr(rc[i]));
				CHECK(valueEq(ri[i], rc[i]));
			}
			checkParity();
			return { bi, ri };
		}

		Value var(const std::string& name) { return interp.rt.getVariable(interp.id, name); }

		// Snapshot-compare a SECONDARY instance (e.g. one Create Object made) —
		// ids line up because both worlds mint them identically.
		void checkInstance(InstanceId other)
		{
			CHECK(interp.rt.alive(other) == comp.rt.alive(other));
			const auto si = interp.rt.variablesSnapshot(other);
			const auto sc = comp.rt.variablesSnapshot(other);
			REQUIRE(si.size() == sc.size());
			for (const auto& [name, vi] : si)
			{
				INFO("instance ", other, " variable ", name);
				REQUIRE(sc.count(name) == 1);
				CHECK(valueEq(vi, sc.at(name)));
			}
		}
	};
}

TEST_CASE("codegen parity: flow_branch_sequence")
{
	ParityPair p("fix/flow_branch_sequence");
	p.fire("Run");
	CHECK(p.var("trace").s == "ATB");   // Then0 (A, branch True) fully before Then1 (B)
	p.fire("SetFlag", 0, Value::ofBool(false));
	p.fire("Run");
	CHECK(p.var("trace").s == "ATBAFB");
}

TEST_CASE("codegen parity: coerce_matrix")
{
	ParityPair p("fix/coerce_matrix");
	// A number → Bool wire from before the rule got strict: still "not zero".
	p.fire("LegacyWire");
	CHECK(p.var("bOut").b == true);
	p.fire("Defaults");
	CHECK(p.var("fOut").f == 1.0f);   // Bool(true) default on a Float pin
	CHECK(p.var("iOut").i == 3);      // Float(3.9) truncates on an Int pin
	CHECK(p.var("bOut").b == true);   // Int(2) on a Bool pin
	CHECK(p.var("sOut").s == "");     // Float on a String pin → zero value
	p.fire("ArgF", 0, Value::ofInt(5));
	CHECK(p.var("fOut").f == 5.0f);
	p.fire("ArgF", 0, Value::ofString("x"));
	CHECK(p.var("fOut").f == 0.0f);   // inconvertible arg → zero
	p.fire("ArgB", 0, Value::ofFloat(2.0f));
	CHECK(p.var("bOut").b == true);
	p.fire("ArgB", 0, Value::ofFloat(0.0f));
	CHECK(p.var("bOut").b == false);

	// Vector ↔ colour. checkParity() has already compared both backends value
	// for value (including the PinType tag); these pin down WHICH value.
	p.fire("Vectors");
	CHECK(p.var("v3FromColor").v3 == glm::vec3(1.0f, 2.0f, 3.0f));   // w dropped
	CHECK(p.var("v4FromVec3").v4 == glm::vec4(1.0f, 2.0f, 3.0f, 0.0f));   // vector pad
	CHECK(p.var("colorFromVec3").col == glm::vec4(1.0f, 2.0f, 3.0f, 1.0f)); // opaque pad
	CHECK(p.var("v3FromVec4").v3 == glm::vec3(5.0f, 6.0f, 7.0f));
	CHECK(p.var("v3FromFloat").v3 == glm::vec3(0.0f));   // inconvertible → null vector
}

TEST_CASE("codegen parity: math_ops")
{
	ParityPair p("fix/math_ops");
	p.fire("Calc");
	CHECK(p.var("add").f == 3.0f);
	CHECK(p.var("sub").f == -3.5f);
	CHECK(p.var("mul").f == 4.5f);
	CHECK(p.var("d0").f == 0.0f);     // divide by zero → 0
	CHECK(p.var("d1").f == 2.5f);
	CHECK(p.var("gt").b == true);
	CHECK(p.var("lt").b == false);
	CHECK(p.var("eq").b == true);     // |0.3000001 - 0.3| < 1e-6
	CHECK(p.var("lg").b == true);     // And(Not(false), Or(false, true))
	CHECK(p.var("str").s == "3.5x");  // %g + Concat
}

namespace
{
	// What reached the log at Warning or worse, for the divide-by-zero case:
	// the parity harness compares values and host traces, not log lines, and a
	// silent 0 is exactly what this case is about.
	struct LogLines
	{
		static std::vector<std::pair<HE::LogLevel, std::string>> s_seen;
		int sink = 0;
		LogLines()
		{
			s_seen.clear();
			sink = HE::Log::addSink([](const HE::Log::Record& r, void*)
			{
				if (r.level < HE::LogLevel::Warning) return;
				const std::string msg = r.message ? r.message : "";
				// The log's own fold note ("(previous message repeated N more
				// times)") arrives at the FOLDED record's level, i.e. as an
				// Error here, whenever a distinct line releases it — that is
				// bookkeeping, not a line a backend said.
				if (msg.rfind("(previous message repeated", 0) == 0) return;
				s_seen.push_back({ r.level, msg });
			}, nullptr);
		}
		~LogLines() { HE::Log::removeSink(sink); }
		int count(const char* needle, HE::LogLevel atLeast) const
		{
			int n = 0;
			for (const auto& [lvl, msg] : s_seen)
				if (lvl >= atLeast && msg.find(needle) != std::string::npos) ++n;
			return n;
		}
	};
	std::vector<std::pair<HE::LogLevel, std::string>> LogLines::s_seen;
}

TEST_CASE("codegen parity: math_ops — Divide by zero is an error on BOTH backends, once each, same text")
{
	// fix/math_ops has d0 = Divide(5, 0) and d1 = Divide(5, 2). The 0 result
	// was always parity; that it is SAID is what a packaged build used to lack
	// (the emitted C++ returned 0.0f in the zero branch). The two backends are
	// fired one after the other with a distinct line in between: the log folds
	// identical consecutive records (Log.cpp), and the sink never sees a fold.
	ParityPair p("fix/math_ops");
	LogLines seen;
	// …and one BEFORE the first fire too: the plain math_ops case above already
	// logged this very line, and the fold spans test cases.
	HE_LOG_INFO(HorizonCode, "before the interpreted backend");
	p.interp.rt.fireEvent(p.interp.id, "Calc");
	REQUIRE(seen.count("HorizonCode: Divide by zero — the result is 0", HE::LogLevel::Error) == 1);
	HE_LOG_INFO(HorizonCode, "between the two backends");
	p.comp.rt.fireEvent(p.comp.id, "Calc");
	CHECK(seen.count("HorizonCode: Divide by zero — the result is 0", HE::LogLevel::Error) == 2);
	// Exactly one per backend: d1 (the non-zero divisor) said nothing, and
	// nothing else in the fixture warns.
	CHECK(seen.count("", HE::LogLevel::Warning) == 2);
	p.checkParity();
	CHECK(p.var("d0").f == 0.0f);
	CHECK(p.var("d1").f == 2.5f);
}

TEST_CASE("codegen: Divide lowers its zero branch onto hc::divideByZero, never a bare 0")
{
	// The text check beside the parity run: the compiled fixture above proves
	// the helper is CALLED (the log line), this one pins WHERE it comes from,
	// so a future emitter that inlines `0.0f` again is caught by name.
	using NT = HorizonCode::NodeType;
	using PT = HorizonCode::PinType;
	hcfix::Fx f;
	f.var("q", PT::Float);
	const int ev = f.event("Go");
	const int n = f.op(NT::Divide);
	f.data(f.constF(1.0f), 0, n, 0);
	f.data(f.constF(0.0f), 0, n, 1);
	const int s = f.setVar("q", PT::Float);
	f.data(n, 0, s, 0);
	f.exec(ev, s);

	HE::hccg::Options opt;
	HE::hccg::Result r = HE::hccg::generate({ f.done("divide_zero") }, opt);
	REQUIRE(r.ok);
	REQUIRE(r.fallbacks.empty());
	std::string all;
	for (const auto& file : r.files) all += file.contents;
	CHECK(all.find("hc::divideByZero()") != std::string::npos);
	CHECK(all.find(": 0.0f; }())") == std::string::npos);
}

TEST_CASE("codegen: an engine call saved before its row gained a parameter keeps its wires")
{
	// Net.Session.host gained `joinCode`. A node saved before that mirrors two
	// inputs, so its `ok` was wired at the pin that is the new input today.
	using NT = HorizonCode::NodeType;
	using PT = HorizonCode::PinType;
	auto generated = [](bool oldNode)
	{
		hcfix::Fx f;
		f.var("ok", PT::Bool);
		const int ev = f.event("Go");
		const int host = f.engineCall("Net.Session.host");
		if (oldNode) f.g.findNode(host)->params.pop_back();
		f.data(f.constI(4711), 0, host, 0);
		f.data(f.constS("Anna"), 0, host, 1);
		const int s = f.setVar("ok", PT::Bool);
		f.data(host, 0, s, 0);
		f.exec(ev, host);
		f.exec(host, s);
		HE::hccg::Options opt;
		HE::hccg::Result r = HE::hccg::generate({ f.done("host_call") }, opt);
		REQUIRE(r.ok);
		REQUIRE(r.fallbacks.empty());
		std::string all;
		for (const auto& file : r.files) all += file.contents;
		return all;
	};
	const std::string now = generated(false);
	CHECK(now.find("Net::Session::host(") != std::string::npos);
	CHECK(generated(true) == now);
}

TEST_CASE("HE::impl::math::mod: a zero divisor is an error, a non-zero one is silent")
{
	// One row behind the Modulo node (both backends), Engine.Core.Math.mod in Lua
	// and in Python — so the check lives on the function, not on a graph.
	LogLines seen;
	CHECK(HE::impl::math::mod(7.0f, 3.0f) == 1.0f);
	CHECK(seen.count("", HE::LogLevel::Warning) == 0);
	CHECK(HE::impl::math::mod(7.0f, 0.0f) == 0.0f);   // 0, not NaN
	CHECK(seen.count("Core.Math.mod: modulo by zero", HE::LogLevel::Error) == 1);
}

TEST_CASE("codegen parity: bitwise_ops — Int bit operations, full 32-bit patterns, guarded shifts")
{
	// Six registry rows, one EngineCall each; fire() already compared every
	// callApi trace line (args AND results) across the backends, so the
	// interpreter and the compiled class agreed on each value. The checks
	// below pin WHAT they agreed on: a wrong-but-identical result (a Float
	// detour rounding 0x5A5A5A5A, a logical instead of an arithmetic right
	// shift) would pass parity and fail here.
	ParityPair p("fix/bitwise_ops");
	p.fire("Calc");
	CHECK(p.var("andv").i == 173017680);     // 0x5A5A5A5A & 0x0FF00FF0, above 2^24
	CHECK(p.var("orv").i == 305419896);      // 0x12345678
	CHECK(p.var("xorv").i == -16);           // -1 ^ 0x0F
	CHECK(p.var("notv").i == -6);            // ~5
	CHECK(p.var("shl").i == 48);             // 3 << 4
	CHECK(p.var("shlTop").i == INT_MIN);     // 1 << 31 lands in the sign bit
	CHECK(p.var("shlBig").i == 0);           // count 32: everything shifted out
	CHECK(p.var("shlNeg").i == -4);          // count -1 → shiftRight(-8, 1)
	CHECK(p.var("shr").i == 0);              // 0x7FFFFFFF >> 31
	CHECK(p.var("shrNeg").i == -4);          // arithmetic: -8 >> 1
	CHECK(p.var("shrBig").i == 0);           // count 40 on a positive value
	CHECK(p.var("shrBigNeg").i == -1);       // count 40 on a negative value
	CHECK(p.var("shrCountNeg").i == 48);     // count -4 → shiftLeft(3, 4)
	// Thirteen pure calls, thirteen dispatches per backend — no caching, no
	// extra reads, and every one went through the registry seam.
	const auto isBit = [](const std::string& t) { return t.rfind("callApi Core.Math.", 0) == 0; };
	CHECK(std::count_if(p.interp.trace.begin(), p.interp.trace.end(), isBit) == 13);
}

TEST_CASE("codegen parity: vector_ops")
{
	ParityPair p("fix/vector_ops");
	p.fire("Build");

	CHECK(p.var("x2").f == 1.5f);
	CHECK(p.var("y2").f == -2.5f);

	CHECK(p.var("x3").f == 3.0f);
	CHECK(p.var("y3").f == 4.0f);
	CHECK(p.var("z3").f == -5.0f);
	// Make Vector 3 leaves W at zero — read back through a Break Vector 4.
	CHECK(p.var("w3drop").f == 0.0f);

	CHECK(p.var("x4").f == 0.25f);
	CHECK(p.var("y4").f == 0.5f);
	CHECK(p.var("z4").f == 0.75f);
	CHECK(p.var("w4").f == 1.25f);

	CHECK(p.var("rad").f == doctest::Approx(3.14159265f).epsilon(1e-5));
	CHECK(p.var("deg").f == doctest::Approx(180.0f).epsilon(1e-5));
	CHECK(p.var("roundTrip").f == doctest::Approx(57.5f).epsilon(1e-5));

	// Vector maths, built from Make Vector 3 and read back through Break.
	CHECK(p.var("len3").f  == doctest::Approx(5.0f));            // |(3,4,0)|
	CHECK(p.var("dist3").f == doctest::Approx(std::sqrt(29.0f)));// |(3,4,-2)|
	CHECK(p.var("dot").f   == doctest::Approx(0.0f));            // perpendicular
	CHECK(p.var("nx").f    == doctest::Approx(0.6f));            // 3/5
	CHECK(p.var("cz").f    == doctest::Approx(-6.0f));           // cross y
}

TEST_CASE("codegen parity: variables")
{
	ParityPair p("fix/variables");
	p.fire("Mut");
	p.fire("Mut");
	CHECK(p.var("f").f == 3.5f);          // 1.5 + 1 + 1
	// Pass-through re-evaluates the Value INPUT at read time — after the 2nd
	// Mut set f to 3.5, the re-read computes f + 1 again.
	CHECK(p.var("copied").f == 4.5f);
	CHECK(p.var("ghostRead").i == 42);    // undeclared set-then-get
	CHECK(p.var("arrF").items.size() == 5);
}

TEST_CASE("codegen parity: reroutes are transparent in both backends")
{
	// A knot in an exec wire runs what follows; a knot (and a chain of two) in
	// a data wire carries the value, fans out, and carries an array. The
	// generator has to inline through it — ParityPair REQUIREs the compiled
	// class exists, so an emitter fallback here would fail before any CHECK.
	ParityPair p("fix/reroutes");
	p.fire("Go");
	CHECK(p.var("f").f == 3.5f);      // 2.5 through two knots, + 1
	CHECK(p.var("g").f == 2.5f);      // the same knot, fanned out
	CHECK(p.var("n").i == 3);         // Array<Float> through a knot → length
	CHECK(p.var("hits").i == 1);      // two exec knots in a row reach the end
	p.fire("Go");
	CHECK(p.var("hits").i == 2);
}

TEST_CASE("codegen parity: functions_basic")
{
	ParityPair p("fix/functions_basic");
	auto [ok1, r1] = p.call("Sum", true, { Value::ofFloat(5), Value::ofFloat(6) });
	CHECK(ok1);
	REQUIRE(r1.size() == 1);
	CHECK(r1[0].f == 11.0f);
	auto [ok2, r2] = p.call("Sum", true, { Value::ofFloat(5) });   // missing arg → typed default
	CHECK(ok2);
	CHECK(r2[0].f == 5.0f);
	auto [ok3, r3] = p.call("Pick", true, { Value::ofFloat(1) });
	CHECK(ok3);
	CHECK(r3[0].s == "pos");
	auto [ok4, r4] = p.call("Pick", true, { Value::ofFloat(-1) });
	CHECK(ok4);
	CHECK(r4[0].s == "neg");
	// A Return inside a Sequence arm ends only ITS chain: arm 1 still runs (the
	// side effect happens) and its own Return overwrites the result.
	auto [okE, rE] = p.call("Early", true, { Value::ofFloat(0) });
	CHECK(okE);
	REQUIRE(rE.size() == 1);
	CHECK(rE[0].f == 2.0f);               // arm 1's Return wins, not arm 0's
	CHECK(p.var("sec").f == 7.0f);        // arm 1 ran at all

	auto [okPriv, _] = p.call("Secret", true);    // private + requirePublic → refused
	CHECK_FALSE(okPriv);
	auto [okPriv2, __] = p.call("Secret", false);
	CHECK(okPriv2);
	CHECK(p.var("sec").f == 1.0f);
	auto [okMiss, ___] = p.call("Nope", true);
	CHECK_FALSE(okMiss);
	p.fire("UseSum");
	CHECK(p.var("out").f == 7.0f);
}

TEST_CASE("codegen parity: functions_recursive (per-run exec cache across frames)")
{
	ParityPair p("fix/functions_recursive");
	auto [ok, r] = p.call("R", true, { Value::ofFloat(2) });
	CHECK(ok);
	REQUIRE(r.size() == 1);
	// The S-call cache is per RUN: after the innermost frame it holds S(0)=1,
	// so every accumulation reads 1 → sum walks 1, 2, 3. A per-invocation cache
	// would read 21/11 in the outer frames — the RunState decision (§5.4).
	CHECK(r[0].f == 3.0f);
	CHECK(p.var("sum").f == 3.0f);
}

TEST_CASE("codegen parity: foreach_arrays")
{
	ParityPair p("fix/foreach_arrays");
	p.fire("Loop");
	CHECK(p.var("total").f == 18.0f);      // 5+6+7
	CHECK(p.var("count").i == 3);
	CHECK(p.var("afterElem").f == 7.0f);   // last iteration persists after Done
	CHECK(p.var("afterIdx").i == 2);
	p.fire("Ops");
	REQUIRE(p.var("built").items.size() == 2);
	CHECK(p.var("built").items[1].f == 2.0f);
	REQUIRE(p.var("mod").items.size() == 3);   // {9, 7, 42} after set/insert-clamp/remove
	CHECK(p.var("mod").items[0].f == 9.0f);
	CHECK(p.var("mod").items[2].f == 42.0f);
	CHECK(p.var("has6").b == true);
	CHECK(p.var("idx7").i == 2);
	CHECK(p.var("oob").f == 0.0f);             // out-of-range Get → element default
	p.fire("Nested");
	CHECK(p.var("nestedSum").f == 324.0f);     // (5+6+7)^2
}

TEST_CASE("codegen parity: containers (Set/Map, and their ITERATION ORDER)")
{
	// Every p.fire() ends in checkParity(), which compares the two backends'
	// WHOLE variable snapshots through valueEq — and valueEq now compares the
	// container kind and, for a map, the keys IN ORDER. So a hash-backed or
	// sorted generated container fails there, at the fire, before any assertion
	// below is even reached. What p.var() then reads is the interpreted side of
	// a pair already proven identical; the checks below pin down WHICH value
	// that is.
	ParityPair p("fix/containers");

	p.fire("SetOps");
	// Adding "b" twice left it at its FIRST position, and "c" behind "a".
	const Value tags = p.var("tags");
	CHECK(tags.kind() == HorizonCode::ContainerKind::Set);
	REQUIRE(tags.items.size() == 3);
	CHECK(tags.items[0].s == "b");
	CHECK(tags.items[1].s == "a");
	CHECK(tags.items[2].s == "c");
	// Removing the MIDDLE element keeps the order of the rest.
	const Value after = p.var("tagsAfter");
	REQUIRE(after.items.size() == 2);
	CHECK(after.items[0].s == "b");
	CHECK(after.items[1].s == "c");
	const Value arr = p.var("tagsArr");
	CHECK(arr.kind() == HorizonCode::ContainerKind::Array);
	REQUIRE(arr.items.size() == 2);
	CHECK(arr.items[0].s == "b");
	CHECK(p.var("tagCount").i == 3);
	CHECK(p.var("hasA").b == false);
	CHECK(p.var("clearedTags").i == 0);

	p.fire("MapOps");
	// "b" was written twice: it keeps slot 0 and takes the LAST value.
	const Value keys = p.var("keys");
	REQUIRE(keys.items.size() == 2);
	CHECK(keys.items[0].s == "b");
	CHECK(keys.items[1].s == "a");
	const Value vals = p.var("vals");
	REQUIRE(vals.items.size() == 2);
	CHECK(vals.items[0].i == 3);       // updated in place, not appended
	CHECK(vals.items[1].i == 2);
	CHECK(p.var("hitB").i == 3);
	CHECK(p.var("missZ").i == -1);     // absent key → the Default pin
	const Value keysAfter = p.var("keysAfter");
	REQUIRE(keysAfter.items.size() == 1);
	CHECK(keysAfter.items[0].s == "a");
	CHECK(p.var("stillHasB").b == false);
	CHECK(p.var("emptyLen").i == 0);   // an unwired Map input is an EMPTY map
	CHECK(p.var("clearedLen").i == 0);

	p.fire("Iterate");
	// The seeded declarations: the set's duplicate collapsed to its first
	// occurrence, and both containers iterate in the order they were AUTHORED —
	// "zeta" before "alpha", which sorting would have reversed.
	CHECK(p.var("setOrder").s == "zetaalpha");
	CHECK(p.var("mapOrder").s == "zeta9alpha1");

	p.fire("EnumContainers");
	const Value moods = p.var("moods");
	REQUIRE(moods.items.size() == 2);  // Angry added twice
	CHECK(moods.items[0].i == 5);      // Angry, inserted first
	CHECK(moods.items[1].i == 0);      // Calm — NOT sorted ahead of it
	const Value moodHp = p.var("moodHp");
	REQUIRE(moodHp.keys.size() == 2);
	CHECK(moodHp.keys[0].i == 5);
	CHECK(moodHp.keys[1].i == 1);
	CHECK(p.var("angryHp").i == 11);
}

TEST_CASE("codegen: the container conversions and set algebra lower onto hc:: helpers")
{
	// This case READS the emitted text; it does not compile it — the parity case
	// right below (fix/containers, events SetAlgebra / MapPairs / EnumAlgebra) is
	// what compiles these eight nodes and runs them against the interpreter. What
	// is left for this one is the thing a green build does NOT tell you: expr()'s
	// default arm throws FallbackError, so a node with no emitter case does not
	// fail the build — it silently ships the whole class interpreted, and every
	// "parity" assertion about it would then be comparing the interpreter with
	// itself. `fallbacks.empty()` is that guard, and the helper names below say
	// WHICH lowering was chosen.
	//
	// The graph goes through Fx::done()'s JSON round trip on the way, so it also
	// pins that the eight new display names resolve back to their node types.
	using NT = HorizonCode::NodeType;
	using PT = HorizonCode::PinType;
	hcfix::Fx f;
	f.setVarDecl("fromArr", PT::String);
	f.setVarDecl("uni", PT::String);
	f.setVarDecl("inter", PT::String);
	f.setVarDecl("diff", PT::String);
	f.mapVarDecl("built", PT::String, PT::Int);
	f.mapVarDecl("pruned", PT::String, PT::Int);
	f.arrVar("bk", PT::String, {});
	f.arrVar("bv", PT::Int, {});
	f.var("foundKey", PT::String);
	f.var("found", PT::Bool);

	// Two source sets and the two source arrays every op below reads.
	auto strArray = [&f](std::initializer_list<const char*> items)
	{
		int prev = f.arrayOp(NT::ArrayMake, PT::String);
		for (const char* s : items)
		{
			const int add = f.arrayOp(NT::ArrayAdd, PT::String);
			f.data(prev, 0, add, 0);
			f.data(f.constS(s), 0, add, 1);
			prev = add;
		}
		return prev;
	};
	auto strSet = [&f](std::initializer_list<const char*> items)
	{
		int prev = f.setOp(NT::SetMake, PT::String);
		for (const char* s : items)
		{
			const int add = f.setOp(NT::SetAdd, PT::String);
			f.data(prev, 0, add, 0);
			f.data(f.constS(s), 0, add, 1);
			prev = add;
		}
		return prev;
	};
	const int arrA = strArray({ "b", "a", "b" });
	const int setA = strSet({ "b", "a" });
	const int setB = strSet({ "c", "a" });
	const int keysA = strArray({ "a", "b" });
	int valsA = f.arrayOp(NT::ArrayMake, PT::Int);
	for (const int v : { 1, 2 })
	{
		const int add = f.arrayOp(NT::ArrayAdd, PT::Int);
		f.data(valsA, 0, add, 0);
		f.data(f.constI(v), 0, add, 1);
		valsA = add;
	}

	const int ev = f.event("Ops");
	int prevExec = ev;
	auto store = [&f, &prevExec](int sink) { f.exec(prevExec, sink); prevExec = sink; };

	const int fromArr = f.setOp(NT::SetFromArray, PT::String);
	f.data(arrA, 0, fromArr, 0);
	{ const int s = f.setSetVar("fromArr", PT::String); f.data(fromArr, 0, s, 0); store(s); }

	const NT algebra[] = { NT::SetUnion, NT::SetIntersect, NT::SetDifference };
	const char* algebraVar[] = { "uni", "inter", "diff" };
	for (int i = 0; i < 3; ++i)
	{
		const int op = f.setOp(algebra[i], PT::String);
		f.data(setA, 0, op, 0);
		f.data(setB, 0, op, 1);
		const int s = f.setSetVar(algebraVar[i], PT::String);
		f.data(op, 0, s, 0);
		store(s);
	}

	const int built = f.mapOp(NT::MapFromArrays, PT::String, PT::Int);
	f.data(keysA, 0, built, 0);
	f.data(valsA, 0, built, 1);
	{ const int s = f.setMapVar("built", PT::String, PT::Int); f.data(built, 0, s, 0); store(s); }

	const int brk = f.mapOp(NT::MapBreak, PT::String, PT::Int);
	f.data(built, 0, brk, 0);
	{ const int s = f.setVar("bk", PT::String, true); f.data(brk, 0, s, 0); store(s); }
	{ const int s = f.setVar("bv", PT::Int, true);    f.data(brk, 1, s, 0); store(s); }

	const int find = f.mapOp(NT::MapFindByValue, PT::String, PT::Int);
	f.data(built, 0, find, 0);
	f.data(f.constI(2), 0, find, 1);
	{ const int s = f.setVar("foundKey", PT::String); f.data(find, 0, s, 0); store(s); }
	{ const int s = f.setVar("found", PT::Bool);      f.data(find, 1, s, 0); store(s); }

	const int prune = f.mapOp(NT::MapRemoveByValue, PT::String, PT::Int);
	f.data(built, 0, prune, 0);
	f.data(f.constI(2), 0, prune, 1);
	{ const int s = f.setMapVar("pruned", PT::String, PT::Int); f.data(prune, 0, s, 0); store(s); }

	HE::hccg::Options opt;   // Interpret: a fallback would still leave ok true…
	HE::hccg::Result r = HE::hccg::generate({ f.done("container_ops") }, opt);
	REQUIRE(r.ok);
	// …so THIS is the assertion. A missing emitter case lands here, named.
	std::string why;
	for (const auto& fb : r.fallbacks) why += fb.reason + "; ";
	CHECK_MESSAGE(r.fallbacks.empty(), "the class did not compile: ", why);

	std::string all;
	for (const auto& file : r.files) all += file.contents;
	for (const char* helper : { "hc::setFromArray(", "hc::setUnion(", "hc::setIntersect(",
	                            "hc::setDifference(", "hc::mapFromArrays(",
	                            "hc::mapFindByValue(", "hc::mapFoundByValue(",
	                            "hc::mapRemoveByValue(" })
		CHECK_MESSAGE(all.find(helper) != std::string::npos, "not emitted: ", helper);
	// Break Map has no helper of its own — it lowers onto the very two Map Keys
	// and Map Values use, which is what keeps one truncation rule in the build.
	CHECK(all.find("hc::mapKeys(") != std::string::npos);
	CHECK(all.find("hc::mapValues(") != std::string::npos);
}

TEST_CASE("codegen parity: containers, the conversions and the set/map algebra")
{
	// The eight nodes above, this time GENERATED, COMPILED and RUN. That is the
	// difference that matters: hc::setFromArray & co. are function TEMPLATES, so
	// their bodies are only fully type checked where they are instantiated — the
	// generated class is what instantiates them, and this is where its answers are
	// held against the interpreter's.
	//
	// The same fixture class as the ordering case above (its own events), because
	// the generated classes are listed by NAME in tests/CMakeLists.txt: a new
	// fixture class would be generated and never compiled.
	//
	// Every p.fire() ends in checkParity(), which compares the WHOLE variable
	// snapshot through valueEq — container kind included, map keys IN ORDER. So a
	// divergence fails at the fire, before any assertion below is reached; the
	// checks then pin down WHICH value the two backends agreed on.
	ParityPair p("fix/containers");

	p.fire("SetAlgebra");
	// Array → Set. "c" and "a" each appear twice in the source array; each keeps
	// its FIRST position, and the result is not in sorted order.
	const Value fromArr = p.var("fromArr");
	CHECK(fromArr.kind() == HorizonCode::ContainerKind::Set);
	REQUIRE(fromArr.items.size() == 3);
	CHECK(fromArr.items[0].s == "c");
	CHECK(fromArr.items[1].s == "a");
	CHECK(fromArr.items[2].s == "b");
	// A = {b, a, e}, B = {c, a, d}. The union is A's order, then only what B adds
	// — and "a", which BOTH hold, appears exactly once, at A's position.
	const Value uni = p.var("uni");
	CHECK(uni.kind() == HorizonCode::ContainerKind::Set);
	REQUIRE(uni.items.size() == 5);
	CHECK(uni.items[0].s == "b");
	CHECK(uni.items[1].s == "a");
	CHECK(uni.items[2].s == "e");
	CHECK(uni.items[3].s == "c");
	CHECK(uni.items[4].s == "d");
	CHECK(p.var("uniLen").i == 5);
	const Value inter = p.var("inter");
	REQUIRE(inter.items.size() == 1);
	CHECK(inter.items[0].s == "a");
	// A \ B and B \ A are different answers, each in ITS left operand's order.
	const Value diffAB = p.var("diffAB");
	REQUIRE(diffAB.items.size() == 2);
	CHECK(diffAB.items[0].s == "b");
	CHECK(diffAB.items[1].s == "e");
	const Value diffBA = p.var("diffBA");
	REQUIRE(diffBA.items.size() == 2);
	CHECK(diffBA.items[0].s == "c");
	CHECK(diffBA.items[1].s == "d");
	// A ∪ A is A — a set, not A twice.
	const Value uniSelf = p.var("uniSelf");
	REQUIRE(uniSelf.items.size() == 3);
	CHECK(uniSelf.items[0].s == "b");
	CHECK(uniSelf.items[2].s == "e");
	// The conversion composed with the algebra: {c,a,b} ∪ {c,a,d}.
	const Value uniChain = p.var("uniChain");
	REQUIRE(uniChain.items.size() == 4);
	CHECK(uniChain.items[0].s == "c");
	CHECK(uniChain.items[1].s == "a");
	CHECK(uniChain.items[2].s == "b");
	CHECK(uniChain.items[3].s == "d");

	p.fire("MapPairs");
	// Keys ["b","a","b","z"] against values [1,2,3]: "z" has no value so it is
	// not a pair at all, and the repeated "b" keeps slot 0 while taking the LAST
	// value — the very {b→3, a→2} the Map Set chain in `containers` builds.
	const Value built = p.var("built");
	CHECK(built.kind() == HorizonCode::ContainerKind::Map);
	REQUIRE(built.keys.size() == 2);
	REQUIRE(built.items.size() == 2);
	CHECK(built.keys[0].s == "b");
	CHECK(built.items[0].i == 3);
	CHECK(built.keys[1].s == "a");
	CHECK(built.items[1].i == 2);
	// Break Map: index-parallel, in the map's order.
	const Value bk = p.var("bk");
	const Value bv = p.var("bv");
	CHECK(bk.kind() == HorizonCode::ContainerKind::Array);
	REQUIRE(bk.items.size() == 2);
	REQUIRE(bv.items.size() == 2);
	CHECK(bk.items[0].s == "b");
	CHECK(bk.items[1].s == "a");
	CHECK(bv.items[0].i == 3);
	CHECK(bv.items[1].i == 2);
	// …and the way back, which is the direction the pair was missing: Break Map's
	// two arrays fed straight into Make Map From Arrays give the same map back.
	// They can: the truncation and the repeated key were resolved on the way IN,
	// so what comes out of a Break is already clean.
	const Value round = p.var("roundTrip");
	REQUIRE(round.keys.size() == 2);
	REQUIRE(round.items.size() == 2);
	CHECK(round.keys[0].s == "b");
	CHECK(round.items[0].i == 3);
	CHECK(round.keys[1].s == "a");
	CHECK(round.items[1].i == 2);
	// The reverse lookup, hit and miss. A miss answers with the KEY type's zero
	// (the variable was seeded "untouched", so this says the node really wrote).
	CHECK(p.var("foundKey").s == "a");
	CHECK(p.var("found").b == true);
	CHECK(p.var("missKey").s == "");
	CHECK(p.var("missFound").b == false);
	// One value under two keys: found answers with the FIRST of them…
	CHECK(p.var("dupFirst").s == "x");
	// …and Remove By Value drops BOTH pairs, survivors keeping their order.
	const Value pruned = p.var("pruned");
	REQUIRE(pruned.keys.size() == 1);
	REQUIRE(pruned.items.size() == 1);
	CHECK(pruned.keys[0].s == "w");
	CHECK(pruned.items[0].i == 8);
	CHECK(p.var("prunedLen").i == 1);
	// A value nothing holds removes nothing — not "the first pair" or "all".
	const Value kept = p.var("prunedMiss");
	REQUIRE(kept.keys.size() == 3);
	CHECK(kept.keys[0].s == "x");
	CHECK(kept.keys[2].s == "w");

	p.fire("EnumAlgebra");
	// The same nodes with an int-backed element/key type, whose boxing at the
	// Value boundary is a different path than String's.
	const Value moodsFromArr = p.var("moodsFromArr");
	REQUIRE(moodsFromArr.items.size() == 2);   // Angry, Calm, Angry
	CHECK(moodsFromArr.items[0].i == 5);       // Angry kept its FIRST position…
	CHECK(moodsFromArr.items[1].i == 0);       // …and Calm was NOT sorted ahead of it
	const Value moodUnion = p.var("moodUnion");
	REQUIRE(moodUnion.items.size() == 3);
	CHECK(moodUnion.items[0].i == 5);          // Angry
	CHECK(moodUnion.items[1].i == 0);          // Calm
	CHECK(moodUnion.items[2].i == 1);          // Happy — only B had it
	const Value moodMap = p.var("moodMap");
	REQUIRE(moodMap.keys.size() == 2);
	REQUIRE(moodMap.items.size() == 2);
	CHECK(moodMap.keys[0].i == 5);
	CHECK(moodMap.items[0].i == 11);
	CHECK(moodMap.keys[1].i == 1);
	CHECK(moodMap.items[1].i == 22);
	CHECK(p.var("moodKey").i == 1);            // Happy holds 22
	CHECK(p.var("moodFound").b == true);
}

TEST_CASE("hc::setUnion keeps its OUTPUT a set, including A's own duplicates")
{
	// The one clause of the eight that the parity harness above cannot reach, and
	// the reason it is asserted directly instead of by a fixture:
	//
	// every path that CONSTRUCTS an hc::Set dedupes — hc::setAdd, hc::setFromArray,
	// hc::rawSet at a Value boundary, and a seeded default (HcCodegen emits it
	// through HorizonCode::variableDefaultValue, which runs dedupeSetItems). So no
	// graph this harness can build hands setUnion an A that carries a duplicate,
	// and with a clean A a union that copies A wholesale answers identically.
	//
	// It is still a clause the interpreter states (HorizonCode.cpp filters A
	// against the OUTPUT, not just B), and hc::Set is an aggregate — anything that
	// hands one in, a hand-written C++ caller or a future boundary that forgets to
	// dedupe, can carry duplicates. Built here the only way that reaches it, in the
	// very shape HcCodegen's valueLit emits for a seeded set.
	const hc::Set<std::string> a{ hc::Array<std::string>{ "b", "a", "b", "e" } };
	const hc::Set<std::string> b{ hc::Array<std::string>{ "c", "a", "d", "c" } };

	const hc::Set<std::string> u = hc::setUnion(a, b);
	REQUIRE(u.items.size() == 5);
	CHECK(u.items[0] == "b");   // A's order, and "b" ONCE despite arriving twice
	CHECK(u.items[1] == "a");
	CHECK(u.items[2] == "e");
	CHECK(u.items[3] == "c");   // then what only B has, in B's order, "c" once
	CHECK(u.items[4] == "d");

	// The other two already filtered A; asserted alongside so the three stay one
	// rule rather than three implementations that happen to agree.
	const hc::Set<std::string> i = hc::setIntersect(a, b);
	REQUIRE(i.items.size() == 1);
	CHECK(i.items[0] == "a");
	const hc::Set<std::string> d = hc::setDifference(a, b);
	REQUIRE(d.items.size() == 2);
	CHECK(d.items[0] == "b");
	CHECK(d.items[1] == "e");
}

TEST_CASE("codegen parity: events_multi (order, elem filter, shared per-fire cache)")
{
	ParityPair p("fix/events_multi");
	p.fire("Ping", 0);                      // only handler A (elem 0 = any)
	CHECK(p.var("trace").s == "a");
	CHECK(p.var("wRef").ref == 0);          // handler B never ran
	p.fire("Ping", 2);                      // A then B, sharing one run's cache
	CHECK(p.var("trace").s == "aab");
	CHECK(p.var("wRef").ref == 102);        // B read A's fresh CreateWidget ref
	// Expose on Spawn: B's own Create Widget hands over the wired pin and the
	// one with a value on the node, in pin order — and nothing for the pin left
	// alone. Both sides spell it alike (checkParity); this pins down WHAT they
	// spell, so two paths that both dropped the values would not pass.
	auto hasSpawnCall = [](const std::vector<std::string>& t)
	{
		for (const std::string& e : t)
			if (e.find("createWidget Content/UI/W.hasset score=") == 0)
				return e.find(" title=") != std::string::npos &&
				       e.find("tint") == std::string::npos;
		return false;
	};
	CHECK(hasSpawnCall(p.interp.trace));
	CHECK(hasSpawnCall(p.comp.trace));
	p.fire("Tick", 0, Value::ofFloat(1.5f));
	p.fire("Tick", 0, Value::ofFloat(2.0f));
	CHECK(p.var("tickSum").f == 3.5f);
}

TEST_CASE("codegen parity: widget_props")
{
	ParityPair p("fix/widget_props");
	p.fire("UI");
	CHECK(p.var("got").f == 0.5f);          // set → get round-trips the host map
	CHECK(p.var("copied").s == "hi");       // Set-property pass-through
	// (opacity ends at 0.25: the reference step below overwrites the 0.5.)
	CHECK(p.interp.props.at({ 4, "text" }).s == "hi");
	// showSelf/hideSelf both recorded (order asserted by the trace comparison).
	CHECK(std::count(p.interp.trace.begin(), p.interp.trace.end(), "showSelf") == 1);
	CHECK(std::count(p.interp.trace.begin(), p.interp.trace.end(), "hideSelf") == 1);
	// Through element references (Get Element → Get/Set (Ref)), both sides.
	CHECK(p.var("viaRef").s == "hi");
	CHECK(p.var("opRef").f == 0.25f);
	CHECK(p.interp.props.at({ 3, "opacity" }).f == 0.25f);
	CHECK(p.comp.props.at({ 3, "opacity" }).f == 0.25f);
}

TEST_CASE("codegen parity: limits_smoke (both sides abort cleanly, §3.6)")
{
	ParityPair p("fix/limits_smoke");
	// 20^3 body iterations ≫ 4096 steps: the abort points differ by design
	// (sharpened, not exact) — the assertion is only clean termination.
	p.fire("Burn", 0, {}, /*compare=*/false);
	CHECK(p.interp.rt.alive(p.interp.id));
	CHECK(p.comp.rt.alive(p.comp.id));
}

TEST_CASE("codegen parity: engine_pure_multiout (dispatch per data-out read)")
{
	ParityPair p("fix/engine_pure_multiout");
	p.fire("Query");
	// A pure EngineCall re-dispatches at EVERY read: 4 raycast reads (incl. the
	// same output twice) + 1 math.sin — the trace comparison in fire() already
	// asserted order/count/args/results across backends; pin the counts here.
	const auto isRaycast = [](const std::string& t) { return t.rfind("callApi Physics.Query.raycast", 0) == 0; };
	CHECK(std::count_if(p.interp.trace.begin(), p.interp.trace.end(), isRaycast) == 4);
	CHECK(p.var("hit").b == false);   // null world → deterministic miss
	CHECK(p.var("hit2").b == false);
	CHECK(p.var("sinv").f == std::sin(0.5f));
}

TEST_CASE("codegen parity: animator_sync")
{
	// A sync graph is fired from inside the animation phase, once per animated
	// character. A compiled/interpreted divergence here would show up as a
	// character animating differently in the shipped game than in the editor —
	// which is about the hardest difference there is to chase, because both
	// halves look right on their own.
	ParityPair p("fix/animator_sync");
	p.fire("Update", 0, Value::ofFloat(0.016f));

	// The seam is what matters: same calls, same arguments, same order. Against
	// a null world both backends get 0 back, and both must agree on that too.
	CHECK(p.var("wrote").f == 0.0f);
	const auto isSet = [](const std::string& t) { return t.rfind("callApi Animation.Animator.setParam", 0) == 0; };
	CHECK(std::count_if(p.interp.trace.begin(), p.interp.trace.end(), isSet) == 1);
}

TEST_CASE("codegen parity: sequence_transport")
{
	ParityPair p("fix/sequence_transport");
	p.fire("Skip");

	// Every row once, in the graph's order, with the same arguments on both
	// sides (fire() compared the traces). Against a null world the answers are
	// the neutral ones, and both backends must agree on those as well.
	const char* rows[] = { "Animation.Sequence.play", "Animation.Sequence.setTime", "Animation.Sequence.time",
	                       "Animation.Sequence.duration", "Animation.Sequence.isPlaying",
	                       "Animation.Sequence.bindSlot", "Animation.Sequence.pause", "Animation.Sequence.stop" };
	size_t at = 0;
	for (const char* id : rows)
	{
		const std::string head = std::string("callApi ") + id + "(";
		const auto it = std::find_if(p.interp.trace.begin() + at, p.interp.trace.end(),
		                             [&](const std::string& t) { return t.rfind(head, 0) == 0; });
		CHECK_MESSAGE(it != p.interp.trace.end(), id);
		if (it != p.interp.trace.end()) at = size_t(it - p.interp.trace.begin()) + 1;
	}
	CHECK(p.var("started").b == false);
	CHECK(p.var("t").f == 0.0f);
	CHECK(p.var("len").f == 0.0f);
	CHECK(p.var("playing").b == false);

	// The end comes back through the ordinary notify handler, picked by name.
	p.fire("OnAnimationNotify", 0, Value::ofString("Footstep"));
	p.fire("OnAnimationNotify", 0, Value::ofString("SequenceFinished"));
	CHECK(p.var("finished").f == 1.0f);
	CHECK(p.var("other").f == 1.0f);
}

TEST_CASE("codegen parity: datetime_double (epoch seconds on Double pins, no narrowing)")
{
	ParityPair p("fix/datetime_double");
	p.fire("Query");   // variables + callApi traces compared bit-exact across backends

	const double T = hcfix::kFixEpoch;
	const std::time_t tt = static_cast<std::time_t>(T);
	std::tm parts{};
#ifdef _WIN32
	localtime_s(&parts, &tt);
#else
	localtime_r(&tt, &parts);
#endif
	// Negative control for the fixture itself: T is only a probe if a float
	// cannot hold it. If this ever fails, pick an epoch that is not a multiple
	// of 128 — the checks below would pass even on Float pins.
	REQUIRE(static_cast<double>(static_cast<float>(T)) != T);
	const std::time_t tf = static_cast<std::time_t>(static_cast<float>(T));
	std::tm partsF{};
#ifdef _WIN32
	localtime_s(&partsF, &tf);
#else
	localtime_r(&tf, &partsF);
#endif
	REQUIRE(partsF.tm_sec != parts.tm_sec);

	// BEFORE THE CHANGE (Float pins): 20, the second of 1758800000.
	CHECK(p.var("sec").i  == parts.tm_sec);
	CHECK(p.var("sec2").i == parts.tm_sec);
	char two[4];
	std::snprintf(two, sizeof two, "%02d", parts.tm_sec);
	CHECK(p.var("text").s == two);
	CHECK(p.var("stamp").type == PinType::Double);
	CHECK(p.var("stamp").d == T);
	// Narrowing still happens where a graph asks for a Float — the same way on
	// both sides (fire() compared it bit-exact), and to the float nearest T.
	CHECK(p.var("narrow").f == static_cast<float>(T));
	// The engine saw the whole number: the argument travels as a Double.
	const auto sawT = [](const std::string& t)
	{ return t.rfind("callApi Core.DateTime.second(d:1758800007)", 0) == 0; };
	CHECK(std::count_if(p.interp.trace.begin(), p.interp.trace.end(), sawT) == 2);
}

TEST_CASE("codegen parity: input_rumble (the writing input rows reach the sink identically)")
{
	// A recording sink behind an open gate: what the pads would be told. Both
	// backends fire into the SAME sink, one after the other.
	struct Call { char kind; float a, b; uint32_t ms; };
	std::vector<Call> calls;
	HE::impl::input::setRumbleSink({
		[&](float a, float b, uint32_t ms) { calls.push_back({ 'r', a, b, ms }); return true; },
		[&](float a, float b, uint32_t ms) { calls.push_back({ 't', a, b, ms }); return true; },
		[&]()                              { calls.push_back({ 's', 0.0f, 0.0f, 0 }); } });
	HE::impl::input::setRumbleGate(true, false);

	ParityPair p("fix/input_rumble");
	p.fire("Buzz");   // traces + variables compared across backends

	CHECK(p.var("ok").b);
	CHECK(p.var("okTriggers").b);
	// Interpreter first, compiled second, each: rumble, triggers, stop.
	REQUIRE(calls.size() == 6);
	for (size_t base : { size_t(0), size_t(3) })
	{
		INFO("backend starting at call ", base);
		CHECK(calls[base].kind == 'r');
		CHECK(calls[base].a == 0.5f);
		CHECK(calls[base].b == 1.0f);
		CHECK(calls[base].ms == 250);
		CHECK(calls[base + 1].kind == 't');
		CHECK(calls[base + 1].a == 0.25f);
		CHECK(calls[base + 1].b == 0.75f);
		CHECK(calls[base + 1].ms == 0);   // 0 s = until stopped
		CHECK(calls[base + 2].kind == 's');
	}

	HE::impl::input::setRumbleGate(false, false);
	HE::impl::input::setRumbleSink({});
}

TEST_CASE("codegen parity: input_rebind (the rebinding rows reach the service identically)")
{
	// A recording service in place of a session's PlayerHost. Both backends
	// call into the SAME one, one after the other.
	std::vector<std::string> calls;
	HE::impl::input::setBindingService({
		[&](const std::string& a, const std::string& d, size_t) { calls.push_back("begin " + a + " " + d); return true; },
		[&](size_t) { calls.push_back("cancel"); },
		[&](size_t) { calls.push_back("busy?"); return true; },
		[&](size_t) { calls.push_back("conflict?"); return std::string("Crouch, Use"); },
		[&](const std::string& a, const std::string& d, size_t) { calls.push_back("name " + a + " " + d); return std::string("Left Mouse Button"); },
		[&](size_t) { calls.push_back("reset"); },
		[&](size_t) { calls.push_back("save"); return true; } });

	ParityPair p("fix/input_rebind");
	p.fire("Rebind");   // traces + variables compared across backends

	CHECK(p.var("ok").b);
	CHECK(p.var("busy").b);
	CHECK(p.var("name").s == "Left Mouse Button");
	REQUIRE(p.var("conflict").items.size() == 2);   // the host's ", "-joined text, as a list
	CHECK(p.var("conflict").items[1].s == "Use");
	CHECK(p.var("saved").b);
	const std::vector<std::string> one = {
		"begin Jump gamepad", "busy?", "name Fire keyboard", "conflict?", "cancel", "reset", "save" };
	REQUIRE(calls.size() == one.size() * 2);
	for (size_t i = 0; i < one.size(); ++i)
	{
		INFO("call ", i);
		CHECK(calls[i] == one[i]);                  // interpreter
		CHECK(calls[one.size() + i] == one[i]);     // compiled
	}

	HE::impl::input::setBindingService({});
}

TEST_CASE("codegen parity: player_settings (the settings rows reach one store identically)")
{
	// A recording host in place of an application. The fixture ends with
	// resetToDefaults, so the compiled run starts where the interpreted one did.
	HE::impl::settings::resetToDefaults();
	std::vector<std::string> calls;
	HE::impl::settings::Host host;
	host.stickDeadzone = 0.15f;
	host.vsync         = true;
	host.applyStickDeadzone = [&](float dz) { calls.push_back("dz " + std::to_string(dz)); };
	host.applyVSync         = [&](bool on) { calls.push_back(on ? "vsync on" : "vsync off"); };
	host.applyDisplay       = [&](HE::WindowMode m, const std::optional<HE::impl::settings::DisplayMode>&)
	{ calls.push_back(m == HE::WindowMode::Fullscreen ? "full on" : "full off"); };
	host.buses              = [] { return std::vector<std::string>{ "Music" }; };
	host.applyVolume = [&](const std::string& bus, std::optional<float> v)
	{ calls.push_back("vol " + bus + (v ? " " + std::to_string(*v) : " project")); };
	HE::impl::settings::install(std::move(host));
	calls.clear();   // install's own start-up apply is not the fixture's

	ParityPair p("fix/player_settings");
	p.fire("Apply");

	CHECK(p.var("dz").f == doctest::Approx(0.25f));
	CHECK(p.var("scale").f == doctest::Approx(1.5f));
	CHECK(p.var("invert").b);
	CHECK(p.var("mouse").f == doctest::Approx(2.0f));
	CHECK_FALSE(p.var("vsync").b);
	CHECK(p.var("mode").i == 2);   // Settings.Display.WindowMode::Fullscreen
	CHECK(p.var("music").f == doctest::Approx(0.5f));

	const std::vector<std::string> one = {
		"dz " + std::to_string(0.25f), "vsync off", "full on", "vol Music " + std::to_string(0.5f),
		// Settings.reset: every hook back to the base, the bus to the project's.
		"dz " + std::to_string(0.15f), "vsync on", "full off", "vol Music project" };
	REQUIRE(calls.size() == one.size() * 2);
	for (size_t i = 0; i < one.size(); ++i)
	{
		INFO("call ", i);
		CHECK(calls[i] == one[i]);                  // interpreter
		CHECK(calls[one.size() + i] == one[i]);     // compiled
	}

	// Settings.save may have written into whatever sandbox an earlier case
	// left set; take the key back out so no later case loads it.
	HE::impl::Ctx ctx;
	HE::impl::prefs::remove(ctx, HE::impl::settings::kPrefsKey);
	HE::impl::settings::uninstall();
}

TEST_CASE("codegen parity: hardware_rows (the hardware rows read one module identically)")
{
    struct Restore { ~Restore() { HE::setHardwareProvider(nullptr); } } restore;
    struct Fake final : HE::HardwareProvider
    {
        HE::HardwareInfo detect() override
        {
            HE::HardwareInfo h;
            h.cpuName = "Parity CPU"; h.cpuCores = 8; h.cpuThreads = 16; h.ramTotalMB = 32768; h.osName = "Parity OS";
            return h;
        }
        uint64_t freeMemoryMB() override { return 1; }
        bool     onBattery() override    { return false; }
    };
    HE::setHardwareProvider(std::make_shared<Fake>());
    HE::GpuInfo gpu; gpu.name = "Parity GPU"; gpu.vramMB = 12010; gpu.api = "Vulkan";
    HE::setGpuInfo(gpu);
    HE::DisplayInfo disp; disp.width = 1920; disp.height = 1080; disp.refreshHz = 144.0f; disp.scale = 1.0f;
    HE::setDisplayInfo(disp);

    ParityPair p("fix/hardware_rows");
    p.fire("Apply");

    CHECK(p.var("cpu").s == "Parity CPU");
    CHECK(p.var("threads").i == 16);
    CHECK(p.var("ram").i == 32768);
    CHECK(p.var("gpu").s == "Parity GPU");
    CHECK(p.var("vram").i == 12010);
    CHECK(p.var("hz").f == doctest::Approx(144.0f));
    CHECK(p.var("api").i == static_cast<int>(Engine::Platform::Hardware::GraphicsApi::Vulkan));
    CHECK(p.var("byName").s == "Parity OS");
}

TEST_CASE("codegen parity: quality_settings (the quality rows reach one store identically)")
{
	HE::impl::settings::resetToDefaults();
	// A recording host: what the application would be told to draw with.
	std::vector<std::string> calls;
	HE::impl::settings::Host host;
	host.baseGraphics.textureQuality = 2;
	host.applyQuality = [&](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings& s)
	{
		calls.push_back(std::string(HE::qualityPresetName(g.preset)) + " tex " + std::to_string(g.textureQuality)
		                + " shadow " + std::to_string(s.resolution) + (g.enabled ? " on" : " off"));
	};
	HE::impl::settings::install(std::move(host));
	calls.clear();

	ParityPair p("fix/quality_settings");
	p.fire("Apply");

	// Low, then textureQuality 1 over it: no longer a preset, so Custom (4), and
	// the value reads back as set.
	CHECK(p.var("preset").i == 4);
	CHECK(p.var("tex").f == doctest::Approx(1.0f));

	const std::vector<std::string> one = {
		"Low tex 0 shadow 1024 on",       // setLevel(Overall, Low)
		"Custom tex 1 shadow 1024 on",    // setValue(textureQuality, 1)
		"Custom tex 2 shadow 2048 off",   // Settings.reset: the base, as it was handed over
	};
	REQUIRE(calls.size() == one.size() * 2);
	for (size_t i = 0; i < one.size(); ++i)
	{
		INFO("call ", i);
		CHECK(calls[i] == one[i]);                  // interpreter
		CHECK(calls[one.size() + i] == one[i]);     // compiled
	}
	HE::impl::settings::uninstall();
	HE::impl::settings::resetToDefaults();
}

TEST_CASE("codegen parity: quality_levels (the Settings enums, interpreted and compiled)")
{
	HE::impl::settings::resetToDefaults();
	std::vector<std::string> calls;
	HE::impl::settings::Host host;
	host.applyQuality = [&](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings& s)
	{
		calls.push_back("tex " + std::to_string(g.textureQuality) + " shadow " + std::to_string(s.resolution));
	};
	HE::impl::settings::install(std::move(host));
	calls.clear();

	ParityPair p("fix/quality_levels");
	p.fire("Apply");
	// Textures set to Low, read back as Low, and the Switch on the enum took its
	// "low" branch: the same in both halves.
	CHECK(p.var("route").s == "low");

	p.fire("Shadows");
	// Set Quality Level (Shadows, Ultra) then Get Quality Level (Shadows): Ultra = 3.
	CHECK(p.var("shadows").i == 3);

	// fire() runs the interpreted half and then the compiled one for each event, so the
	// host heard: Apply (interpreted), Apply (compiled), Shadows (interpreted),
	// Shadows (compiled). Textures stay Low from the first event on.
	const std::vector<std::string> expected = {
		"tex 0 shadow 2048", "tex 0 shadow 2048", "tex 0 shadow 4096", "tex 0 shadow 4096" };
	REQUIRE(calls.size() == expected.size());
	for (size_t i = 0; i < expected.size(); ++i)
	{
		INFO("call ", i);
		CHECK(calls[i] == expected[i]);
	}
	HE::impl::settings::uninstall();
	HE::impl::settings::resetToDefaults();
}

TEST_CASE("codegen parity: player_slots (the local-player rows read one table identically)")
{
	// Three local players, as PlayerHost would register them.
	HE::impl::player::setControllers({ 11u, 22u, 33u });

	ParityPair p("fix/player_slots");
	p.fire("Who");

	CHECK(p.var("second").ref == 22u);
	CHECK(p.var("beyond").ref == 0u);   // no player 10
	CHECK(p.var("count").i == 3);

	HE::impl::player::clear();
}

TEST_CASE("codegen parity: engine_exec_cached (one dispatch, cached reads, save round-trip)")
{
	ParityPair p("fix/engine_exec_cached");
	p.fire("Roll");
	// Exec EngineCalls dispatch exactly once; both value reads hit the cache.
	const auto isValue = [](const std::string& t) { return t.rfind("callApi Core.Random.value", 0) == 0; };
	CHECK(std::count_if(p.interp.trace.begin(), p.interp.trace.end(), isValue) == 1);
	CHECK(p.var("v1").f == p.var("v1b").f);
	// The seed arg coerced Float(42.7) → Int(42) — visible in the trace.
	REQUIRE(!p.interp.trace.empty());
	CHECK(p.interp.trace[0] == "callApi Core.Random.setSeed(i:42) -> ()");
	// save v2: with no active save the set fails and the get returns its
	// default (-1) — identically on both backends. The VALUE round-trip lives
	// in test_engine_api's save-v2 cases.
	CHECK(p.var("saved").f == -1.0f);
}

TEST_CASE("codegen parity: refs_objects (create/destroy, external access, warn paths)")
{
	ParityPair p("fix/refs_objects");
	p.fire("Spawn");
	const uint32_t obj = p.var("obj").ref;
	CHECK(obj != 0);
	p.checkInstance(obj);
	CHECK(p.interp.rt.getVariable(obj, "constructed").f == 1.0f);   // Construct fired

	// The fixture WIRES Create Object's Location and Rotation, so the placement
	// has to reach the host. checkParity() alone cannot say this: it compares the
	// two backends against each other, and two backends that both dropped the
	// placement would agree perfectly. Assert the text so the check is not
	// vacuous — this is also the only place the codegen's wired branch (a named
	// `const glm::vec3` per pin, so its address can be taken) is exercised.
	{
		const auto it = std::find_if(p.interp.trace.begin(), p.interp.trace.end(),
			[](const std::string& t){ return t.rfind("createObject ", 0) == 0; });
		REQUIRE(it != p.interp.trace.end());
		CHECK(it->find(" at (10.000000,2.500000,-7.000000)") != std::string::npos);
		CHECK(it->find(" rot (0.000000,90.000000,0.000000)") != std::string::npos);
	}

	p.fire("Poke");
	p.checkInstance(obj);
	CHECK(p.var("seen").f == 50.0f);    // Set (Ref) → Get (Ref) round trip
	CHECK(p.var("left").f == 30.0f);    // Damage(20) on hp 50
	CHECK(p.var("sneak").f == 0.0f);    // private member → warn + zero
	CHECK(p.interp.rt.getVariable(obj, "hp").f == 30.0f);   // private Heal refused

	p.fire("NullPoke");
	CHECK(p.var("nseen").f == 0.0f);    // null target → error log + zero

	p.fire("Who");
	CHECK(p.var("meRef").ref == p.interp.id);   // GetSelf
	// The harness registers a GameInstance in both worlds (see ParityPair), and
	// both mint ids identically — checkParity has already compared the two.
	CHECK(p.var("giRef").ref != 0);

	p.fire("Kill");
	CHECK_FALSE(p.interp.rt.alive(obj));
	CHECK_FALSE(p.comp.rt.alive(obj));
	p.checkInstance(obj);   // both dead → both empty
}

TEST_CASE("codegen parity: casts (the DIRECT lowerings agree with the interpreter)")
{
	// The fixtures are generated with OnFailure::Stop, so the compiled side here
	// is not using the hc::castRef seam at all: an exact HorizonCode class
	// lowers to hc::as<T> (a pointer comparison) and an engine base class to
	// hc::castBase (resolveCompiled + baseClassKey). That fast path is only
	// sound if it answers exactly what Runtime::instanceIsA answers, and this is
	// the case that proves it — without it the optimization would be untested.
	ParityPair p("fix/casts");
	p.fire("Spawn");
	const uint32_t obj = p.var("obj").ref;
	CHECK(obj != 0);
	p.checkInstance(obj);

	p.fire("Go");
	// Every marker is wired onto the branch the cast is EXPECTED to take, so a
	// wrong answer stops the chain and leaves the rest at zero.
	CHECK(p.var("exact").f == 1.0f);   // exact class          → hc::as<T>
	CHECK(p.var("base").f  == 1.0f);   // its own engine base  → hc::castBase
	CHECK(p.var("up").f    == 1.0f);   // Entity, up the chain → hc::castBase
	CHECK(p.var("side").f  == 1.0f);   // Player     → Failure
	CHECK(p.var("other").f == 1.0f);   // a different class    → Failure
	CHECK(p.var("null").f  == 1.0f);   // Ref 0                → Failure
	// The Success branch hands the SAME reference through, not a fresh one.
	CHECK(p.var("gotRef").ref == obj);
}

TEST_CASE("codegen parity: a derived class is a derived class in C++ too")
{
	// The interpreted side runs two graph LEVELS; the compiled side is one
	// object of a class that derives from another. Every clause of "what
	// inheritance means" has to come out the same on both.
	ParityPair p("fix/inherit_derived");

	// 1. An override REPLACES: Construct is declared in both, and only the
	//    derived one may run (baseOnly would be 1 if the base's had).
	p.compInst->onConstruct();
	p.interp.rt.fireConstruct(p.interp.id);
	p.checkParity();
	CHECK(p.var("mine").f == 5.0f);
	CHECK(p.var("baseOnly").f == 0.0f);

	// 2. An inherited variable is ONE variable: the derived handler writes the
	//    base's `hits`, and the base's default for `hp` is visible here.
	CHECK(p.var("hp").f == 100.0f);
	p.fire("Ping");
	CHECK(p.var("hits").f == 99.0f);

	// 3. What the derived class does NOT handle still reaches the base.
	p.fire("Pong");
	CHECK(p.var("hits").f == 109.0f);

	// 4. A call to an inherited PUBLIC function runs it, results and all; a call
	//    to a private one reaches nothing (both are in the "Go" chain).
	p.fire("Go");
	CHECK(p.var("hp").f   == 70.0f);
	CHECK(p.var("left").f == 70.0f);
	CHECK(p.var("secret").f == 0.0f);   // private to the base — not callable

	// 5. A Cast to the BASE class succeeds. One exact class tag per class cannot
	//    answer that, so this is the case the chain-aware lowering exists for.
	p.fire("Check");
	CHECK(p.var("isBase").f == 1.0f);

	// 6. The name-keyed seam reaches the whole chain — this is what the Runtime
	//    (and the garbage collector, through the same table) actually uses.
	CHECK(p.comp.rt.getVariable(p.comp.id, "hp").f == 70.0f);
	p.comp.rt.setVariable(p.comp.id, "hp", Value::ofFloat(5.0f));
	p.interp.rt.setVariable(p.interp.id, "hp", Value::ofFloat(5.0f));
	p.checkParity();

	// 7. Reseeding resets the base's variables as well as the derived one's —
	//    the base's own reseed is the only thing that can reach them.
	p.reseed();
	CHECK(p.var("hp").f == 100.0f);
	CHECK(p.var("mine").f == 0.0f);
}

TEST_CASE("codegen parity: Input Action nodes route their own chains")
{
	// The one entry node with more than one chain — Pressed and Released are
	// separate bodies reached from the same node, so an off-by-one in the
	// generated dispatch would run the wrong one rather than nothing.
	ParityPair p("fix/input_actions");

	p.fire("Input.Jump.Pressed", 42);
	CHECK(p.var("downs").f == doctest::Approx(1.0f));
	CHECK(p.var("ups").f   == doctest::Approx(0.0f));
	CHECK(p.var("who").ref == 42u);   // the Player pin: the elem the host fired it with
	p.fire("Input.Jump.Pressed");
	p.fire("Input.Jump.Released");
	CHECK(p.var("downs").f == doctest::Approx(2.0f));
	CHECK(p.var("ups").f   == doctest::Approx(1.0f));

	// The axis chain, and its value off the event argument.
	p.fire("Input.Move.Axis", 0, Value::ofFloat(0.5f));
	CHECK(p.var("axis").f == doctest::Approx(0.5f));
	p.fire("Input.Move.Axis", 0, Value::ofFloat(-1.0f));
	CHECK(p.var("axis").f == doctest::Approx(-1.0f));

	// A TWO-dimensional axis: its own event name, and a Vec2 all the way
	// through. Coercing it to a Float anywhere would leave one component or a
	// zero, which is exactly what a separate name exists to prevent.
	p.fire("Input.Look.Axis2D", 0, Value::ofVec2(glm::vec2(2.0f, -3.0f)));
	CHECK(p.var("look").v2.x == doctest::Approx(2.0f));
	CHECK(p.var("look").v2.y == doctest::Approx(-3.0f));
	// …and it does NOT answer to the one-dimensional name.
	p.fire("Input.Look.Axis", 0, Value::ofFloat(7.0f));
	CHECK(p.var("look").v2.x == doctest::Approx(2.0f));

	// Names this class does not handle reach nothing, on either backend.
	p.fire("Input.Move.Pressed", 0, Value::ofFloat(9.0f));
	p.fire("Input.Fire.Pressed");
	CHECK(p.var("axis").f  == doctest::Approx(-1.0f));
	CHECK(p.var("downs").f == doctest::Approx(2.0f));

	// And both backends agree on WHAT they handle — the list the Runtime reads
	// to decide whether an instance cares about an event at all.
	std::vector<std::string> names;
	for (const auto& b : p.comp.rt.eventBindingsOf(p.comp.id)) names.push_back(b.name);
	std::sort(names.begin(), names.end());
	CHECK(names == std::vector<std::string>{ "Input.Jump.Pressed", "Input.Jump.Released",
	                                         "Input.Look.Axis2D", "Input.Move.Axis" });
}

TEST_CASE("codegen parity: OnCheatDetected carries its report into the AntiCheatReport readers")
{
	// The report on an event with NO element: the engine table's row decides the
	// hook the codegen emits (onCheatDetected(int)), and a wrong `elem` there
	// would produce a method that overrides nothing. Driven by name on the
	// interpreted side and THROUGH THE HOOK on the compiled one.
	ParityPair p("fix/cheat_event");
	REQUIRE(p.compInst != nullptr);

	p.interp.rt.fireEvent(p.interp.id, "OnCheatDetected", 0,
	                      HorizonCode::eventArgs({ HorizonCode::antiCheatReportValue(42) }));
	p.compInst->onCheatDetected(42);
	p.checkParity();
	CHECK(p.var("ticket").i == 42);
	// No host in either Ctx: the readers answer their neutral defaults on both
	// backends, and anti-cheat is off on both.
	CHECK(p.var("level").i == 0);
	CHECK(p.var("rule").s.empty());
	CHECK_FALSE(p.var("ok").b);
	CHECK(p.var("mask").i == 12);   // a set of flags, not an entry (Flag | Telemetry)
}

TEST_CASE("codegen parity: a base class with no variables at all")
{
	// slots() is a generated static, not a virtual — a child that concatenated
	// its base's table when the base emitted none would name a function that
	// does not exist, and the break would surface as a compiler error during a
	// packaged export. That this fixture is COMPILED INTO this binary is half
	// the test; the rest checks the inherited call still lands.
	ParityPair p("fix/inherit_novars");
	p.fire("Go");
	CHECK(p.var("got").f == 7.0f);
	p.reseed();
	CHECK(p.var("got").f == 0.0f);
}

TEST_CASE("codegen: inheritance is emitted as inheritance in both failure modes")
{
	// The class frame is the same either way — only the Cast lowering differs by
	// mode (see the next case), and that difference must not quietly change what
	// a derived class IS.
	std::vector<HE::hccg::ClassSource> pair;
	for (auto& s : hcfix::all())
		if (s.key == "fix/inherit_base" || s.key == "fix/inherit_derived")
			pair.push_back(std::move(s));
	REQUIRE(pair.size() == 2);

	for (const HE::hccg::OnFailure mode : { HE::hccg::OnFailure::Interpret,
	                                        HE::hccg::OnFailure::Stop })
	{
		HE::hccg::Options opt;
		opt.onFailure = mode;
		std::vector<HE::hccg::ClassSource> copy = pair;
		HE::hccg::Result r = HE::hccg::generate(std::move(copy), opt);
		REQUIRE(r.ok);
		REQUIRE(r.fallbacks.empty());
		std::string all;
		for (const auto& f : r.files) all += f.contents;

		CHECK(all.find("class InheritDerived final : public InheritBase") != std::string::npos);
		// The base cannot be final — something derives from it.
		CHECK(all.find("class InheritBase : public HorizonCode::CompiledInstance") != std::string::npos);
		// One table for the chain, and the unhandled cases passed upward.
		CHECK(all.find("hc::concatSlots(InheritBase::slots()") != std::string::npos);
		CHECK(all.find("InheritBase::fireEvent(name, elem, arg)") != std::string::npos);
		CHECK(all.find("InheritBase::reseedVariables()") != std::string::npos);
		// The inherited members are reachable from the derived bodies: a direct
		// member write, and a direct qualified call.
		CHECK(all.find("    hits = 99.0f") != std::string::npos);
		CHECK(all.find("InheritBase::Damage(") != std::string::npos);
		CHECK(all.find("\nprotected:") != std::string::npos);
		// The direct-call surface follows the Runtime: the base declares its
		// public methods virtual because something derives from it, and the
		// derived class's same-named one really overrides. Without that, C++
		// holding a base pointer would run the BASE's body while fireEvent on
		// the same instance runs the derived one.
		CHECK(all.find("virtual void Ping();") != std::string::npos);
		CHECK(all.find("void Ping() override;") != std::string::npos);
		CHECK(all.find("virtual void Damage(float amount, float& left);") != std::string::npos);
		// A member only the base has stays a plain virtual — nothing overrides it.
		CHECK(all.find("virtual void Pong();") != std::string::npos);
		CHECK(all.find("void Pong() override;") == std::string::npos);
	}
}

TEST_CASE("codegen: a class whose base did not compile ships interpreted with it")
{
	// `Goblin : public Enemy` cannot exist without Enemy. Handing in the
	// derived class alone must not produce a class with a missing base — it has
	// to fall back, which is the answer that keeps ONE object per instance.
	HE::hccg::ClassSource derived;
	for (auto& s : hcfix::all())
		if (s.key == "fix/inherit_derived") { derived = std::move(s); break; }
	REQUIRE(!derived.key.empty());

	HE::hccg::Options opt;   // Interpret: a fallback is an answer, not a failure
	HE::hccg::Result r = HE::hccg::generate({ std::move(derived) }, opt);
	CHECK(r.ok);
	REQUIRE(r.fallbacks.size() == 1);
	CHECK(r.fallbacks[0].key == "fix/inherit_derived");
	CHECK(r.fallbacks[0].reason.find("fix/inherit_base") != std::string::npos);
}

TEST_CASE("codegen: Cast lowers through the seam when other classes may be interpreted")
{
	// The other half of the story: with OnFailure::Interpret an interpreted
	// instance can turn up in the same run, and hc::as would answer null for it
	// — so the emission has to go through hc::castRef, which lands on the very
	// Runtime::instanceIsA the interpreter asks. Checked on the emitted text
	// because the compiled fixtures above can only ever exercise one mode.
	HE::hccg::ClassSource src;
	for (auto& s : hcfix::all())
		if (s.key == "fix/casts") { src = std::move(s); break; }
	REQUIRE(!src.key.empty());

	auto emitFor = [&](HE::hccg::OnFailure mode)
	{
		HE::hccg::Options opt;
		opt.onFailure = mode;
		HE::hccg::ClassSource copy = src;
		HE::hccg::Result r = HE::hccg::generate({ std::move(copy) }, opt);
		REQUIRE(r.ok);
		std::string all;
		for (const auto& f : r.files) all += f.contents;
		return all;
	};

	const std::string interp = emitFor(HE::hccg::OnFailure::Interpret);
	CHECK(interp.find("hc::castRef(") != std::string::npos);
	CHECK(interp.find("hc::castBase(") == std::string::npos);
	CHECK(interp.find("hc::as<") == std::string::npos);

	// Under Stop the engine-base casts take castBase. The exact-class cast falls
	// back to the seam HERE only because this one-class run did not compile
	// fix/cast_target — that fallback is deliberate (a target with no generated
	// C++ type has nothing to name), and the fixture parity case above covers
	// the hc::as path with the whole set compiled.
	const std::string stop = emitFor(HE::hccg::OnFailure::Stop);
	CHECK(stop.find("hc::castBase(") != std::string::npos);
}

TEST_CASE("codegen parity: dispatchers (mixed compiled↔interpreted in ONE Runtime)")
{
	// Three runtimes with the same population — all-interpreted (the reference),
	// interpreted owner + compiled listeners, compiled owner + interpreted
	// listeners — driven identically must end in identical state (§3.5: the
	// dispatch machinery is Runtime-side and backend-agnostic).
	struct Mixed
	{
		Runtime rt;
		InstanceId owner = 0, l1 = 0, l2 = 0;

		InstanceId make(const std::string& key, bool compiled)
		{
			HE::hccg::ClassSource src;
			for (auto& s : hcfix::all())
				if (s.key == key) { src = std::move(s); break; }
			REQUIRE(!src.key.empty());
			// Same identity either way — which backend serves an instance must
			// never change what class it IS.
			const ClassIdentity cls{ src.key, src.baseClass };
			if (compiled)
			{
				const CompiledClassEntry* e = findCompiled(key);
				REQUIRE(e != nullptr);
				return rt.addCompiled(CompiledPtr(e->create(), CompiledDeleter{ e->destroy }), {}, cls);
			}
			return rt.add(std::move(src.graph), {}, cls);
		}

		void setup(bool ownerCompiled, bool listenersCompiled)
		{
			owner = make("fix/dispatch_owner", ownerCompiled);
			l1 = make("fix/dispatch_listener", listenersCompiled);
			l2 = make("fix/dispatch_listener", listenersCompiled);
			rt.fireEvent(l1, "Setup", 0, Value::ofRef(owner));   // l1 listens to owner
			rt.fireEvent(l2, "Setup", 0, Value::ofRef(l1));      // l2 listens to l1 (relay chain)
		}
		void drive()
		{
			rt.fireEvent(owner, "Go");           // emit → l1 (+relay → l2)
			rt.fireEvent(owner, "Sig", 0, Value::ofFloat(2.0f)); // own handler + listeners
		}
		float got(InstanceId id) { return rt.getVariable(id, "got").f; }
	};

	Mixed ref, mixA, mixB;
	ref.setup(false, false);
	mixA.setup(false, true);
	mixB.setup(true, false);
	ref.drive();
	mixA.drive();
	mixB.drive();

	// The relay chain: Go emits Sig(7) → l1 got 7; l2 (bound to l1) receives it
	// TWICE — once from l1's relay-emit, once from fireEvent(l1)'s trailing
	// listener dispatch (§3.5: a fired event also reaches the fired instance's
	// listeners) → l2 got 14. Direct Sig(2): ownGot 2, l1 → 9, l2 +2+2 → 18.
	CHECK(ref.got(ref.l1) == 9.0f);
	CHECK(ref.got(ref.l2) == 18.0f);
	CHECK(ref.rt.getVariable(ref.owner, "ownGot").f == 2.0f);
	for (Mixed* m : { &mixA, &mixB })
	{
		CHECK(m->got(m->l1) == ref.got(ref.l1));
		CHECK(m->got(m->l2) == ref.got(ref.l2));
		CHECK(m->rt.getVariable(m->owner, "ownGot").f == 2.0f);
	}

	// Depth-guard smoke: a bind CYCLE between two NON-relaying sinks terminates
	// via the dispatch-depth guard (fireEvent's trailing listener dispatch hops
	// l1→l2→l1→… and is cut at 32), identically for every population. NB: the
	// cycle deliberately uses sinks — a RELAYING listener in a cycle branches
	// the dispatch tree (EmitEvent + trailing dispatch) into ~2^32 fires; the
	// guard bounds depth, not total work.
	auto cycleGot = [](bool compiled) -> std::pair<float, float>
	{
		Mixed m;
		m.l1 = m.make("fix/dispatch_sink", compiled);
		m.l2 = m.make("fix/dispatch_sink", !compiled);   // genuinely mixed cycle
		m.rt.fireEvent(m.l1, "Setup", 0, Value::ofRef(m.l2));
		m.rt.fireEvent(m.l2, "Setup", 0, Value::ofRef(m.l1));
		m.rt.fireEvent(m.l1, "Sig", 0, Value::ofFloat(1.0f));
		return { m.got(m.l1), m.got(m.l2) };
	};
	Mixed refCycle;
	refCycle.l1 = refCycle.make("fix/dispatch_sink", false);
	refCycle.l2 = refCycle.make("fix/dispatch_sink", false);
	refCycle.rt.fireEvent(refCycle.l1, "Setup", 0, Value::ofRef(refCycle.l2));
	refCycle.rt.fireEvent(refCycle.l2, "Setup", 0, Value::ofRef(refCycle.l1));
	refCycle.rt.fireEvent(refCycle.l1, "Sig", 0, Value::ofFloat(1.0f));
	CHECK(refCycle.got(refCycle.l1) > 0.0f);   // it ran…
	CHECK(refCycle.got(refCycle.l1) < 40.0f);  // …and the guard cut it
	const auto a = cycleGot(true), b = cycleGot(false);
	CHECK(a.first == refCycle.got(refCycle.l1));
	CHECK(a.second == refCycle.got(refCycle.l2));
	CHECK(b.first == refCycle.got(refCycle.l1));
	CHECK(b.second == refCycle.got(refCycle.l2));

	// The dispatch BUDGET: a bind cycle of RELAYING listeners branches the
	// dispatch tree exponentially (~2^32 fires with the depth guard alone) —
	// the per-cascade budget must cut it off quickly and identically for every
	// population. Before the budget existed this case effectively hung.
	auto relayCycleGot = [](bool l1Compiled, bool l2Compiled) -> std::pair<float, float>
	{
		Mixed m;
		m.l1 = m.make("fix/dispatch_listener", l1Compiled);
		m.l2 = m.make("fix/dispatch_listener", l2Compiled);
		m.rt.fireEvent(m.l1, "Setup", 0, Value::ofRef(m.l2));
		m.rt.fireEvent(m.l2, "Setup", 0, Value::ofRef(m.l1));
		m.rt.fireEvent(m.l1, "Sig", 0, Value::ofFloat(1.0f));
		// A second cascade gets a FRESH budget (reset at depth 0).
		m.rt.fireEvent(m.l1, "Sig", 0, Value::ofFloat(0.0f));
		return { m.got(m.l1), m.got(m.l2) };
	};
	const auto rr = relayCycleGot(false, false);
	CHECK(rr.first > 0.0f);
	const auto rc = relayCycleGot(true, true);
	const auto rm = relayCycleGot(true, false);
	CHECK(rc.first == rr.first);
	CHECK(rc.second == rr.second);
	CHECK(rm.first == rr.first);
	CHECK(rm.second == rr.second);
}

TEST_CASE("codegen parity: latent_flow (Delay, Do Once, Flip Flop, Is Valid)")
{
	ParityPair p("fix/latent_flow");

	// Do Once: only the first fire passes (per instance).
	p.fire("Once");
	p.fire("Once");
	p.fire("Once");
	CHECK(p.var("once").f == 1.0f);
	// reseedVariables also resets node state — Do Once fires again.
	p.reseed();
	p.fire("Once");
	CHECK(p.var("once").f == 1.0f);   // vars were reseeded too: 0 + 1

	// Flip Flop alternates starting with A; IsA reports the side just taken.
	p.fire("Flip");
	CHECK(p.var("isA").b == true);
	p.fire("Flip");
	p.fire("Flip");
	CHECK(p.var("flip").s == "ABA");

	// Is Valid: own ref lives, a made-up one doesn't.
	p.fire("Check", 0, Value::ofRef(p.interp.id));
	CHECK(p.var("valid").b == true);
	p.fire("Check", 0, Value::ofRef(999999));
	CHECK(p.var("valid").b == false);

	// Delay: fire runs the chain up TO the Delay; the continuation runs when
	// Runtime::update crosses the duration. Retriggering while pending is
	// ignored (one continuation, not two).
	p.fire("Wait");
	CHECK(p.var("n").f == 1.0f);      // pre-Delay half ran
	p.update(0.5f);
	CHECK(p.var("n").f == 1.0f);      // not yet
	p.fire("Wait");                    // re-trigger: pre-half again, schedule IGNORED
	CHECK(p.var("n").f == 2.0f);
	p.update(0.6f);
	CHECK(p.var("n").f == 12.0f);     // ONE continuation (+10), not two
	p.update(5.0f);
	CHECK(p.var("n").f == 12.0f);     // nothing pending anymore

	// Real Time (Delay's second data-in): counts the UNSCALED clock. A paused
	// frame — game dt 0, real dt still ticking — expires this one and leaves an
	// ordinary Delay pending, which is exactly what a pause menu needs.
	p.fire("WaitReal");
	p.fire("Wait");
	CHECK(p.var("n").f == 13.0f);                       // pre-Delay half again
	p.update(0.0f, /*compare=*/true, /*unscaledDt=*/0.4f);
	CHECK(p.var("r").f == 0.0f);                        // 0.4 < 1s, not yet
	p.update(0.0f, /*compare=*/true, /*unscaledDt=*/0.7f);
	CHECK(p.var("r").f == 1.0f);                        // real time ran out
	CHECK(p.var("n").f == 13.0f);                       // the game-time one did NOT
	// Unpause: the ordinary Delay finishes on game time as it always did.
	p.update(1.5f, /*compare=*/true, /*unscaledDt=*/1.5f);
	CHECK(p.var("n").f == 23.0f);
	CHECK(p.var("r").f == 1.0f);                        // ONE real continuation

	// A destroyed instance never resumes (no ghost continuation).
	p.fire("Wait", 0, {}, /*compare=*/true);
	p.interp.rt.destroy(p.interp.id);
	p.comp.rt.destroy(p.comp.id);
	p.interp.rt.update(2.0f);
	p.comp.rt.update(2.0f);
	CHECK_FALSE(p.interp.rt.alive(p.interp.id));
	CHECK_FALSE(p.comp.rt.alive(p.comp.id));
}

TEST_CASE("codegen parity: functions_locals (§13.4)")
{
	ParityPair p("fix/functions_locals");
	auto [ok1, r1] = p.call("Work", true, { Value::ofFloat(5) });
	CHECK(ok1);
	CHECK(r1[0].f == 15.0f);              // local acc = 10 + 5
	CHECK(p.var("out").f == 15.0f);
	CHECK(p.var("outLen").i == 2);        // local array {1} + n
	auto [ok2, r2] = p.call("Work", true, { Value::ofFloat(5) });
	CHECK(ok2);
	CHECK(r2[0].f == 15.0f);              // locals reset per invocation — no drift
	CHECK(p.var("outLen").i == 2);

	// Recursion: local `mine` is per FRAME, the S2-call cache per RUN.
	auto [ok3, r3] = p.call("R2", true, { Value::ofFloat(2) });
	CHECK(ok3);
	CHECK(r3[0].f == 2.0f);               // mine(2) + overwritten cache S2(0)=0

	// Locals never surface in the instance store / snapshot / external reads.
	CHECK(p.interp.rt.variablesSnapshot(p.interp.id).count("acc") == 0);
	CHECK(p.comp.rt.variablesSnapshot(p.comp.id).count("acc") == 0);
	CHECK(p.var("acc").f == 0.0f);
}

// ── user-defined types ───────────────────────────────────────────────────────
// The definitions live in fixtures.h (registerTypes), so the interpreter and
// hc_codegen resolve the SAME entries/fields — the whole point of the parity
// pair being one graph and two backends.

TEST_CASE("codegen parity: enums")
{
	ParityPair p("fix/enums");

	// Sparse entry values: the default is the entry NAME "Angry" = 5, and the
	// name comes back through EnumToString / the underlying int through ToInt.
	p.fire("Init");
	CHECK(p.var("m").type == PinType::Enum);
	CHECK(p.var("m").i == 5);
	CHECK(p.var("ms").s == "Angry");
	CHECK(p.var("mi").i == 5);
	CHECK(p.var("back").i == 1);          // IntToEnum(1) → Happy

	// Switch routes on the VALUE via the entry name (renumber-safe), and an
	// unclaimed value takes Default.
	Value happy; happy.type = PinType::Enum; happy.typeName = hcfix::kMoodEnum; happy.i = 1;
	p.fire("Pick", 0, happy);
	CHECK(p.var("route").s == "happy");
	Value none; none.type = PinType::Enum; none.typeName = hcfix::kMoodEnum; none.i = 99;
	p.fire("Pick", 0, none);
	CHECK(p.var("route").s == "other");
	// A dynamic Value boundary: an Int coerces into an enum pin, a Bool does not.
	p.fire("Pick", 0, Value::ofInt(0));
	CHECK(p.var("route").s == "calm");
	p.fire("Pick", 0, Value::ofBool(true));
	CHECK(p.var("route").s == "calm");    // Bool → 0 → Calm (coerce, §3.3)

	p.fire("Calm");
	CHECK(p.var("m").i == 0);

	// Enum arrays: elements carry the entry values, reads come back as enums.
	p.fire("Push");
	CHECK(p.var("marr").items.size() == 1);
	CHECK(p.var("first").i == 5);
	p.fire("Push");
	CHECK(p.var("marr").items.size() == 2);

	// Two entries on value 1: findValue answers "A", so "B" is unreachable —
	// and the generated switch must not carry two `case 1:` labels at all.
	p.fire("Dup");
	CHECK(p.var("ds").s == "A");
	CHECK(p.var("route").s == "A");

	p.reseed();
	CHECK(p.var("m").i == 5);
}

TEST_CASE("codegen parity: structs")
{
	ParityPair p("fix/structs");

	// Seeding: the definition's field defaults, with this graph's override on
	// top (hp 100 → 42), nested struct and array fields included.
	const Value s0 = p.var("s");
	CHECK(s0.type == PinType::Struct);
	CHECK(s0.typeName == hcfix::kStatsType);
	REQUIRE(s0.items.size() == 6);
	CHECK(s0.items[0].f == 42.0f);        // per-graph override
	CHECK(s0.items[1].i == 3);            // definition default
	CHECK(s0.items[2].i == 1);            // enum default by entry NAME ("Happy")
	CHECK(s0.items[4].items.size() == 2); // authored array slots

	// Reads: one field, a nested field, a whole break, the enum field by name.
	p.fire("Read");
	CHECK(p.var("hp").f == 42.0f);
	CHECK(p.var("tag").s == "in");
	CHECK(p.var("lvl").i == 3);
	CHECK(p.var("moodName").s == "Happy");
	CHECK(p.var("hit0").f == 2.0f);

	// Set Struct Field is a pure copy-with-one-field-replaced.
	p.fire("Bump");
	CHECK(p.var("s").items[0].f == 43.0f);
	CHECK(p.var("s").items[1].i == 3);    // everything else survives the copy
	p.fire("Read");
	CHECK(p.var("hp").f == 43.0f);

	// An unwired Struct input re-seeds from the definition, it is not zeros.
	p.fire("Fresh");
	{
		const Value sf = p.var("s");
		REQUIRE(sf.items.size() == 6);
		CHECK(sf.items[0].f == 5.0f);     // the written field
		CHECK(sf.items[1].i == 3);        // definition default, NOT 0
		CHECK(sf.items[4].items.size() == 2);
	}

	// Make Struct: unwired pins keep the DEFINITION's defaults, not zeros.
	p.fire("Make");
	CHECK(p.var("s").items[0].f == 7.0f);
	CHECK(p.var("s").items[1].i == 3);
	CHECK(p.var("s").items[2].i == 1);

	// Struct arrays: Add copies; Contains/IndexOf can never match, because
	// valueEquals has no Struct case (§3.4) — both backends agree on that.
	p.fire("Push");
	CHECK(p.var("arr").items.size() == 1);
	CHECK(p.var("found").b == false);
	CHECK(p.var("idx").i == -1);

	// A struct across the callFunction Value seam, in and out.
	Value in = HE::TypeRegistry::instance().makeDefaultValue(hcfix::kStatsType);
	auto [ok, res] = p.call("Scale", true, { in, Value::ofFloat(2.0f) });
	CHECK(ok);
	REQUIRE(res.size() == 1);
	CHECK(res[0].type == PinType::Struct);
	CHECK(res[0].typeName == hcfix::kStatsType);
	REQUIRE(res[0].items.size() == 6);
	CHECK(res[0].items[0].f == 200.0f);   // definition default 100 × 2
	CHECK(res[0].items[1].i == 3);        // untouched fields survive

	// NOTE: passing a NON-struct Value where a struct is expected is a
	// sharpened non-goal (§3.6). The interpreter's struct Value remembers that
	// it failed to coerce (empty typeName) and Set Struct Field then re-seeds it
	// from the definition, while a generated S_Stats is statically the right
	// type and stays at its zeros. Both are self-consistent; reproducing the
	// interpreter's would cost a hidden "am I real" flag on every struct.

	p.reseed();
	CHECK(p.var("s").items[0].f == 42.0f);
}

TEST_CASE("codegen parity: gi_caller (the GameInstance resolves without a lookup)")
{
	ParityPair p("fix/gi_caller");
	p.fire("Bump");
	CHECK(p.var("seen").f == 3.0f);     // public variable, written then read back
	CHECK(p.var("total").f == 13.0f);   // public function on the GameInstance
	CHECK(p.var("sneak").f == 0.0f);    // private one still refused, via the seam
	p.fire("Bump");
	CHECK(p.var("total").f == 13.0f);   // Set 3 again, then +10
}

TEST_CASE("codegen parity: pull_construct (Pull on Construct lands the same values)")
{
	// Registration alone pulls: ParityPair's constructor is the whole act.
	ParityPair p("fix/pull_construct");
	p.checkParity();
	CHECK(p.var("bonus").f == 2.5f);      // scalar from the Game Instance
	CHECK(p.var("bonusInt").i == 2);      // Float → Int
	CHECK(p.var("hp").f == 77.0f);        // a struct member (per-graph override)
	CHECK(p.var("lvl").i == 3);           // a struct member (definition default)
	CHECK(p.var("hidden").f == 9.0f);     // private on the source → default
	CHECK(p.var("missing").f == 4.0f);    // not there → default
	CHECK(p.var("gift").f == -1.0f);      // registered by a host → no creator
	// The generated table carries the spec; without it the compiled side
	// would have stayed at every default.
	bool sawPull = false;
	for (const auto& vi : p.compInst->varInfos())
		if (std::string(vi.name) == "hp")
		{
			sawPull = true;
			CHECK(std::string(vi.pullSource) == "GameInstance");
			CHECK(std::string(vi.pullVar) == "run");
			CHECK(std::string(vi.pullMember) == "hp");
			CHECK(std::string(vi.pullClass).empty());
		}
		else if (std::string(vi.name) == "seen")
			CHECK(std::string(vi.pullSource).empty());   // a non-pulling slot keeps ""
	CHECK(sawPull);
	const auto pi = p.interp.rt.pulledVariablesOf(p.interp.id);
	const auto pc = p.comp.rt.pulledVariablesOf(p.comp.id);
	REQUIRE(pi.size() == pc.size());
	for (size_t i = 0; i < pi.size(); ++i)
	{
		INFO("pull ", pi[i].name);
		CHECK(pi[i].name == pc[i].name);
		CHECK(pi[i].pulled == pc[i].pulled);
		CHECK(pi[i].why == pc[i].why);
	}
	p.fire("Construct");
	CHECK(p.var("seen").f == 2.5f);
}

TEST_CASE("codegen parity: pull_spawner (the Creator source on both backends)")
{
	ParityPair p("fix/pull_spawner");
	p.fire("Spawn");
	const uint32_t ci = p.interp.rt.getVariable(p.interp.id, "child").ref;
	const uint32_t cc = p.comp.rt.getVariable(p.comp.id, "child").ref;
	REQUIRE(ci != 0);
	REQUIRE(cc != 0);
	CHECK(p.interp.rt.creatorOf(ci) == p.interp.id);
	CHECK(p.comp.rt.creatorOf(cc) == p.comp.id);
	CHECK(p.interp.rt.getVariable(ci, "gift").f == 6.5f);
	CHECK(p.comp.rt.getVariable(cc, "gift").f == 6.5f);
	// The child pulled from the Game Instance as well, in both worlds.
	CHECK(p.comp.rt.getVariable(cc, "hp").f == 77.0f);
}

TEST_CASE("codegen parity: bind_to (Bind To follows the source the same way)")
{
	ParityPair p("fix/bind_to");
	// Registration pulled the Game Instance sources; the Ref source pulled
	// nothing (its reference is still null).
	p.checkParity();
	CHECK(p.var("bonus").f == 2.5f);
	CHECK(p.var("hp").f == 77.0f);
	CHECK(p.var("viaRef").f == -1.0f);
	bool sawBind = false;
	for (const auto& vi : p.compInst->varInfos())
	{
		const std::string n = vi.name;
		if (n == "viaRef")
		{
			sawBind = true;
			CHECK(vi.bindTo);
			CHECK(std::string(vi.pullSource) == "Ref");
			CHECK(std::string(vi.pullRef) == "target");
		}
		else if (n == "bonus") { CHECK(vi.bindTo); CHECK(std::string(vi.pullRef).empty()); }
		else if (n == "plain") { CHECK_FALSE(vi.bindTo); }
	}
	CHECK(sawBind);

	// Nothing moved: the first compare writes nothing, in either world.
	CHECK(p.interp.rt.exchangeState() == 0);
	CHECK(p.comp.rt.exchangeState() == 0);

	// The source moves → both follow at the next compare. The reference is
	// assigned at the same time and pushes its first value.
	for (World* w : { &p.interp, &p.comp })
	{
		const InstanceId gi = w->rt.gameInstance();
		REQUIRE(gi != 0);
		w->rt.setVariable(gi, "bonus", Value::ofFloat(4.0f));
		w->rt.setVariable(w->id, "target", Value::ofRef(gi));
		CHECK(w->rt.exchangeState() == 2);   // bonus and viaRef
	}
	p.checkParity();
	CHECK(p.var("bonus").f == 4.0f);
	CHECK(p.var("viaRef").f == 4.0f);
	CHECK(p.var("hp").f == 77.0f);
	const auto bi = p.interp.rt.boundVariablesOf(p.interp.id);
	const auto bc = p.comp.rt.boundVariablesOf(p.comp.id);
	REQUIRE(bi.size() == 3);
	REQUIRE(bi.size() == bc.size());
	for (size_t i = 0; i < bi.size(); ++i)
	{
		INFO("binding ", bi[i].name);
		CHECK(bi[i].name == bc[i].name);
		CHECK(bi[i].boundTo == bc[i].boundTo);
		CHECK(bi[i].why == bc[i].why);
	}
}

TEST_CASE("codegen parity: extract_destruct (both backends extract the same struct)")
{
	ParityPair p("fix/extract_destruct");
	// One OnDestroyed (FixStats) listener per world, each in its own backend:
	// the compiled one is checked against its generated event table.
	auto addListener = [](World& w) -> InstanceId
	{
		if (w.useCompiled)
		{
			const CompiledClassEntry* e = findCompiled("fix/extract_listener");
			REQUIRE(e != nullptr);
			return w.rt.addCompiled(CompiledPtr(e->create(), CompiledDeleter{ e->destroy }));
		}
		for (auto& s : hcfix::all())
			if (s.key == "fix/extract_listener") return w.rt.add(std::move(s.graph));
		return 0;
	};
	const InstanceId li = addListener(p.interp);
	const InstanceId lc = addListener(p.comp);
	REQUIRE(li != 0);
	REQUIRE(li == lc);   // both worlds mint ids identically

	// Before Destruct ran: the private `secret` is still 0.
	const Value early = p.interp.rt.buildExtract(p.interp.id);
	CHECK(valueEq(early, p.comp.rt.buildExtract(p.comp.id)));
	REQUIRE(early.items.size() == 6);
	CHECK(early.items[0].f == 0.0f);

	p.interp.rt.bindEvent(p.interp.id, HorizonCode::kOnDestroyed, li);
	p.comp.rt.bindEvent(p.comp.id, HorizonCode::kOnDestroyed, lc);
	const InstanceId owner = p.interp.id;
	p.interp.rt.destroy(p.interp.id);
	p.comp.rt.destroy(p.comp.id);
	CHECK_FALSE(p.interp.rt.alive(owner));
	CHECK_FALSE(p.comp.rt.alive(owner));

	const Value gi = p.interp.rt.getVariable(li, "got");
	const Value gc = p.comp.rt.getVariable(lc, "got");
	INFO("interp=", valueStr(gi), " compiled=", valueStr(gc));
	CHECK(valueEq(gi, gc));
	REQUIRE(gi.items.size() == 6);
	CHECK(gi.items[0].f == 42.0f);          // hp ← secret, as Destruct left it
	CHECK(gi.items[1].i == 7);              // lvl ← lvlF, Float → Int
	const Value defs = HE::TypeRegistry::instance().makeDefaultValue(hcfix::kStatsType);
	REQUIRE(defs.items.size() == 6);
	CHECK(valueEq(gi.items[2], defs.items[2]));   // mood: Int refused → definition default
	CHECK(gi.items[5].ref == owner);        // owner ← @Self
	REQUIRE(gi.items[4].items.size() == 2); // hits: the definition's authored slots
	CHECK(gi.items[4].items[1].f == 2.0f);

	// The listener's generated table names its argument's type.
	const CompiledClassEntry* le = findCompiled("fix/extract_listener");
	CompiledPtr probe(le->create(), CompiledDeleter{ le->destroy });
	bool typed = false;
	for (const auto& e : probe->eventInfos())
		if (std::string(e.name) == HorizonCode::kOnDestroyed)
			typed = e.argType == (int)PinType::Struct && std::string(e.typeName) == hcfix::kStatsType;
	CHECK(typed);
}

TEST_CASE("codegen parity: extract_derived (a derived class without a spec extracts the base's)")
{
	ParityPair p("fix/extract_derived");
	const Value vi = p.interp.rt.buildExtract(p.interp.id);
	const Value vc = p.comp.rt.buildExtract(p.comp.id);
	REQUIRE(vi.type == PinType::Struct);
	CHECK(vi.typeName == hcfix::kStatsType);
	INFO("interp=", valueStr(vi), " compiled=", valueStr(vc));
	CHECK(valueEq(vi, vc));
}

TEST_CASE("codegen: the engine-event hooks do exactly what the named path does")
{
	// Step A of the native event route: a compiled class overrides the
	// CompiledInstance hook for every engine event its graph handles. Nothing
	// delivers through them yet (that is the engine's side), so this drives the
	// interpreted world BY NAME and the compiled one THROUGH THE HOOK and
	// demands the two stay indistinguishable — the precondition for switching
	// the engine's call sites over.
	ParityPair p("fix/engine_events");
	REQUIRE(p.compInst != nullptr);

	// An element event with a value AND the Element pin: the hook is
	// onAnimationFinished(int elem, int property); no widget host, so Element is 0.
	{
		Value prop = Value::ofInt(5);
		prop.type = PinType::Enum;
		prop.typeName = "engine:UI.WidgetProperty";
		p.interp.rt.fireEvent(p.interp.id, "OnAnimationFinished", 3, HorizonCode::eventArgs({ prop }));
		p.compInst->onAnimationFinished(3, 5);
		p.checkParity();
		CHECK(p.var("prop").i == 5);
		CHECK(p.var("animElem").i == 0);
	}

	// Element 0 handler answers for every element; the element-2 one only for 2.
	p.interp.rt.fireEvent(p.interp.id, "OnClicked", 1, {});
	p.compInst->onClicked(1);
	p.checkParity();
	CHECK(p.var("trace").s == "a");

	p.interp.rt.fireEvent(p.interp.id, "OnClicked", 2, {});
	p.compInst->onClicked(2);
	p.checkParity();
	CHECK(p.var("trace").s == "aab");   // elem 0 handler runs too, then elem 2

	// A typed argument arrives without ever being boxed by the caller.
	p.interp.rt.fireEvent(p.interp.id, "OnTextChanged", 0, Value::ofString("hi"));
	p.compInst->onTextChanged(0, "hi");
	p.checkParity();
	CHECK(p.var("text").s == "hi");

	p.interp.rt.fireEvent(p.interp.id, "Tick", 0, Value::ofFloat(0.25f));
	p.compInst->onTick(0.25f);
	p.checkParity();
	CHECK(p.var("sum").f == 0.25f);

	p.interp.rt.fireEvent(p.interp.id, "Construct", 0, {});
	p.compInst->onConstruct();
	p.checkParity();
	CHECK(p.var("built").f == 1.0f);

	// PreConstruct has its own hook. Construct did not touch it…
	CHECK(p.var("pre").f == 0.0f);
	// …and it reaches the compiled class through the hook the generator
	// overrides (a `void onPreConstruct() override` that matches nothing in
	// CompiledInstance would not even build).
	p.interp.rt.firePreConstruct(p.interp.id);
	p.compInst->onPreConstruct();
	p.checkParity();
	CHECK(p.var("pre").f == 1.0f);

	// A String argument on an event with NO element — the shape the three
	// animation notifies have, and the one where a wrong `elem` in the engine's
	// event table would emit a hook that overrides nothing at all.
	p.interp.rt.fireEvent(p.interp.id, "OnAnimationNotify", 0, Value::ofString("Step"));
	p.compInst->onAnimationNotify("Step");
	p.checkParity();
	CHECK(p.var("notify").s == "Step");

	// An event the graph does not handle is reachable and silent, not a crash.
	p.compInst->onShutdown();
	p.compInst->onValueChanged(3, 1.0f);
	p.checkParity();
}

TEST_CASE("codegen: a Run On function routes at the call site and lands in funcInfos")
{
	// The compiled twin of the interpreter's check in Runner::execNode
	// (docs/gameplay-replication-plan.md §7.2). A packaged build that emitted a
	// bare call here would run every remote call locally and look ALMOST right —
	// the door opens on the machine that pulled the lever and nowhere else —
	// which is why this is pinned by NAME rather than left to a parity run.
	using NT = HorizonCode::NodeType;
	using PT = HorizonCode::PinType;
	hcfix::Fx f;
	f.var("opened", PT::Bool);

	// Open(howMuch: Int) [Run On: Server, Any Client] { opened = true }
	const int open = f.fnEntry("Open", 0, { { "howMuch", PT::Int } }, {});
	{
		HorizonCode::Node* e = f.g.findNode(open);
		REQUIRE(e != nullptr);
		e->runOn     = (std::uint8_t)HorizonCode::RunOn::Server;
		e->anyClient = true;
	}
	const int s = f.setVar("opened", PT::Bool);
	f.data(f.constB(true), 0, s, 0);
	f.exec(open, s);

	// Trigger() { Open(7) } — a plain Call Function node.
	const int trig = f.fnEntry("Trigger", 0, {}, {});
	const int call = f.fnCall("Open");
	HorizonCode::syncFunctionSignatures(f.g);   // the call mirrors the entry's pins
	f.data(f.constI(7), 0, call, 0);
	f.exec(trig, call);

	HE::hccg::Options opt;
	HE::hccg::Result r = HE::hccg::generate({ f.done("run_on_server") }, opt);
	REQUIRE(r.ok);
	REQUIRE(r.fallbacks.empty());
	std::string all;
	for (const auto& file : r.files) all += file.contents;

	// The call site asks first, and only runs the body when the answer is "not
	// routed". The mode and the Any Client flag travel with the question.
	CHECK(all.find("hc::rpcRoute(m_ctx, \"Open\"") != std::string::npos);
	CHECK(all.find(", 1, true))") != std::string::npos);

	// …and the host can look the function up: without funcInfos a packaged host
	// has no signature for a generated class and would have to refuse every
	// call from anyone but the entity's owner.
	CHECK(all.find("funcInfos() const") != std::string::npos);
	CHECK(all.find("HorizonCode::CompiledFuncInfo") != std::string::npos);

	// NEGATIVE CONTROL: a Local function is untouched. Without this the checks
	// above would also pass on an emitter that wrapped EVERY call in a route.
	hcfix::Fx plain;
	plain.var("n", PT::Float);
	const int p1 = plain.fnEntry("Bump", 0, {}, {});
	const int ps = plain.setVar("n", PT::Float);
	plain.data(plain.constF(1.0f), 0, ps, 0);
	plain.exec(p1, ps);
	const int p2 = plain.fnEntry("Go", 0, {}, {});
	plain.exec(p2, plain.fnCall("Bump"));
	HE::hccg::Result pr = HE::hccg::generate({ plain.done("run_on_local") }, opt);
	REQUIRE(pr.ok);
	std::string plainAll;
	for (const auto& file : pr.files) plainAll += file.contents;
	CHECK(plainAll.find("hc::rpcRoute") == std::string::npos);
}

TEST_CASE("codegen: a Replicated variable keeps its flags in the generated slot table")
{
	// The hole docs/gameplay-replication-plan.md §6.5 left open: the compiled
	// path CARRIED the two flags in CompiledVarInfo, but the emitter never
	// wrote them — so a class shipped as generated C++ replicated nothing, and
	// an OnRep-driven door worked in the editor and died in the packaged build.
	using PT = HorizonCode::PinType;
	hcfix::Fx f;
	f.var("doorOpen", PT::Bool);
	f.var("secret", PT::Int);
	{
		// Only the first one is shared, and it notifies.
		for (HorizonCode::Variable& v : f.g.variables)
			if (v.name == "doorOpen") { v.replicated = true; v.repNotify = true; }
	}
	const int ev = f.event("Go");
	const int s = f.setVar("doorOpen", PT::Bool);
	f.data(f.constB(true), 0, s, 0);
	f.exec(ev, s);

	HE::hccg::Options opt;
	HE::hccg::Result r = HE::hccg::generate({ f.done("replicated_var") }, opt);
	REQUIRE(r.ok);
	REQUIRE(r.fallbacks.empty());
	std::string all;
	for (const auto& file : r.files) all += file.contents;

	// The ticked variable's slot carries the pair; the untouched one does not,
	// which is the negative control — without it this would pass on an emitter
	// that marked every variable replicated.
	const std::size_t door = all.find("\"doorOpen\"");
	REQUIRE(door != std::string::npos);
	// To the end of the LINE, not to the next "),": the default value is itself
	// a call (hc::toValue(false)), so a parenthesis-based cut lands inside it.
	const std::size_t doorEnd = all.find('\n', door);
	REQUIRE(doorEnd != std::string::npos);
	CHECK(all.substr(door, doorEnd - door).find("true, true") != std::string::npos);

	const std::size_t sec = all.find("\"secret\"");
	REQUIRE(sec != std::string::npos);
	const std::size_t secEnd = all.find('\n', sec);
	REQUIRE(secEnd != std::string::npos);
	CHECK(all.substr(sec, secEnd - sec).find("true") == std::string::npos);
}

TEST_CASE("codegen: a cast node saved with the hit's first six pins generates against today's hit")
{
	// Every graph saved before the hit had contact, depth and surface.
	using PT = HorizonCode::PinType;
	hcfix::Fx f;
	f.var("layer", PT::Int);
	const int ev  = f.event("Go");
	const int ray = f.engineCall("Physics.Query.raycast");
	REQUIRE(f.g.findNode(ray)->results.size() > 6);
	f.g.findNode(ray)->results.resize(6);
	const int s = f.setVar("layer", PT::Int);
	f.data(ray, 5, s, 0);
	f.exec(ev, s);

	HE::hccg::Options opt;
	const HE::hccg::Result r = HE::hccg::generate({ f.done("old_raycast") }, opt);
	REQUIRE(r.ok);
	CHECK(r.fallbacks.empty());
	std::string all;
	for (const auto& file : r.files) all += file.contents;
	CHECK(all.find(").layer") != std::string::npos);
}

TEST_CASE("codegen: a Save Game variable keeps its flag in the generated slot table")
{
	// Same hole as Replicated would have been: entity.saveState asks
	// Runtime::savedVariablesOf, which reads varInfos() for a compiled class —
	// an emitter that dropped the flag would save nothing in a shipped game.
	using PT = HorizonCode::PinType;
	hcfix::Fx f;
	f.var("gold", PT::Int);
	f.var("both", PT::Int);
	f.var("plain", PT::Int);
	for (HorizonCode::Variable& v : f.g.variables)
	{
		if (v.name == "gold") v.saveGame = true;
		if (v.name == "both") { v.saveGame = true; v.replicated = true; }
	}
	const int ev = f.event("Go");
	const int s = f.setVar("gold", PT::Int);
	f.data(f.constI(1), 0, s, 0);
	f.exec(ev, s);

	HE::hccg::Options opt;
	HE::hccg::Result r = HE::hccg::generate({ f.done("savegame_var") }, opt);
	REQUIRE(r.ok);
	REQUIRE(r.fallbacks.empty());
	std::string all;
	for (const auto& file : r.files) all += file.contents;

	auto line = [&all](const char* name)
	{
		const std::size_t at = all.find(std::string("\"") + name + "\"");
		REQUIRE(at != std::string::npos);
		return all.substr(at, all.find('\n', at) - at);
	};
	// The positional groups before it are spelt out, replication as "no".
	CHECK(line("gold").find("hc::ContainerKind::None, hc::PinType::String, false, false, true")
	      != std::string::npos);
	CHECK(line("both").find("true, false, true") != std::string::npos);
	// Negative control: an unticked variable emits exactly as before.
	CHECK(line("plain").find("ContainerKind") == std::string::npos);
}
