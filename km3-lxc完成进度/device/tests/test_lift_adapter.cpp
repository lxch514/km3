#include "lift_owner_fixture.hpp"
#include "km3/lift/binding_adapter.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::lift;
using namespace km3::lift::test;
KM3_TEST(adapter_forwards_bounded_calls_and_exact_ticket_detail) {
    Rig r;
    BindingAdapter adapter(r.binding);
    driver::DriverSnapshot out;
    KM3_CHECK(adapter.ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Missing);
    r.Ready();
    auto ticket = adapter.Submit(r.Command());
    KM3_REQUIRE(ticket);
    MailCommand command;
    KM3_REQUIRE(r.binding->OwnerTakeCommand(command));
    KM3_REQUIRE(r.Finish(command, false));
    KM3_REQUIRE(adapter.PollResult());
    auto terminal = adapter.PollResult();
    KM3_REQUIRE(terminal);
    CommandDetail detail;
    KM3_CHECK(adapter.ReadCommandDetail(ticket.value(), detail));
    KM3_CHECK_EQ(detail.ticket, ticket.value());
    KM3_CHECK_EQ(std::string(detail.message), std::string("exact terminal"));
    KM3_CHECK(!adapter.ReadCommandDetail(ticket.value() + 100, detail));
    r.signals->Seal();
    r.binding.reset();  // borrowed adapter remains valid with independent state
    KM3_CHECK(adapter.ReadSnapshot(7, out));
    KM3_CHECK(out.validity == driver::Validity::Fault);
    KM3_CHECK(!adapter.Submit(r.Command()));
}
KM3_TEST(adapter_missing_delegation_preserves_model_specific_error) {
    driver::DriverInstanceConfig config{};
    config.model = "pmp4010";
    driver::DriverFactoryContext context{};
    KM3_CHECK(CreateBindingAdapter(config, context, "pmp4010", ErrorCode::EInvalidConfig).code() ==
              ErrorCode::EInvalidConfig);
    config.model = "p65max_s";
    KM3_CHECK(CreateBindingAdapter(config, context, "p65max_s", ErrorCode::ECommandRejected).code() ==
              ErrorCode::ECommandRejected);
}
KM3_TEST(adapter_create_identity_full_context_and_Ok_null_refusal) {
    Rig r;
    DecoratedEndpoint endpoint; endpoint.bindings = {r.binding};
    DriverInstance instance; instance.instance_id = 7; instance.model = "pmp4010";
    instance.runtime_id = "lift.a"; instance.bus = "test.a"; instance.address = 1;
    driver::DriverInstanceConfig config{7, "lift.a", "pmp4010", "test.a", 1};
    driver::DriverFactoryContext context{&instance, driver::BootId{{1}}, &endpoint, nullptr};
    auto created = CreateBindingAdapter(config, context, "pmp4010", ErrorCode::EInvalidConfig);
    KM3_REQUIRE(created); std::unique_ptr<driver::IDriver> adapter(created.value());
    KM3_CHECK(!r.binding->Ready());
    driver::DriverSnapshot missing; KM3_REQUIRE(adapter->ReadSnapshot(7, missing));
    KM3_CHECK(missing.validity == driver::Validity::Missing);
    auto bad = config; bad.address = 2;
    KM3_CHECK(!CreateBindingAdapter(bad, context, "pmp4010", ErrorCode::EInvalidConfig));
    bad = config; bad.bus = "wrong";
    KM3_CHECK(!CreateBindingAdapter(bad, context, "pmp4010", ErrorCode::EInvalidConfig));
    bad = config; bad.runtime_id = "wrong";
    KM3_CHECK(!CreateBindingAdapter(bad, context, "pmp4010", ErrorCode::EInvalidConfig));
    bad = config; bad.instance_id = 8;
    KM3_CHECK(!CreateBindingAdapter(bad, context, "pmp4010", ErrorCode::EInvalidConfig));
    auto bad_context = context; bad_context.boot_id.bytes[0] = 2;
    KM3_CHECK(!CreateBindingAdapter(config, bad_context, "pmp4010", ErrorCode::EInvalidConfig));
    bad_context = context; bad_context.boot_id = {};
    KM3_CHECK(!CreateBindingAdapter(config, bad_context, "pmp4010", ErrorCode::EInvalidConfig));
    bad_context = context; bad_context.config = nullptr;
    KM3_CHECK(!CreateBindingAdapter(config, bad_context, "pmp4010", ErrorCode::EInvalidConfig));
    bad_context = context; bad_context.can = nullptr;
    KM3_CHECK(!CreateBindingAdapter(config, bad_context, "pmp4010", ErrorCode::EInvalidConfig));
    endpoint.null_borrow = true;
    KM3_CHECK(CreateBindingAdapter(config, context, "pmp4010", ErrorCode::EInvalidConfig).code() == ErrorCode::EInvalidConfig);
    endpoint.null_borrow = false;
    endpoint.bindings.clear();
    KM3_CHECK(CreateBindingAdapter(config, context, "pmp4010", ErrorCode::EInvalidConfig).code() == ErrorCode::ENotFound);
}
KM3_TEST_MAIN()
