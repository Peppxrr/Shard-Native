// Stands in for shardcore when SHARD_TEST_CORE names a behaviour: the test
// program starts itself as the "core".
#include "tests.h"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {

std::atomic<bool> gStop{false};

void say(const char* text)
{
  std::fputs(text, stdout);
  std::fflush(stdout);
}

int serve(const std::string& mode, bool priority)
{
  // "crash-once" etc. need memory between runs: a counter file.
  if (const char* counter = std::getenv("SHARD_TEST_CORE_RUNS"))
    if (FILE* file = std::fopen(counter, "ab")) {
      std::fputc(priority ? 'P' : 'N', file);
      std::fclose(file);
    }
  if (mode == "crash") {
    std::fputs("[core][error] boom\nlast words", stderr);
    return 3;
  }
  if (mode == "priority-unusable" && priority) {
    say("PRIORITY FALLBACK not_installed\n");
    return 124;
  }
  ix::initNetSystem();
  std::unique_ptr<ix::WebSocketServer> server;
  int port = 0;
  for (int attempt = 0; attempt < 50 && !server; ++attempt) {
    port = 20000 + (std::rand() ^ static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count())) % 30000;
    port = port < 20000 ? port + 30000 : port;
    server = std::make_unique<ix::WebSocketServer>(port, "127.0.0.1");
    if (!server->listen().first)
      server.reset();
  }
  if (!server)
    return 4;
  server->setOnClientMessageCallback([mode](std::shared_ptr<ix::ConnectionState>, ix::WebSocket& client,
                                            const ix::WebSocketMessagePtr& message) {
    if (message->type == ix::WebSocketMessageType::Open) {
      client.send(R"({"jsonrpc":"2.0","method":"ready","params":{"version":"9.9.9"}})");
      return;
    }
    if (message->type != ix::WebSocketMessageType::Message)
      return;
    const auto request = nlohmann::json::parse(message->str);
    const std::string method = request["method"];
    nlohmann::json response = {{"jsonrpc", "2.0"}, {"id", request["id"]}};
    if (method == "ping")
      response["result"] = {{"pong", true}};
    else if (method == "config.set")
      response["result"] = {{"applied", request["params"]}};
    else if (method == "silent")
      return;
    else if (method == "drop") {
      client.close();
      return;
    } else if (method == "die") {
      std::_Exit(7);
    } else if (method == "shutdown") {
      if (mode == "stubborn")
        return;
      response["result"] = true;
      gStop = true;
    } else {
      response["error"] = {{"code", -32601}, {"message", "Method not found: " + method}};
    }
    client.send(response.dump());
  });
  server->start();
  if (mode == "supervised" || mode == "unconfirmed") {
    say("SUPERVISOR READY\n");
    std::thread([mode] {
      // Like the real supervisor: any data or a closed pipe ends the tree.
      char byte = 0;
      [[maybe_unused]] const size_t read = std::fread(&byte, 1, 1, stdin);
      std::_Exit(mode == "unconfirmed" ? 125 : 0);
    }).detach();
  }
  // Split inside the line and the line ending, as pipes do.
  say("POR");
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  say(("T " + std::to_string(port) + "\r").c_str());
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  say("\n");
  std::fputs("[core] started \xc3\xa4\n", stderr);
  while (!gStop || mode == "supervised" || mode == "unconfirmed")
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  std::this_thread::sleep_for(std::chrono::milliseconds(50)); // let the answer out
  server->stop();
  return 0;
}

int priorityTask(int argc, char** argv)
{
  std::string mode;
  for (int i = 1; i + 1 < argc; ++i)
    if (!std::strcmp(argv[i], "--priority-task"))
      mode = argv[i + 1];
  const std::string answer = std::getenv("SHARD_TEST_CORE");
  if (mode == "status")
    say("noise\nPRIORITY {\"installed\":true,\"current\":false}\n");
  else if (answer == "declined") {
    say("PRIORITY {\"ok\":false,\"error\":\"You declined the prompt.\"}\n");
    return 1;
  } else
    say("PRIORITY {\"ok\":true,\"status\":{\"installed\":true,\"current\":true}}\n");
  return 0;
}

} // namespace

std::optional<int> servicestest::runAsFakeCore(int argc, char** argv)
{
  const char* mode = std::getenv("SHARD_TEST_CORE");
  if (!mode || argc < 2)
    return std::nullopt;
  if (!std::strcmp(argv[1], "--priority-task"))
    return priorityTask(argc, argv);
  if (!std::strcmp(argv[1], "--priority-bridge"))
    return serve(mode, true);
  if (!std::strcmp(argv[1], "--config-dir"))
    return serve(mode, false);
  return std::nullopt;
}
