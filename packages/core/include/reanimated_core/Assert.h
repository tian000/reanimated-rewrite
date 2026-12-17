#pragma once

#include <cstdio>
#include <cstdlib>

// TigerStyle paired assertions (P2): never silently continue in an impossible state.
#define RW_ASSERT(cond)                                                               \
  do {                                                                                \
    if (!(cond)) {                                                                    \
      std::fprintf(stderr, "RW_ASSERT failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
      std::abort();                                                                   \
    }                                                                                 \
  } while (0)

#define RW_UNREACHABLE()                                                          \
  do {                                                                            \
    std::fprintf(stderr, "RW_UNREACHABLE hit (%s:%d)\n", __FILE__, __LINE__);     \
    std::abort();                                                                 \
  } while (0)
