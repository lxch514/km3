#pragma once
// Model-local registrations borrow only this generic seam, never the combined
// runtime configuration or a sibling native driver.
#include "km3/driver_host.hpp"
#include "km3/lift/host_extensions.hpp"
#include <algorithm>
#include <cstring>

namespace km3::lift {
class BindingAdapter final : public driver::IDriver, public ICommandDetailSource {
public:
    explicit BindingAdapter(std::shared_ptr<Binding> binding) : binding_(std::move(binding)) {}
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& c) override {
        return binding_->Submit(c);
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& r) override {
        return binding_->RequestStop(r);
    }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override {
        return binding_->ReadSnapshot(id, out);
    }
    Result<driver::ResultEvent> PollResult() override { return binding_->PollResult(); }
    bool ReadCommandDetail(driver::CommandTicket ticket, CommandDetail& out) const noexcept override {
        return binding_->ReadCommandDetail(ticket, out);
    }
private:
    // The four forwarded calls never copy/reset this reference. Destruction is
    // management work, after native owners have stopped.
    std::shared_ptr<Binding> binding_;
};
inline Result<driver::IDriver*> CreateBindingAdapterForEndpoint(const driver::DriverInstanceConfig& c,
    driver::DriverFactoryContext& context, const IDevice* transport, const char* model,
    ErrorCode missing_extension) {
    if (!c.model || std::strcmp(c.model, model) || !context.config || !transport ||
        c.instance_id != context.config->instance_id || context.config->model != model ||
        !driver::IsValidBootId(context.boot_id) || !c.runtime_id || !c.bus ||
        c.runtime_id != context.config->runtime_id || c.bus != context.config->bus ||
        c.address != context.config->address)
        return Result<driver::IDriver*>::Err(missing_extension);
    const auto* endpoint = dynamic_cast<const IDelegatedLiftEndpoint*>(transport);
    if (!endpoint || endpoint->Ownership() != ReceiveOwnership::Delegated)
        return Result<driver::IDriver*>::Err(missing_extension);
    auto borrowed = endpoint->BorrowBinding(c.instance_id);
    if (!borrowed) return Result<driver::IDriver*>::Err(borrowed.code());
    if (!borrowed.value()) return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    const auto generation = borrowed.value()->Generation();
    if (borrowed.value()->Instance() != c.instance_id || !generation.module || !generation.helper ||
        !std::equal(generation.boot.begin(), generation.boot.end(), context.boot_id.bytes))
        return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    // Factory-only allocation. Creation succeeds while asynchronous owner is
    // unready; runtime readiness is a separate truthful Binding property.
    return Result<driver::IDriver*>::Ok(
        std::make_unique<BindingAdapter>(std::move(borrowed.value())).release());
}
// CAN 端点上的型号（升降/吊点）走默认入口；串口端点上的只读传感器走串口入口。
inline Result<driver::IDriver*> CreateBindingAdapter(const driver::DriverInstanceConfig& c,
    driver::DriverFactoryContext& context, const char* model, ErrorCode missing_extension) {
    return CreateBindingAdapterForEndpoint(c, context, context.can, model, missing_extension);
}
inline Result<driver::IDriver*> CreateSerialBindingAdapter(const driver::DriverInstanceConfig& c,
    driver::DriverFactoryContext& context, const char* model, ErrorCode missing_extension) {
    return CreateBindingAdapterForEndpoint(c, context, context.rs485, model, missing_extension);
}
}  // namespace km3::lift
