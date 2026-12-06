#pragma once
// Engine::Core::Value (Core.md "Value accessors"): one value of a HorizonCode
// variable, as a watched variable's change hands it over (old and new, see
// Scripting::Object::onVariableChanged). Its readers answer the fallback for a
// value of another type, like Core::Json's do: a number is any Int, Float or
// Double, a string a String, a boolean a Bool.
#include <string>

namespace HorizonCode { struct Value; }

namespace Engine::Core {

class Value
{
public:
    Value() = default;
    explicit Value(const ::HorizonCode::Value& v);

    float number(float fallback = 0.0f) const { return m_kind == Kind::Number ? static_cast<float>(m_number) : fallback; }
    std::string string(const std::string& fallback = "") const { return m_kind == Kind::String ? m_text : fallback; }
    bool boolean(bool fallback = false) const { return m_kind == Kind::Boolean ? m_flag : fallback; }

private:
    enum class Kind { None, Number, String, Boolean };
    Kind        m_kind = Kind::None;
    double      m_number = 0.0;
    std::string m_text;
    bool        m_flag = false;
};

} // namespace Engine::Core
