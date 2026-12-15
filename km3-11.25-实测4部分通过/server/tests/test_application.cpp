#include "km3/server/application.hpp"
#include "km3/server/device_service.hpp"
#include "test_harness.hpp"
using namespace km3::server;
KM3_TEST(HealthAndUnauthenticatedRequestsDoNotNeedDatabase) {
    Config config;
    config.database.host = "/tmp/km3-no-postgres-fixture";
    Store store(config.database);
    Application app(store, config);
    KM3_CHECK_EQ(app.HandleHttp({"GET", "/api/v1/healthz", "", "", ""}).status, 200u);
    KM3_CHECK_EQ(app.HandleHttp({"GET", "/api/v1/devices", "", "", ""}).status, 503u);
    KM3_CHECK_EQ(app.FrontendOpen(1, "", {}).status, 503u);
}
KM3_TEST(OverloadIsCorrelatedErrorAndDoesNotForgeDeviceAck) {
    auto request = Envelope("command", {{"command_id", "offline-command"}});
    auto response = ParseEnvelope(Application::OverloadResponse(request));
    KM3_CHECK_EQ(response["type"], "error");
    KM3_CHECK_EQ(response["payload"]["error_code"], "ERATE_LIMIT");
    KM3_CHECK_EQ(response["payload"]["context"]["command_id"], "offline-command");
    KM3_CHECK(!Application::IsUrgentMessage(request));
    KM3_CHECK(!Application::IsUrgentMessage("not JSON"));
}
KM3_TEST_MAIN()
