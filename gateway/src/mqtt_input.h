#pragma once
#include <functional>
#include <string>
using MqttHandler = std::function<void(const std::string&, const std::string&)>;
void RunMqttInput(MqttHandler handler, std::function<void(bool)> tick);
