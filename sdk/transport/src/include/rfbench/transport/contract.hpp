#ifndef RFBENCH_TRANSPORT_CONTRACT_HPP
#define RFBENCH_TRANSPORT_CONTRACT_HPP

// C++26 contracts for our own mistakes; what a user, a client, a file or an instrument sends is checked and refused instead.
// A broken one ends a Debug build and is reported on stderr in a Release build. A compiler without contracts (clang, MSVC)
// checks only RFBENCH_ASSERT, in Debug.

#ifdef __cpp_contracts
/** A precondition, after the declaration's parameter list. */
#define RFBENCH_PRE(...) pre(__VA_ARGS__)
/** A postcondition; `RFBENCH_POST(out : ...)` names the result. */
#define RFBENCH_POST(...) post(__VA_ARGS__)
/** A condition inside a function. */
#define RFBENCH_ASSERT(...) contract_assert(__VA_ARGS__)
#else
#include <cassert>
#define RFBENCH_PRE(...)
#define RFBENCH_POST(...)
#define RFBENCH_ASSERT(...) assert((__VA_ARGS__))
#endif

#endif
