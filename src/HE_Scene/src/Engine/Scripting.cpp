#include <Engine/Scripting/HorizonCode.h>
#include <Engine/Scripting/Object.h>
#include <Engine/Core/Value.h>
#include <Engine/Gameplay/Player.h>
#include <Engine/UI/Widget.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"
#include <HorizonCode/HorizonCodeRuntime.h>

namespace Engine {

namespace Core {
Value::Value(const ::HorizonCode::Value& v)
{
    using P = ::HorizonCode::PinType;
    if (v.isArray) return;   // a list is none of the three
    switch (v.type)
    {
        case P::Float:  m_kind = Kind::Number; m_number = v.f; break;
        case P::Double: m_kind = Kind::Number; m_number = v.d; break;
        case P::Int:    m_kind = Kind::Number; m_number = v.i; break;
        case P::String: m_kind = Kind::String; m_text = v.s; break;
        case P::Bool:   m_kind = Kind::Boolean; m_flag = v.b; break;
        default: break;
    }
}
} // namespace Core

namespace hc = HE::api::hc;

namespace detail {
Scripting::Object* nativeObjectOf(uint32_t ref)
{
    HE::api::Ctx& c = ctx();
    ::HorizonCode::CompiledInstance* ci = c.runtime && ref ? c.runtime->compiledOf(ref) : nullptr;
    return ci ? static_cast<Scripting::Object*>(ci->nativeObject()) : nullptr;
}
} // namespace detail

Object::Object(const ::Engine::Player& player) : m_ref(player.id()) {}
Object::Object(const ::Engine::PlayerCharacter& character) : m_ref(character.id()) {}
Object::Object(const ::Engine::Widget& widget) : m_ref(widget.id()) {}

uint32_t Object::id() const
{
    if (m_ref != 0 || m_entity == 0) return m_ref;
    return HE::api::entity::instance(detail::ctx(), m_entity);
}

Json Object::variable(const std::string& name) const { return Scripting::HorizonCode::variable(*this, name); }
bool Object::watchVariable(const Object& target, const std::string& variable) const
{
    return Scripting::HorizonCode::watchVariable(*this, target, variable);
}
void Object::unwatchVariable(const Object& target, const std::string& variable) const
{
    Scripting::HorizonCode::unwatchVariable(*this, target, variable);
}
::Engine::Entity Object::owner() const { return World::Entity::owner(*this); }
::Engine::Widget Object::ofScript() const { return UI::Widget::ofScript(*this); }

Object Entity::object() const { return World::Entity::object(*this); }

namespace Scripting {

::Engine::Object Object::as(const ::Engine::Object& object, const Content::ClassAsset& cls)
{
    HE::api::Ctx& c = detail::ctx();
    const uint32_t ref = object.id();
    return c.runtime && ref != 0 && !cls.path().empty() && c.runtime->instanceIsA(ref, cls.path())
               ? ::Engine::Object(ref) : ::Engine::Object();
}

::Engine::Object gameInstance()
{
    HE::api::Ctx& c = detail::ctx();
    return ::Engine::Object(c.runtime ? static_cast<uint32_t>(c.runtime->gameInstance()) : 0u);
}

namespace HorizonCode {
namespace {
// The token `subscriber` subscribes with; none = the caller (a graph's own object).
uint64_t tokenOf(HE::api::Ctx& c, const ::Engine::Object& subscriber)
{
    if (subscriber.sourceEntity() != 0) return hc::subscriberToken(c, 0, subscriber.sourceEntity());
    const uint32_t ref = subscriber.id();
    return hc::subscriberToken(c, ref != 0 ? ref : c.self, 0);
}
} // namespace

bool watchVariable(const ::Engine::Object& subscriber, const ::Engine::Object& target, const std::string& variable)
{
    HE::api::Ctx& c = detail::ctx();
    return hc::watchToken(c, target.id(), variable, tokenOf(c, subscriber));
}
bool watchVariable(const ::Engine::Object& target, const std::string& variable)
{
    HE::api::Ctx& c = detail::ctx();
    return hc::watchToken(c, target.id(), variable, hc::nativeToken());
}
void unwatchVariable(const ::Engine::Object& subscriber, const ::Engine::Object& target, const std::string& variable)
{
    HE::api::Ctx& c = detail::ctx();
    hc::unwatchToken(c, target.id(), variable, tokenOf(c, subscriber));
}
void unwatchVariable(const ::Engine::Object& target, const std::string& variable)
{
    HE::api::Ctx& c = detail::ctx();
    hc::unwatchToken(c, target.id(), variable, hc::nativeToken());
}
::Engine::Json variable(const ::Engine::Object& target, const std::string& name)
{
    return ::Engine::Json(hc::valueJson(detail::ctx(), target.id(), name));
}
} // namespace HorizonCode

} // namespace Scripting

} // namespace Engine
