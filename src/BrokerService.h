#pragma once

#include "Audit.h"

#include <memory>
#include <string>

namespace zb {

class BrokerService {
public:
    explicit BrokerService(std::wstring auditPath = {});
    ~BrokerService();

    BrokerService(const BrokerService&) = delete;
    BrokerService& operator=(const BrokerService&) = delete;

    bool Start(std::wstring* error = nullptr);
    void RequestStop();
    bool WaitForStop(unsigned long timeoutMs) const;
    bool IsStopping() const;
    bool IsStopped() const;

    AuditLog& Audit();
    const AuditLog& Audit() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace zb
