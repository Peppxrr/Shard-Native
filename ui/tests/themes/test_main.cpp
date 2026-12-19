#include "theme_tests.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/SystemInterface.h>

namespace {

// RmlUi's own opens a dialog for an assertion.
struct System : Rml::SystemInterface {
  bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
  {
    if (type == Rml::Log::LT_ASSERT)
      shardtest::reportFailure("RmlUi", 0, message);
    return true;
  }
};

} // namespace

// With the path of a theme: says what of it looks different in this app. With
// --rcss behind it: what the theme becomes.
int main(int argc, char** argv)
{
  System system;
  Rml::SetSystemInterface(&system);
  // For its property parsers; nothing is drawn.
  if (!Rml::Initialise())
    return 1;
  if (argc > 1) {
    themetest::printReport(std::filesystem::u8path(argv[1]), argc > 2 && std::string(argv[2]) == "--rcss");
    Rml::Shutdown();
    return 0;
  }
  themetest::testStore();
  themetest::testTranslator();
  themetest::testThemeFiles();
  themetest::testSvg();
  themetest::testTransport();
  Rml::Shutdown();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}
