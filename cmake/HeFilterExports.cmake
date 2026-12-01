# Script mode: cmake -DIN=<all.def> -DOUT=<exports.def> -P HeFilterExports.cmake
#
# HorizonScene exports everything on Windows (it carries no HE_API). A DLL may
# export at most 65535 names (LNK1189), and the engine API registry alone holds
# thousands of lambdas, each with its own std::function machinery. No other
# module names a lambda — its type exists only in its own translation unit — so
# those entries are dropped; everything else stays exported as before.
# Whole-text regexes, not list(): a mangled name may hold brackets or ';'.
file(READ "${IN}" _def)
string(REGEX MATCHALL "\n" _all "${_def}")
string(REGEX REPLACE "[^\n]*<lambda_[^\n]*\n" "" _def "${_def}")
string(REGEX MATCHALL "\n" _kept "${_def}")
list(LENGTH _all _n_all)
list(LENGTH _kept _n_kept)
math(EXPR _n_all "${_n_all} - 1")    # the EXPORTS line
math(EXPR _n_kept "${_n_kept} - 1")
message(STATUS "HorizonScene exports: ${_n_kept} of ${_n_all} (lambda symbols left out, limit 65535)")
file(WRITE "${OUT}" "${_def}")
