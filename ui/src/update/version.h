#pragma once

// Semantic versions as the updater needs them: three numbers and an optional
// pre-release tag. Build metadata is not used by Shard and is rejected.

#include <string>
#include <string_view>

namespace shard::update {

// "1.2.3" without leading zeroes. Everything a user can be offered, scheduled
// for or linked to has this form.
bool isStableVersion(std::string_view text);

// Stable, or stable plus "-tag.1". Only the developer feed may offer these.
bool isValidVersion(std::string_view text);

// Semantic version order: negative, zero or positive. Both must be valid.
int compareVersions(std::string_view left, std::string_view right);

// False when either version is not valid, so an unreadable version never
// counts as "already installed".
bool versionAtLeast(std::string_view current, std::string_view other);

} // namespace shard::update
