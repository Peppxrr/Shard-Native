#include "update_tests.h"

#include <cstdio>

int main()
{
  try {
    updatetest::runControllerTests();
    updatetest::runStorageTests();
    updatetest::runServiceTests();
    updatetest::runVelopackTests();
    updatetest::runMigrationTests();
    updatetest::runViewTests();
#ifdef _WIN32
    updatetest::runWindowsTests();
#endif
  } catch (const std::exception& e) {
    std::fprintf(stderr, "FATAL: %s\n", e.what());
    return 2;
  }
  std::printf("shard_ui_update_tests: %d checks, %d failure(s)\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures == 0 ? 0 : 1;
}
