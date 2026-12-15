#include "test_harness.hpp"
#include "km3/drivers/offline_catalog.hpp"
#include "pmp4010_registration.hpp"
#include <cstring>
#include <limits>
using namespace km3;
using namespace km3::driver;

KM3_TEST(physical_lift_models_only_in_active_catalog) {
    const auto active = BuiltinDriverRegistry();
    const auto offline = BuiltinOfflineDriverRegistry();
    for (const auto* model : {"pmp4010", "p65max_s"}) {
        for (std::size_t i = 0; i < offline.count; ++i)
            KM3_CHECK(std::strcmp(offline.entries[i].factory.model, model) != 0);
        const DriverModelRegistration* found = nullptr;
        for (std::size_t i = 0; i < active.count; ++i)
            if (std::strcmp(active.entries[i].factory.model, model) == 0) {
                KM3_CHECK(found == nullptr);
                found = &active.entries[i];
            }
        KM3_REQUIRE(found != nullptr);
        KM3_CHECK(!found->software_only);
        KM3_CHECK(std::strcmp(found->kind, "lift") == 0);
        KM3_REQUIRE(found->operation_count == 2);
        KM3_CHECK(found->operations[0] == (std::strcmp(model, "pmp4010") == 0 ? Operation::SetLiftPositionMm : Operation::SetLiftPositionDeg));
        KM3_CHECK(found->operations[1] == Operation::StopLift);
        // Registry availability is metadata only; neither production factory is
        // connected to an owner/HAL yet, and both must retain their honest error.
        DriverFactoryContext context{};
        DriverInstanceConfig request{1, "fixture.lift", model, "fixture.bus", 1};
        const auto expected = std::strcmp(model, "pmp4010") == 0
            ? ErrorCode::EInvalidConfig : ErrorCode::ECommandRejected;
        KM3_CHECK(found->factory.create(request, context).code() == expected);
    }
}

KM3_TEST(lift_options_preserve_ratio_without_changing_motor_scale) {
    LiftOptions options{};
    options.present = true;
    options.reduction_ratio = 7;
    options.direction = -1;
    options.mm = {true, -20, 100, 0.5};
    auto result = pmp4010::LinearConfigFromLiftOptions(options);
    KM3_REQUIRE(result.ok());
    KM3_CHECK_EQ(result.value().reduction_ratio_metadata, 7.0);
    KM3_CHECK_EQ(result.value().linear.mm_per_motor_rev, 4.0);
    KM3_CHECK_EQ(result.value().linear.direction_sign, -1);
    KM3_CHECK_EQ(result.value().linear.min_mm, -20.0);
    KM3_CHECK_EQ(result.value().linear.max_mm, 100.0);
    KM3_CHECK_EQ(result.value().linear.position_tolerance_mm, 0.5);
    options.reduction_ratio = std::numeric_limits<double>::infinity();
    KM3_CHECK(!pmp4010::LinearConfigFromLiftOptions(options).ok());
    options.reduction_ratio = 1;
    options.direction = 0;
    KM3_CHECK(!pmp4010::LinearConfigFromLiftOptions(options).ok());
}
// 推进风扇与爬绳器必须出现在活动注册表里，且缺实例上下文时拒绝构造。
KM3_TEST(physical_thruster_and_climber_models_are_registered) {
    const auto active = BuiltinDriverRegistry();
    const auto offline = BuiltinOfflineDriverRegistry();
    struct Expect {
        const char* model;
        const char* kind;
        Operation first;
        Operation second;
    };
    const Expect expects[] = {{"x6_plus", "thruster", Operation::SetThrusterPercent, Operation::Invalid},
                              {"l7p", "climber", Operation::Climb, Operation::StopClimb}};
    for (const auto& expect : expects) {
        for (std::size_t i = 0; i < offline.count; ++i)
            KM3_CHECK(std::strcmp(offline.entries[i].factory.model, expect.model) != 0);
        const DriverModelRegistration* found = nullptr;
        for (std::size_t i = 0; i < active.count; ++i)
            if (std::strcmp(active.entries[i].factory.model, expect.model) == 0) {
                KM3_CHECK(found == nullptr);
                found = &active.entries[i];
            }
        KM3_REQUIRE(found != nullptr);
        KM3_CHECK(!found->software_only);
        KM3_CHECK(std::strcmp(found->kind, expect.kind) == 0);
        KM3_CHECK(found->factory.api_version == kDriverApiVersion);
        KM3_REQUIRE(found->operation_count == (expect.second == Operation::Invalid ? 1U : 2U));
        KM3_CHECK(found->operations[0] == expect.first);
        if (expect.second != Operation::Invalid) KM3_CHECK(found->operations[1] == expect.second);
        DriverFactoryContext context{};
        DriverInstanceConfig request{1, "fixture.physical", expect.model, "fixture.bus", 1};
        KM3_CHECK(found->factory.create(request, context).code() == ErrorCode::EInvalidConfig);
    }
}

KM3_TEST_MAIN()
