#include <ufuse/version.hpp>

#include <expected>

#include <userver/engine/task/current_task.hpp>
#include <userver/utest/utest.hpp>

UTEST(Smoke, RunsInCoroutineAndLinksLibfuse) {
    EXPECT_EQ(userver::engine::current_task::GetWorkerCount(), 1);
    EXPECT_TRUE(ufuse::LibfuseVersion().starts_with("3."));
}

// The public API returns std::expected, which not every compiler and standard library pair provides.
UTEST(Smoke, HasStdExpected) {
    const std::expected<int, int> result = std::unexpected(2);
    EXPECT_EQ(result.error(), 2);
}
