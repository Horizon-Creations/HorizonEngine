# Script mode: cmake -DIN=<all.def> -DOUT=<exports.def> -P HeFilterExports.cmake
#
# HorizonScene exports everything on Windows (it carries no HE_API). A DLL may
# export at most 65535 names (LNK1189), and the list went past that. Left out:
#  - lambdas: no other module can name one, its type exists only in its own
#    translation unit (the registry alone holds thousands, each with its own
#    std::function machinery);
#  - template instances (a function template, or a member of a class template:
#    std::vector<…>::push_back, entt, glm, nlohmann…): they are inline code every
#    user instantiates from the header itself. HorizonScene has no explicit
#    instantiation a consumer could depend on; keep it that way, or export one
#    by hand.
# A consumer never dllimports inline or template code, so leaving these out
# changes nothing for the editor, the game or the tests.
# Whole-text regexes, not list(): a mangled name may hold brackets or ';'.
file(READ "${IN}" _def)
string(REGEX MATCHALL "\n" _all "${_def}")
string(REGEX REPLACE "[^\n]*<lambda_[^\n]*\n" "" _def "${_def}")
string(REGEX MATCHALL "\n" _no_lambda "${_def}")
# ??$f@…        function template instance
# ?f@?$C@…      member of a class template
# ??0?$C@…      constructor, destructor, operator, vftable… of a class template
string(REGEX REPLACE "\n[ \t]*(\\?\\?\\$|\\?[A-Za-z_][A-Za-z0-9_]*@\\?\\$|\\?\\?_?[0-9A-Z]\\?\\$)[^\n]*" "" _def "${_def}")
string(REGEX MATCHALL "\n" _kept "${_def}")
list(LENGTH _all _n_all)
list(LENGTH _no_lambda _n_no_lambda)
list(LENGTH _kept _n_kept)
math(EXPR _n_all "${_n_all} - 1")    # the EXPORTS line
math(EXPR _n_no_lambda "${_n_no_lambda} - 1")
math(EXPR _n_kept "${_n_kept} - 1")
math(EXPR _n_lambda "${_n_all} - ${_n_no_lambda}")
math(EXPR _n_tmpl "${_n_no_lambda} - ${_n_kept}")
message(STATUS "HorizonScene exports: ${_n_kept} of ${_n_all} (${_n_lambda} lambda and ${_n_tmpl} template symbols left out, limit 65535)")
if(_n_kept GREATER 65535)
    message(FATAL_ERROR "HorizonScene still exports ${_n_kept} names, over the 65535 a DLL may hold")
endif()
file(WRITE "${OUT}" "${_def}")
