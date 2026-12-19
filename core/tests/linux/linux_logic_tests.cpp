#include "linux_logic_tests.h"

#include "test_util.h"

int main()
{
  testDesktopStream();
  testVkcaptureProtocol();
  testVulkanLayer();
  testKwinWindows();
  testAudioGraph();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
