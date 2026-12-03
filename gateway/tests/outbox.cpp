#include "outbox.h"

#include <unistd.h>

#include <cstdio>
#include <stdexcept>
#include <string>

void Require(bool condition) {
  if (!condition) throw std::runtime_error("Outbox assertion failed");
}
int main() {
  char path[] = "/tmp/senso-outbox-XXXXXX";
  int fd = mkstemp(path);
  if (fd < 0) return 1;
  close(fd);
  try {
    {
      Outbox queue(path);
      queue.Enqueue("events", "first");
      queue.Enqueue("telemetry", "second");
      Require(queue.Next()->payload == "first");
    }
    {
      Outbox queue(path);
      const auto first = queue.Next();
      Require(first && first->payload == "first");
      Require(queue.Next()->id == first->id);
      queue.Acknowledge(first->id);
      Require(queue.Next()->payload == "second");
      queue.Acknowledge(queue.Next()->id);
      Require(!queue.Next());
    }
  } catch (...) {
    std::remove(path);
    throw;
  }
  std::remove(path);
}
