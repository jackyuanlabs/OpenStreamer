#include <gtest/gtest.h>

#include "openstreamer/Platform.h"
#include "openstreamer/Util.h"

using namespace openstreamer;

TEST(InstanceLockTest, SecondAcquireFailsUntilReleased) {
    const std::string name = "test-" + newUuid();
    auto first = platform::tryAcquireInstanceLock(name);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(platform::tryAcquireInstanceLock(name), nullptr);  // held

    first.reset();  // released
    auto again = platform::tryAcquireInstanceLock(name);
    EXPECT_NE(again, nullptr);
}

TEST(InstanceLockTest, NamesAreSanitisedAndIndependent) {
    auto a = platform::tryAcquireInstanceLock("manager-node/1\\x " + newUuid());
    auto b = platform::tryAcquireInstanceLock("manager-node-2-" + newUuid());
    EXPECT_NE(a, nullptr);
    EXPECT_NE(b, nullptr);
}
