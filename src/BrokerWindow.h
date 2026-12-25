#pragma once

#include <memory>

namespace zb {

class BrokerService;

class BrokerWindow {
public:
    explicit BrokerWindow(BrokerService& service);
    ~BrokerWindow();

    BrokerWindow(const BrokerWindow&) = delete;
    BrokerWindow& operator=(const BrokerWindow&) = delete;

    bool Start();
    void Run();
    void RequestStop();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace zb
