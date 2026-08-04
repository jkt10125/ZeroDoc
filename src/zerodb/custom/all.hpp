#pragma once

// zerodb::custom -- SSO String, custom arena Vector, arena Allocator<N>.
// Include this header to use the custom (low-allocation) variant of ZeroDB.

#include "Default.hpp"
#include "String.hpp"
#include "Vector.hpp"
#include "Allocator.hpp"

// Wrap the shared core in the variant namespace. The macros are defined HERE
// (outside the core headers) so each core header's standard-library includes
// stay at global scope: including <variant>/<cstdint>/... inside a user
// namespace would open a nested zerodb::custom::std and break libc++.
#define ZERODB_CORE_BEGIN namespace zerodb { namespace custom {
#define ZERODB_CORE_END } }
#include "../core/JsonFwd.hpp"
#include "../core/JsonNode.hpp"
#include "../core/JsonParser.hpp"
#include "../core/JsonSerialize.hpp"
#include "../core/JournalRingBuffer.hpp"
#include "../core/DocumentStore.hpp"
#include "../core/JournalWriter.hpp"
#undef ZERODB_CORE_BEGIN
#undef ZERODB_CORE_END
