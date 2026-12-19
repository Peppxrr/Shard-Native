#pragma once

#include "test_util.h"

#include <filesystem>
#include <string>

namespace themetest {

void testStore();
void testTranslator();
void testThemeFiles();
void testSvg();
void testTransport();
void printReport(const std::filesystem::path& theme, bool rcss);

// What this thread has worked. Unlike the time on the clock it says the same while
// a game runs beside the tests.
double cpuSeconds();

// A CSS theme with pictures, options and page rules, written for the Electron app.
inline std::filesystem::path sample() { return std::filesystem::path(SHARD_SOURCE_DIR) / "ui/tests/themes/fixtures/sample"; }

} // namespace themetest
