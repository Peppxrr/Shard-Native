#include "test_util.h"

#include <cstdio>

int main()
{
  try {
    shardtest::runSettingsTests();
    shardtest::runPolicyTests();
    shardtest::runThemeTests();
    shardtest::runLibraryTests();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FATAL: %s\n", e.what());
    return 2;
  }
  std::printf("shard_shared_tests: %d checks, %d failure(s)\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures == 0 ? 0 : 1;
}
